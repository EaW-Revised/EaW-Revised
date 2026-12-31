#include "eawr/scene/shader_routes.hpp"
#include "scene_internal.hpp"
#include "eawr/scene/mesh_levels.hpp"

#include "eawr/assets/effect_name.hpp"
#include "eawr/assets/environment_shaders.hpp"
#include "eawr/assets/model_listing.hpp"
#include "eawr/assets/model_shaders.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/space_population.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

namespace eawr::scene {
namespace {

[[nodiscard]] std::string folded(const std::string_view value) {
    std::string result(value);
    for (char& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return result;
}

struct Key final {
    std::string layer;
    std::string shader; // folded
    friend bool operator<(const Key& a, const Key& b) { return std::tie(a.layer, a.shader) < std::tie(b.layer, b.shader); }
};

// Serves the scan's many small header reads from one block, so a cluster of neighbouring headers costs one file read.
class HeaderBlock final {
public:
    HeaderBlock(vfs::RangeReader& file, const std::uint64_t size) : file_(file), size_(size) {}
    [[nodiscard]] bool read(const std::uint64_t offset, const std::span<std::byte> out) {
        if (!holds(offset, out.size())) {
            if (out.size() > block_.size() || offset > size_) return file_.read(offset, out);
            const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(block_.size(), size_ - offset));
            held_ = 0;
            if (!file_.read(offset, std::span(block_.data(), want))) return file_.read(offset, out); // a file cut short since the mount
            start_ = offset;
            held_ = want;
            if (!holds(offset, out.size())) return false;
        }
        std::copy_n(block_.begin() + static_cast<std::ptrdiff_t>(offset - start_), out.size(), out.begin());
        return true;
    }

private:
    [[nodiscard]] bool holds(const std::uint64_t offset, const std::size_t count) const {
        return offset >= start_ && offset - start_ <= held_ && count <= held_ - static_cast<std::size_t>(offset - start_);
    }
    vfs::RangeReader& file_;
    std::uint64_t size_{}, start_{};
    std::size_t held_{};
    std::array<std::byte, 1024> block_{};
};

// Reads the scan through the asset layer's positional reader over the native file or archive entry. Only a view with no such
// reader falls back to reading the asset whole through the view; a failed header scan never does. `file` stays open between
// calls, so the models of one archive share one open file.
[[nodiscard]] assets::ModelShaderScan scan_record(const vfs::Vfs& filesystem, const vfs::AssetRecord& record,
                                                  std::optional<vfs::RangeReader>& file) {
    file = filesystem.open_range(record, std::move(file));
    if (file) {
        HeaderBlock block(*file, record.size);
        const auto read = [&block](const std::uint64_t offset, const std::span<std::byte> out) { return block.read(offset, out); };
        return assets::scan_model_shaders(record.size, read); // an incomplete scan is reported as unreadable
    }
    const auto bytes = filesystem.open(record);
    if (!bytes) {
        assets::ModelShaderScan failed;
        failed.complete = false;
        return failed;
    }
    return assets::scan_model_shaders(bytes.value());
}

// The records' places in disk order (it keeps a spinning drive from seeking back and forth between archives).
[[nodiscard]] std::vector<std::size_t> disk_order(const vfs::Vfs& filesystem, const std::span<const vfs::AssetRecord> records) {
    std::vector<std::pair<std::string, std::uint64_t>> where(records.size());
    std::vector<std::size_t> order(records.size());
    for (std::size_t i = 0; i < records.size(); ++i) {
        order[i] = i;
        if (const auto location = filesystem.read_location(records[i])) where[i] = {location->source, location->offset};
    }
    std::stable_sort(order.begin(), order.end(), [&](const std::size_t a, const std::size_t b) { return where[a] < where[b]; });
    return order;
}

// The winning models of a view in disk order (it keeps a spinning drive from seeking back and forth between archives).
[[nodiscard]] std::vector<vfs::AssetRecord> models_in_disk_order(const vfs::Vfs& filesystem) {
    auto models = assets::list_models(filesystem);
    if (!models) return {};
    std::vector<vfs::AssetRecord> records = std::move(models.value());
    const auto order = disk_order(filesystem, records);
    std::vector<vfs::AssetRecord> sorted;
    sorted.reserve(records.size());
    for (const std::size_t index : order) sorted.push_back(std::move(records[index]));
    return sorted;
}

constexpr std::string_view translation_switch = "--eawr-shader-translation";

// A model reference or path as its bare file name: lower case, no folder, no extension.
[[nodiscard]] std::string model_stem(const std::string_view path) {
    const std::string name = folded(core::trim_view(path));
    const std::size_t slash = name.find_last_of("/\\");
    const std::size_t start = slash == std::string::npos ? 0U : slash + 1U;
    const std::size_t dot = name.find_last_of('.');
    return name.substr(start, dot == std::string::npos || dot < start ? std::string::npos : dot - start);
}

// The surfaces that make a space map draw the whole model as its backdrop (space::environment_family).
[[nodiscard]] bool backdrop_shader(const std::string_view shader) noexcept {
    return assets::same_effect(shader, "Planet.fx") || assets::same_effect(shader, "Planet_Deathstar.fx")
        || assets::same_effect(shader, "Nebula.fx");
}

} // namespace

std::string_view to_string(const ShaderRoute route) noexcept {
    switch (route) {
    case ShaderRoute::hand_adapter: return "hand_adapter";
    case ShaderRoute::planet: return "planet";
    case ShaderRoute::missing_effect: return "missing_effect";
    case ShaderRoute::environment: return "environment";
    case ShaderRoute::intentional_skip: return "intentional_skip";
    case ShaderRoute::translated: return "translated";
    case ShaderRoute::unhandled: return "unhandled";
    }
    return "unknown";
}

bool is_environment_route_shader(const std::string_view shader) noexcept {
    // Skydome and the starfield gloss spelling: the one table the environment scene's route selection also reads.
    return assets::is_environment_only_shader(shader);
}

bool is_dropped_on_objects(const ShaderRoute route) noexcept {
    return route == ShaderRoute::unhandled || route == ShaderRoute::environment;
}

ShaderRoute shader_route(const std::string_view shader, const bool effect_missing, const bool translated) noexcept {
    if (effect_missing) return ShaderRoute::missing_effect;
    if (find_legacy_selector(shader) != nullptr) return ShaderRoute::hand_adapter;
    if (is_planet_effect(shader)) return ShaderRoute::planet;
    if (is_environment_route_shader(shader)) return ShaderRoute::environment;
    if (is_shadow_volume_shader(shader)) return ShaderRoute::intentional_skip;
    if (translated) return ShaderRoute::translated;
    if (is_undrawn_effect(shader)) return ShaderRoute::intentional_skip;
    return ShaderRoute::unhandled;
}

bool is_undrawn_effect(const std::string_view shader) noexcept {
    constexpr std::array<std::string_view, 3> names{"MeshSolidColor.fx", "MeshCollision.fx", "MeshLightVisualize.fx"};
    return std::any_of(names.begin(), names.end(), [shader](const std::string_view name) { return assets::same_effect(shader, name); });
}

bool is_translation_argument(const std::string_view argument) noexcept {
    return argument.starts_with(translation_switch)
        && (argument.size() == translation_switch.size() || argument[translation_switch.size()] == '=');
}

std::optional<TranslationPolicy> parse_translation_policy(const std::string_view argument) noexcept {
    if (!is_translation_argument(argument)) return std::nullopt;
    if (argument.size() == translation_switch.size()) return TranslationPolicy::all;
    const std::string_view value = argument.substr(translation_switch.size() + 1U);
    if (value == "off") return TranslationPolicy::off;
    if (value == "gaps") return TranslationPolicy::gaps;
    if (value == "all") return TranslationPolicy::all;
    return std::nullopt;
}

bool translation_tries(const TranslationPolicy policy, const std::string_view shader, const bool effect_missing) noexcept {
    switch (policy) {
    case TranslationPolicy::off: return false;
    case TranslationPolicy::gaps: return shader_route(shader, effect_missing) == ShaderRoute::unhandled;
    case TranslationPolicy::all: return true;
    }
    return false;
}

ShaderAudit audit_model_shaders(const vfs::Vfs& filesystem, bool (*translated)(std::string_view), const bool collect_routes,
                               const float mesh_detail) {
    ShaderAudit audit;
    const AssetAccess access{
        .exists = [&filesystem](const std::string_view path) { return static_cast<bool>(filesystem.stat(path)); },
        .model = {}, .sha256 = {}, .particle_system = {}};
    const std::vector<vfs::AssetRecord> records = models_in_disk_order(filesystem);

    std::map<Key, ShaderAuditEntry> found;
    std::map<std::tuple<std::string, std::string, ShaderRoute>, ShaderAuditRouteEntry> routes;
    std::map<std::string, bool> missing_cache;
    std::optional<vfs::RangeReader> file;
    for (const vfs::AssetRecord& record : records) {
        ++audit.models_scanned;
        const auto scan = scan_record(filesystem, record, file);
        if (!scan.complete) ++audit.models_unreadable;
        std::optional<std::set<std::tuple<std::string, std::string, ShaderRoute>>> routes_in_model;
        if (collect_routes) routes_in_model.emplace();
        std::map<std::string, std::uint64_t> in_model; // folded shader -> visible meshes in this model
        std::map<std::string, std::pair<std::string, std::uint64_t>> sky_in_model; // folded shader -> spelling, meshes
        bool backdrop = false;
        int highest_lod = -1;
        for (const assets::MeshShaderName& mesh : scan.meshes) highest_lod = std::max(highest_lod, mesh_levels(mesh.name).lod);
        const int selected_lod = mesh_detail < 0.0F ? -1 : selected_mesh_lod(highest_lod, mesh_detail);
        for (const assets::MeshShaderName& mesh : scan.meshes) {
            if (!mesh.visible) continue;
            if (mesh_detail >= 0.0F && !mesh_lod_selected(mesh_levels(mesh.name), selected_lod)) continue;
            ++audit.visible_meshes;
            const std::string key = folded(mesh.shader);
            auto missing = missing_cache.find(key);
            if (missing == missing_cache.end()) missing = missing_cache.emplace(key, missing_material_effect(access, mesh.shader)).first;
            const bool admitted = translated && translated(mesh.shader);
            const ShaderRoute route = shader_route(mesh.shader, missing->second, admitted);
            ++audit.by_route[route];
            if (collect_routes) {
                auto route_key = std::make_tuple(record.layer_id, key, route);
                auto& entry = routes[route_key];
                if (entry.use.shader.empty()) {
                    entry.use.shader = mesh.shader; entry.use.layer = record.layer_id;
                    entry.use.example_model = record.original_path.empty() ? record.canonical_path : record.original_path;
                    entry.route = route;
                }
                ++entry.use.meshes;
                routes_in_model->insert(std::move(route_key));
            }
            backdrop = backdrop || backdrop_shader(mesh.shader);
            if (route == ShaderRoute::environment) {
                auto& use = sky_in_model.try_emplace(key, mesh.shader, 0U).first->second;
                if (mesh.shader < use.first) use.first = mesh.shader;
                ++use.second;
            }
            if (route != ShaderRoute::unhandled) continue;
            ++in_model[key];
            auto& entry = found[Key{record.layer_id, key}];
            if (entry.shader.empty()) {
                entry.shader = mesh.shader;
                entry.layer = record.layer_id;
                entry.example_model = record.original_path.empty() ? record.canonical_path : record.original_path;
            }
            ++entry.meshes;
        }
        if (routes_in_model) for (const auto& key : *routes_in_model) ++routes.at(key).use.models;
        for (const auto& [key, use] : sky_in_model)
            audit.sky_uses.push_back({use.first, record.layer_id,
                record.original_path.empty() ? record.canonical_path : record.original_path, use.second, backdrop});
        for (const auto& [key, count] : in_model) {
            (void)count;
            ++found[Key{record.layer_id, key}].models;
        }
    }
    for (auto& [key, entry] : routes) audit.routes.push_back(std::move(entry));
    for (auto& [key, entry] : found) {
        entry.unmarked_effect = unmarked_game_effect(filesystem, entry.shader);
        audit.unhandled.push_back(std::move(entry));
    }
    std::stable_sort(audit.unhandled.begin(), audit.unhandled.end(), [](const ShaderAuditEntry& a, const ShaderAuditEntry& b) {
        if (a.layer != b.layer) return a.layer < b.layer;
        if (a.meshes != b.meshes) return a.meshes > b.meshes;
        return folded(a.shader) < folded(b.shader);
    });
    return audit;
}

DroppedLayers dropped_layers(const std::span<const Placement* const> drawn) {
    DroppedLayers result;
    std::map<std::string, DroppedLayer> groups; // folded shader
    std::map<std::string, std::set<std::uint64_t>> placement_sets;
    for (const Placement* placement : drawn) {
        if (placement == nullptr) continue;
        for (const Surface& surface : placement->surfaces) {
            if (surface.supported) continue;
            const std::string key = folded(surface.shader);
            auto [found, inserted] = groups.try_emplace(key);
            DroppedLayer& layer = found->second;
            if (inserted) {
                layer.shader = surface.shader;
                layer.route = shader_route(surface.shader, false, false);
                layer.object_type = placement->object_id;
                layer.model_path = placement->model_path;
            }
            ++layer.surfaces;
            ++result.surfaces;
            if (is_dropped_on_objects(layer.route)) ++result.unhandled_surfaces;
            placement_sets[key].insert(placement->scene_ordinal);
        }
    }
    for (auto& [key, layer] : groups) {
        layer.placements = placement_sets[key].size();
        result.by_shader.push_back(std::move(layer));
    }
    std::stable_sort(result.by_shader.begin(), result.by_shader.end(), [](const DroppedLayer& a, const DroppedLayer& b) {
        if (a.surfaces != b.surfaces) return a.surfaces > b.surfaces;
        return folded(a.shader) < folded(b.shader);
    });
    return result;
}

std::string dropped_layers_json(const DroppedLayers& dropped) {
    std::string out = "{\"surfaces\": " + std::to_string(dropped.surfaces)
        + ", \"unhandled_surfaces\": " + std::to_string(dropped.unhandled_surfaces) + ", \"by_shader\": [";
    bool first = true;
    for (const DroppedLayer& layer : dropped.by_shader) {
        out += (first ? "" : ", ");
        out += "{\"shader\": " + core::json_quote(layer.shader) + ", \"route\": " + core::json_quote(to_string(layer.route))
            + ", \"surfaces\": " + std::to_string(layer.surfaces) + ", \"placements\": " + std::to_string(layer.placements)
            + ", \"object_type\": " + core::json_quote(layer.object_type)
            + ", \"model_path\": " + core::json_quote(layer.model_path) + "}";
        first = false;
    }
    return out + "]}";
}

std::string dropped_layers_summary(const DroppedLayers& dropped) {
    if (dropped.surfaces == 0) return "no dropped surfaces";
    std::string out = std::to_string(dropped.surfaces) + " dropped surfaces (" + std::to_string(dropped.unhandled_surfaces)
        + " unhandled):";
    for (const DroppedLayer& layer : dropped.by_shader)
        out += " " + layer.shader + " x" + std::to_string(layer.surfaces) + (layer.route == ShaderRoute::unhandled ? "" : " [" + std::string(to_string(layer.route)) + "]") + ";";
    return out;
}

std::vector<core::LoadNote> shader_audit_notes(const ShaderAudit& audit) {
    std::vector<core::LoadNote> notes;
    for (const ShaderAuditEntry& entry : audit.unhandled) {
        core::LoadNote note;
        note.code = std::string(shader_unrouted_code);
        note.classification = core::LoadCategory::unknown_degrade;
        note.layer.mod_id = entry.layer;
        note.file = entry.example_model;
        note.object = entry.shader;
        note.tag = "shader";
        note.authored_value = entry.shader;
        note.action = core::LoadAction::skipped_object;
        note.effective_value = "the layers using it are not drawn: " + std::to_string(entry.meshes) + " visible mesh layers in "
            + std::to_string(entry.models) + " models";
        note.phase = core::LoadPhase::load;
        note.message = "The shader " + entry.shader + " is not supported, so the model layers that use it will not be drawn "
            "in game.";
        if (!entry.unmarked_effect.empty())
            note.message += " The gaps policy skips " + entry.unmarked_effect
                + " because the game ships this effect and the mounted file declares no vertex-program marker.";
        note.message += " First model: " + entry.example_model;
        notes.push_back(std::move(note));
    }
    return notes;
}

std::map<std::string, std::string> object_model_types(const std::span<const data::Definition> definitions) {
    std::map<std::string, std::string> result;
    for (const data::Definition& definition : definitions) {
        if (definition.category != data::Category::game_object || !definition.active || !definition.namespace_winner
            || folded(definition.type_name).ends_with("skydome")) continue;
        for (const data::XmlNode& tag : definition.root.children) {
            if (!core::iequals(tag.name, "Land_Model_Name") && !core::iequals(tag.name, "Space_Model_Name")) continue;
            if (std::string model = model_stem(tag.raw_text); !model.empty()) result.try_emplace(std::move(model), definition.id);
        }
    }
    return result;
}

std::vector<core::LoadNote> sky_effect_notes(const ShaderAudit& audit, const std::map<std::string, std::string>& object_models) {
    struct Group final { std::string shader, model, object; std::uint64_t meshes{}, models{}; };
    std::map<Key, Group> groups;
    for (const ShaderAuditSkyUse& use : audit.sky_uses) {
        const auto object = object_models.find(model_stem(use.model));
        if (use.backdrop || object == object_models.end()) continue;
        Group& group = groups[Key{use.layer, folded(use.shader)}];
        if (group.models == 0U) { group.shader = use.shader; group.model = use.model; group.object = object->second; }
        group.meshes += use.meshes;
        ++group.models;
    }
    std::vector<core::LoadNote> notes;
    for (const auto& [key, group] : groups) {
        core::LoadNote note;
        note.code = std::string(sky_effect_code);
        note.classification = core::LoadCategory::unknown_degrade;
        note.layer.mod_id = key.layer;
        note.file = group.model;
        note.object = group.shader;
        note.tag = "shader";
        note.authored_value = group.shader;
        note.action = core::LoadAction::skipped_object;
        note.effective_value = "drawn as a sky only: " + std::to_string(group.meshes) + " visible mesh layers in "
            + std::to_string(group.models) + " object models are left out";
        note.phase = core::LoadPhase::load;
        note.message = "The shader " + group.shader + " is supported for the sky of a map only, so the parts of ordinary objects "
            "that use it will not be drawn in game. First object: " + group.object + ", model: " + group.model;
        notes.push_back(std::move(note));
    }
    return notes;
}

} // namespace eawr::scene
