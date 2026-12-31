#include "eawr/scene/checked_effects.hpp"
#include "scene_internal.hpp"

#include "eawr/assets/effect_file.hpp"
#include "eawr/assets/effect_name.hpp"
#include "eawr/core/text.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <set>
#include <utility>

namespace eawr::scene {
namespace {

constexpr auto shader = CheckedAgainst::shader;
constexpr auto stock = CheckedAgainst::stock;
constexpr auto origin = CheckedAgainst::origin;
[[maybe_unused]] constexpr auto unproven = CheckedAgainst::unproven; // no line is, at times
constexpr auto known_gap = CheckedAgainst::known_gap;

// The words of the settings column.
constexpr auto terrain_mesh = DrawPhase::terrain_mesh;
constexpr auto solid = DrawPhase::solid;
constexpr auto see_through = DrawPhase::see_through;
constexpr auto heat = DrawPhase::heat;
constexpr auto none = DrawBlend::none;
constexpr auto with_strength = DrawBlend::with_strength;
constexpr auto mix = DrawBlend::mix;
constexpr auto add = DrawBlend::add;
constexpr auto back = HiddenFaces::back;
constexpr auto nothing = HiddenFaces::nothing;

constexpr CheckedEffect table[]{
#include "checked_effects.inc"
};

[[nodiscard]] bool game_layer(const std::string_view id) noexcept {
    return id == "base" || id == "expansion" || id == vfs::revised_layer_id;
}

// None when the file cannot be read, or is larger than any effect file: then it is not opened.
[[nodiscard]] std::optional<std::vector<std::byte>> effect_bytes(const vfs::Vfs& filesystem, const vfs::AssetRecord& file) {
    if (file.size > assets::max_effect_file) return std::nullopt;
    auto bytes = filesystem.open(file);
    return bytes ? std::optional(std::move(bytes).value()) : std::nullopt;
}

} // namespace

std::span<const CheckedEffect> checked_effects() noexcept { return table; }

const CheckedEffect* find_checked_effect(const std::string_view name, const std::uint64_t content) noexcept {
    const std::string_view stem = assets::effect_stem(name);
    if (stem.empty()) return nullptr;
    const auto found = std::find_if(std::begin(table), std::end(table), [stem, content](const CheckedEffect& row) {
        return row.content == content && core::iequals(row.effect, stem);
    });
    return found == std::end(table) ? nullptr : found;
}

bool has_checked_forms(const std::string_view name) noexcept {
    const std::string_view stem = assets::effect_stem(name);
    return std::any_of(std::begin(table), std::end(table), [stem](const CheckedEffect& row) {
        return !row.drawn_as.empty() && core::iequals(row.effect, stem);
    });
}

std::vector<MountedEffect> own_shader_effects(const vfs::Vfs& filesystem, const std::span<const std::string> shaders) {
    const AssetAccess access{
        .exists = [&filesystem](const std::string_view path) { return static_cast<bool>(filesystem.stat(path)); },
        .model = {}, .sha256 = {}, .particle_system = {}};
    std::vector<MountedEffect> result;
    std::set<std::string> seen;
    for (const std::string& name : shaders) {
        const ShaderRoute route = shader_route(name, missing_material_effect(access, name));
        if (route != ShaderRoute::hand_adapter && route != ShaderRoute::planet && route != ShaderRoute::environment) continue;
        const auto stem = vfs::canonicalize(assets::effect_stem(name));
        if (!stem || !seen.insert(stem.value()).second) continue;
        result.push_back({name, assets::find_effect_file(filesystem, name), std::nullopt});
    }
    return result;
}

std::optional<assets::EffectVersion> read_effect_version(const vfs::Vfs& filesystem, const vfs::AssetRecord& file) {
    const auto bytes = effect_bytes(filesystem, file);
    if (!bytes) return std::nullopt;
    return file.canonical_path.ends_with(".fx") ? assets::effect_source_version(*bytes) : assets::effect_version(*bytes);
}

// Effects that no surface needs from the translation: the two for the outline of hidden units, which our own code draws, and the
// one the game measures the graphics card with. They look like effects for models, so the file alone does not tell.
static bool never_prepared(const std::string_view shader) noexcept {
    constexpr std::array<std::string_view, 3> names{"MeshOccludedUnit.fx", "RSkinOccludedUnit.fx", "FillRateTest.fx"};
    return std::any_of(names.begin(), names.end(), [shader](const std::string_view name) { return assets::same_effect(shader, name); });
}

// SAC-13 looks at the winning file, even when a mod overrides the game's copy.
static bool is_game_copy(const vfs::AssetRecord& copy) noexcept {
    return game_layer(copy.layer_id);
}

enum class ModelMarker { present, absent, unreadable };

static ModelMarker model_marker(const vfs::Vfs& filesystem, const vfs::AssetRecord& file) {
    const auto bytes = effect_bytes(filesystem, file);
    if (!bytes) return ModelMarker::unreadable;
    const auto effect = assets::read_compiled_effect(*bytes);
    if (!effect) return ModelMarker::unreadable;
    return assets::prepares_models(effect.value()) ? ModelMarker::present : ModelMarker::absent;
}

std::string unmarked_game_effect(const vfs::Vfs& filesystem, const std::string_view shader) {
    if (never_prepared(shader)) return {};
    const auto file = assets::find_effect_file(filesystem, shader);
    if (!file) return {};
    const auto copies = filesystem.candidates(file->canonical_path);
    if (!copies || !std::any_of(copies.value().begin(), copies.value().end(), is_game_copy)) return {};
    return model_marker(filesystem, *file) == ModelMarker::absent ? file->canonical_path : std::string{};
}

EffectSurvey survey_effects(const vfs::Vfs& filesystem) {
    EffectSurvey result;
    const auto files = filesystem.enumerate(assets::effect_folder);
    if (!files) return result;
    std::map<std::string, vfs::AssetRecord> mounted; // the names a model can say, each with the file it means
    for (const vfs::AssetRecord& file : files.value()) {
        const std::string_view name = assets::effect_file_name(file.canonical_path);
        if (name.empty() || assets::effect_stem(file.canonical_path).empty()) continue;
        // The plain name, and the name with its folder: that is another file when the shader folder has the name as well.
        const std::string_view folder = std::string_view(file.canonical_path).substr(assets::effect_folder.size(),
            file.canonical_path.rfind('/') + 1U - assets::effect_folder.size());
        for (const std::string_view said : {std::string_view{}, folder}) {
            std::string shader = std::string(said) + std::string(name) + ".fx";
            if (mounted.contains(shader)) continue;
            auto winner = assets::find_effect_file(filesystem, shader);
            const auto plain = mounted.find(std::string(name) + ".fx");
            if (winner && (plain == mounted.end() || plain->second != *winner)) mounted.emplace(std::move(shader), std::move(*winner));
        }
    }
    // No model of the game itself uses an effect without a route, so without a mod there is no gap.
    const auto layers = filesystem.layer_ids();
    const bool modded = !std::all_of(layers.begin(), layers.end(), game_layer);
    for (const auto& [shader, file] : mounted) {
        const ShaderRoute route = shader_route(shader, false);
        if (route == ShaderRoute::hand_adapter || route == ShaderRoute::planet || route == ShaderRoute::environment) {
            ++result.files_read;
            MountedEffect effect{shader, file, read_effect_version(filesystem, file)};
            // MT-10 applies even when this version is checked and the translator has no work.
            if (effect.version && !effect.version->anisotropic_textures.empty()) {
                if (const auto* selector = find_legacy_selector(shader))
                    result.filters.emplace(selector->program, effect.version->anisotropic_textures);
            }
            if (!effect.checked()) result.unchecked.push_back(std::move(effect));
        } else if (route == ShaderRoute::unhandled && modded && !never_prepared(shader)) {
            // An effect only a mod has is there for its models. One the game has too may be one the engine keeps for itself.
            const auto copies = filesystem.candidates(file.canonical_path);
            bool usable = copies && std::none_of(copies.value().begin(), copies.value().end(), is_game_copy);
            if (!usable) {
                ++result.files_read;
                usable = model_marker(filesystem, file) == ModelMarker::present;
            }
            if (usable) result.gaps.push_back(file.canonical_path);
        }
    }
    return result;
}

std::string unchecked_effect_line(const MountedEffect& effect, const std::string_view refusal) {
    std::string line = effect.shader + ": ";
    if (!effect.file) line += "its effect file was not found";
    else if (!effect.version) line += "the file from " + effect.file->layer_id + " cannot be read or described";
    else line += "version " + assets::to_hex(effect.version->content) + " from " + effect.file->layer_id
        + " is not one the game's own shader was checked against";
    if (refusal.empty()) return line + "; the translation draws it from the file";
    return line + "; it is not translated (" + std::string(refusal) + "), so the game's own shader draws it";
}

} // namespace eawr::scene
