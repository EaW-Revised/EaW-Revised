#include "shader_probe_mode.hpp"

#include "revised_layer.hpp"
#include "shader_activation_owner.hpp"
#include "viewer_path.hpp"
#include "viewer_profile_arguments.hpp"
#include "viewer_log_path.hpp"
#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/assets/asset_names.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/assets/effect.hpp"
#include "eawr/assets/model_listing.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/mods/chain.hpp"
#include "eawr/mods/discovery.hpp"
#include "eawr/mods/game_layout.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/presentation/shader_runtime.hpp"
#include "eawr/scene/mesh_levels.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "eawr/vfs/vfs.hpp"
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace eawr::presentation::godot_backend {
namespace {
using namespace godot;
namespace activation = shader_activation;
namespace report = shader_report;

std::string utf8(const String& value) { return value.utf8().get_data(); }

std::string_view stage_name(const report::FailureStage stage) noexcept {
    constexpr std::array<std::string_view, 13U> names{"selection", "package_load", "preprocess", "effect_parse",
        "stage_input", "descriptor_scan", "stage_compile", "backend_translate", "reflection", "technique_admission",
        "godot_admission", "cache_read", "cache_write"};
    const auto index = static_cast<std::size_t>(stage);
    return index < names.size() ? names[index] : "unknown";
}

std::string_view route_name(const report::Route route) noexcept {
    switch (route) {
    case report::Route::translated: return "translated";
    case report::Route::hand_adapter_approximation: return "hand_adapter_approximation";
    case report::Route::surface_omitted: return "surface_omitted";
    case report::Route::missing_effect_green: return "missing_effect_green";
    }
    return "unknown";
}

std::string_view provider_name(const shader_material::routing::ProviderRefusal refusal) noexcept {
    using shader_material::routing::ProviderRefusal;
    switch (refusal) {
    case ProviderRefusal::none: return "none";
    case ProviderRefusal::fog_variant: return "fog_variant";
    case ProviderRefusal::colorization: return "colorization";
    case ProviderRefusal::vertex_attributes: return "vertex_attributes";
    case ProviderRefusal::skinning: return "skinning";
    case ProviderRefusal::bone_weights: return "bone_weights";
    case ProviderRefusal::changing_state: return "changing_state";
    }
    return "unknown";
}

std::string diagnostics_json(const std::vector<activation::Diagnostic>& diagnostics) {
    std::string out = "[";
    bool first = true;
    for (const auto& diagnostic : diagnostics) {
        out += first ? "" : ",";
        first = false;
        out += "{\"stage\":\"" + std::string(stage_name(diagnostic.stage)) + "\",\"reason\":\""
            + std::string(report::to_string(diagnostic.reason)) + "\",\"severity\":\""
            + (diagnostic.severity == report::Severity::error ? "error" : "warning") + "\"}";
    }
    return out + "]";
}

// What the translator answered for one effect identity (the key the renderer looks a surface up by).
struct EffectAnswer final {
    bool found{};
    bool translated{};
    std::size_t variants{}, translated_variants{};
    std::string provider{"none"};
    std::string vertex_semantics;
    std::string fallback;
    std::string diagnostics{"[]"};
    std::string best_technique, better_refused{"[]"}; // SAC-37: what the load admitted; each surface's own is in SurfaceUse
    // Step 3 (#5418): a compiled effect lists its stage programs; a stage preshader refuses the whole stage. A source-form
    // effect is compiled by the runtime and is not counted here (-1).
    std::string form{"unknown"};
    long programs{-1}, preshader_programs{-1};
};

EffectAnswer answer_for(const activation::Generation& generation, std::string_view shader) {
    EffectAnswer answer;
    const auto identity = shader_material::routing::mounted_identity(generation, shader);
    if (!identity) return answer;
    for (const auto& effect : generation.effects) {
        if (effect.input.effect != identity.value()) continue;
        answer.found = true;
        answer.variants = effect.variants.size();
        for (const auto& variant : effect.variants) if (variant.route == report::Route::translated) ++answer.translated_variants;
        answer.fallback = std::string(route_name(effect.fallback));
        std::vector<activation::Diagnostic> all = effect.diagnostics;
        for (const auto& variant : effect.variants) all.insert(all.end(), variant.diagnostics.begin(), variant.diagnostics.end());
        answer.diagnostics = diagnostics_json(all);
        const auto choice = activation::technique_choice(effect);
        answer.better_refused = "[";
        for (const auto& refused : choice.refused)
            answer.better_refused += (answer.better_refused.size() > 1U ? "," : "") + std::string("{\"technique\":") + core::json_quote(refused.technique->name)
                + ",\"reason\":" + core::json_quote(report::to_string(refused.diagnostic.reason))
                + ",\"detail\":" + core::json_quote(refused.technique->detail) + "}";
        answer.better_refused += "]";
        answer.form = effect.input.form == report::SelectedForm::compiled ? "compiled"
            : effect.input.form == report::SelectedForm::source ? "source" : "other";
        if (effect.input.form == report::SelectedForm::compiled) {
            if (const auto parsed = assets::read_compiled_effect(effect.input.bytes,
                    {.logical_path = effect.input.logical, .source_id = {}, .layer_id = {}})) {
                answer.programs = static_cast<long>(parsed.value().programs.size());
                answer.preshader_programs = 0;
                for (const auto& program : parsed.value().programs) if (!program.preshaders.empty()) ++answer.preshader_programs;
            }
        }
        break;
    }
    if (const auto* resident = shader_material::find(generation, identity.value())) {
        answer.translated = true;
        // The technique, its vertex data and its provider answer all come from the best admitted variant. One a plain surface
        // (no fog, no skinning) cannot use is refused at the load already (routing::drawable).
        for (const auto& effect : generation.effects) if (effect.input.effect == identity.value())
            answer.best_technique = activation::technique_label(effect, resident->technique);
        answer.provider = std::string(provider_name(
            shader_material::routing::provider_refusal(resident->program, false, false)));
        answer.vertex_semantics = shader_material::vertex_semantic_names(resident->program.vertex_semantics);
    }
    return answer;
}
// One visible surface the way the renderer meets it with translation on (S-25): the renderer tries the translated material
// first for every admitted effect, and only a refusal falls back to the surface's other route. `bound` is a real bind:
// provider refusals (fog, skinning, vertex payload, colorization shape), numeric parameter shapes, textures and engine
// providers are all decided by the renderer's own bind (GodotRenderer::shader_refusal), the call the unit viewer and the
// scene cache use. Not covered: the GPU upload after a successful bind and per-frame provider updates.
struct SurfaceUse final {
    std::string layer, shader, route_off;
    std::uint64_t surfaces{}, admitted{}, bound{}, skinned{}, skinned_bound{};
    std::map<std::string, std::uint64_t> refused; // refusal text -> surfaces
    std::map<std::string, std::uint64_t> techniques; // the technique a bound surface is drawn with -> surfaces
};

struct SurfaceTally final {
    std::uint64_t models_loaded{}, models_unloadable{}, surfaces{}, admitted{}, bound{}, refused{};
    std::map<std::string, std::uint64_t> outcomes, bound_by_route_off, refused_by_route_off;
    std::map<std::tuple<std::string, std::string, std::string>, SurfaceUse> uses;
    struct Reason final { std::uint64_t surfaces{}; std::map<std::string, std::uint64_t> by_shader; };
    std::map<std::string, Reason> reasons;
    // Surfaces refused for absent engine inputs, by the exact set of inputs they lack (refusal text names all of them).
    std::map<std::set<std::string>, Reason> absent_sets;
};

// The refusal text lists the absent inputs after this marker, comma separated, ending at the semicolon.
std::set<std::string> absent_inputs_of(const std::string& refusal) {
    constexpr std::string_view marker = "required engine input is absent: ";
    std::set<std::string> names;
    const auto at = refusal.find(marker);
    if (at == std::string::npos) return names;
    const auto begin = at + marker.size();
    const auto end = std::min(refusal.find(';', begin), refusal.size());
    std::size_t from = begin;
    while (from < end) {
        auto to = refusal.find(',', from);
        if (to == std::string::npos || to > end) to = end;
        std::string name = refusal.substr(from, to - from);
        while (!name.empty() && name.front() == ' ') name.erase(name.begin());
        if (!name.empty()) names.insert(name);
        from = to + 1U;
    }
    return names;
}

std::string count_table(const std::map<std::string, std::uint64_t>& rows) {
    std::string out = "{";
    bool head = true;
    for (const auto& [name, count] : rows) {
        out += (head ? "" : ",") + core::json_quote(name) + ":" + std::to_string(count);
        head = false;
    }
    return out + "}";
}

std::string folded_name(std::string_view value) {
    std::string result(value);
    for (char& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return result;
}

// Walks every winning model once, fully loaded, and asks the renderer for each visible, LOD-selected surface whether the
// translated material binds. The texture resolver is memoised per declared name: it still decodes each distinct texture
// once, so "texture resource is unavailable" is a real answer, but a texture shared by thousands of surfaces is not
// decoded thousands of times.
SurfaceTally tally_surfaces(const vfs::Vfs& filesystem, GodotRenderer& renderer, const float mesh_detail) {
    SurfaceTally tally;
    const scene::AssetAccess access{
        .exists = [&filesystem](const std::string_view path) { return static_cast<bool>(filesystem.stat(path)); },
        .model = {}, .sha256 = {}, .particle_system = {}};
    auto models = assets::list_models(filesystem);
    if (!models) return tally;
    std::map<std::string, bool> missing_cache;
    for (const vfs::AssetRecord& record : models.value()) {
        auto loaded = assets::load_model(filesystem, record.canonical_path);
        if (!loaded) { ++tally.models_unloadable; continue; }
        ++tally.models_loaded;
        const assets::Model& model = loaded.value();
        int highest_lod = -1;
        for (const assets::Mesh& mesh : model.meshes) highest_lod = std::max(highest_lod, scene::mesh_levels(mesh.name).lod);
        const int selected_lod = mesh_detail < 0.0F ? -1 : scene::selected_mesh_lod(highest_lod, mesh_detail);
        for (const assets::Mesh& mesh : model.meshes) {
            if (!mesh.visible) continue;
            if (mesh_detail >= 0.0F && !scene::mesh_lod_selected(scene::mesh_levels(mesh.name), selected_lod)) continue;
            for (const assets::Submesh& surface : mesh.submeshes) {
                ++tally.surfaces;
                const std::string key = folded_name(surface.shader);
                auto missing = missing_cache.find(key);
                if (missing == missing_cache.end())
                    missing = missing_cache.emplace(key, scene::missing_material_effect(access, surface.shader)).first;
                const std::string route_off = std::string(scene::to_string(scene::shader_route(surface.shader, missing->second, false)));
                // The environment, a stencil volume and an absent effect never reach the renderer's translated upload.
                const bool reaches_renderer = route_off != "environment" && route_off != "intentional_skip" && route_off != "missing_effect";
                const bool admitted = reaches_renderer && renderer.admitted_shader(surface.shader);
                auto& use = tally.uses[{record.layer_id, key, route_off}];
                if (use.shader.empty()) { use.layer = record.layer_id; use.shader = surface.shader; use.route_off = route_off; }
                const bool skinned = !surface.skin_bones.empty();
                ++use.surfaces; use.skinned += skinned ? 1U : 0U;
                std::string outcome = route_off;
                if (admitted) {
                    ++tally.admitted; ++use.admitted;
                    std::string technique;
                    const std::string refusal = renderer.shader_refusal(surface, &technique);
                    if (refusal.empty()) {
                        ++tally.bound; ++use.bound; use.skinned_bound += skinned ? 1U : 0U; ++tally.bound_by_route_off[route_off];
                        ++use.techniques[technique];
                        outcome = "translated";
                    } else {
                        ++tally.refused; ++tally.refused_by_route_off[route_off]; ++use.refused[refusal];
                        auto& reason = tally.reasons[refusal];
                        ++reason.surfaces; ++reason.by_shader[surface.shader];
                        if (auto absent = absent_inputs_of(refusal); !absent.empty()) {
                            auto& lacking = tally.absent_sets[std::move(absent)];
                            ++lacking.surfaces; ++lacking.by_shader[surface.shader];
                        }
                        outcome = "refused_then_" + route_off;
                    }
                }
                ++tally.outcomes[outcome];
            }
        }
    }
    return tally;
}

// Ranks the absent engine inputs by the surfaces they block. `blocked` counts every refused surface that lacks the input;
// `sole` those that lack only it (supplying it alone is enough as far as this check goes); `greedy` orders the inputs by how
// many more surfaces each one frees once the earlier ones are supplied. A freed surface can still meet a later refusal.
std::string absent_inputs_json(const SurfaceTally& tally) {
    std::map<std::string, std::uint64_t> blocked, sole;
    std::map<std::string, std::map<std::string, std::uint64_t>> shaders;
    std::set<std::string> all;
    std::uint64_t total = 0U;
    for (const auto& [names, reason] : tally.absent_sets) {
        total += reason.surfaces;
        for (const auto& name : names) {
            all.insert(name); blocked[name] += reason.surfaces;
            for (const auto& [shader, count] : reason.by_shader) shaders[name][shader] += count;
        }
        if (names.size() == 1U) sole[*names.begin()] += reason.surfaces;
    }
    std::ostringstream out;
    out << "{\"surfaces\":" << total << ",\"by_input\":[";
    std::vector<std::pair<std::string, std::uint64_t>> ranked(blocked.begin(), blocked.end());
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    for (std::size_t i = 0; i < ranked.size(); ++i) {
        const auto& name = ranked[i].first;
        std::vector<std::pair<std::string, std::uint64_t>> top(shaders[name].begin(), shaders[name].end());
        std::stable_sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        out << (i ? "," : "") << "{\"input\":" << core::json_quote(name) << ",\"blocked\":" << ranked[i].second
            << ",\"sole\":" << sole[name] << ",\"shaders\":{";
        for (std::size_t j = 0; j < top.size() && j < 8U; ++j) out << (j ? "," : "") << core::json_quote(top[j].first) << ":" << top[j].second;
        out << "}}";
    }
    out << "],\"greedy\":[";
    std::set<std::string> chosen;
    std::uint64_t freed = 0U;
    for (std::size_t step = 0; step < all.size(); ++step) {
        std::string best; std::uint64_t best_total = 0U; bool any = false;
        for (const auto& candidate : all) {
            if (chosen.contains(candidate)) continue;
            std::uint64_t reach = 0U;
            for (const auto& [names, reason] : tally.absent_sets)
                if (std::all_of(names.begin(), names.end(), [&](const auto& n) { return n == candidate || chosen.contains(n); })) reach += reason.surfaces;
            if (!any || reach > best_total) { best = candidate; best_total = reach; any = true; }
        }
        if (!any) break;
        chosen.insert(best);
        out << (step ? "," : "") << "{\"input\":" << core::json_quote(best) << ",\"adds\":" << best_total - freed
            << ",\"cumulative_unblocked\":" << best_total << "}";
        freed = best_total;
    }
    out << "],\"sets\":[";
    std::vector<std::pair<std::string, std::uint64_t>> sets;
    for (const auto& [names, reason] : tally.absent_sets) {
        std::string text;
        for (const auto& name : names) text += (text.empty() ? "" : "+") + name;
        sets.emplace_back(text, reason.surfaces);
    }
    std::stable_sort(sets.begin(), sets.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    for (std::size_t i = 0; i < sets.size() && i < 24U; ++i)
        out << (i ? "," : "") << "{\"inputs\":" << core::json_quote(sets[i].first) << ",\"surfaces\":" << sets[i].second << "}";
    out << "]}";
    return out.str();
}

std::string surfaces_json(const SurfaceTally& tally, const std::uint64_t header_visible_meshes) {
    std::ostringstream out;
    out << "{\"visible_surfaces\":" << tally.surfaces << ",\"header_visible_meshes\":" << header_visible_meshes
        << ",\"models_loaded\":" << tally.models_loaded << ",\"models_unloadable\":" << tally.models_unloadable
        << ",\"admitted\":" << tally.admitted << ",\"bound\":" << tally.bound << ",\"refused_at_bind\":" << tally.refused
        << ",\"outcomes\":" << count_table(tally.outcomes) << ",\"bound_by_route_off\":" << count_table(tally.bound_by_route_off)
        << ",\"refused_by_route_off\":" << count_table(tally.refused_by_route_off) << ",\"reasons\":[";
    std::vector<std::pair<std::string, const SurfaceTally::Reason*>> ranked;
    for (const auto& [text, reason] : tally.reasons) ranked.emplace_back(text, &reason);
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.second->surfaces > b.second->surfaces; });
    bool head = true;
    for (const auto& [text, reason] : ranked) {
        std::vector<std::pair<std::string, std::uint64_t>> shaders(reason->by_shader.begin(), reason->by_shader.end());
        std::stable_sort(shaders.begin(), shaders.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        out << (head ? "" : ",") << "{\"reason\":" << core::json_quote(text) << ",\"surfaces\":" << reason->surfaces << ",\"shaders\":{";
        for (std::size_t i = 0; i < shaders.size() && i < 8U; ++i)
            out << (i ? "," : "") << core::json_quote(shaders[i].first) << ":" << shaders[i].second;
        out << "}}";
        head = false;
    }
    out << "],\"absent_inputs\":" << absent_inputs_json(tally) << ",\"uses\":[";
    head = true;
    for (const auto& [key, use] : tally.uses) {
        out << (head ? "" : ",\n") << "    {\"layer\":" << core::json_quote(use.layer) << ",\"shader\":" << core::json_quote(use.shader)
            << ",\"route_off\":" << core::json_quote(use.route_off) << ",\"surfaces\":" << use.surfaces << ",\"admitted\":" << use.admitted
            << ",\"bound\":" << use.bound << ",\"skinned\":" << use.skinned << ",\"skinned_bound\":" << use.skinned_bound
            << ",\"techniques\":" << count_table(use.techniques) << ",\"refused\":" << count_table(use.refused) << "}";
        head = false;
    }
    out << "]}";
    return out.str();
}
} // namespace

struct ShaderProbeMode::State final {
    struct Options final {
        std::filesystem::path game_root, mod_root, report_path, known_chains;
        // A workshop id whose whole launch chain is resolved from the installed mods (known chains + modinfo), like the census.
        std::string mod_id;
    };
    Options options;
    bool translation{};
    // MeshDetail at full detail: the draw selection (scene/mesh_levels.hpp) counts one authored _LODn level per model.
    float mesh_detail{1.0F};
    bool completed{};
    int exit_code{0};
    std::string failure, profile, mod_name, runtime_report{"null"};
    std::vector<std::string> layers;
    std::optional<vfs::Vfs> filesystem;
    std::shared_ptr<GodotShaderCache> shaders;
    ShaderActivationOwner owner;

    [[nodiscard]] bool run(Node3D& host);
    [[nodiscard]] bool write(const std::string& text) const {
        std::ofstream file(options.report_path, std::ios::binary | std::ios::trunc);
        file << text;
        return static_cast<bool>(file);
    }
};

bool ShaderProbeMode::State::run(Node3D& host) {
    const auto folders = mods::game_folders(options.game_root);
    const std::filesystem::path expansion = folders.expansion / "Data";
    const std::filesystem::path base = folders.base / "Data";
    if (!std::filesystem::is_directory(base)) { failure = "shader probe requires a root with GameData/Data"; return false; }
    std::vector<vfs::LayerRoot> roots;
    if (!options.mod_id.empty()) {
        if (options.mod_root.empty()) { failure = "--eawr-shader-probe-mod needs --eawr-mod-root (any installed workshop mod folder)"; return false; }
        std::filesystem::path library = options.mod_root.parent_path();
        for (int i = 0; i < 4 && library.has_parent_path(); ++i) library = library.parent_path();
        mods::DiscoveryInput discovery;
        discovery.walk_trees = false;
        discovery.steam_libraries.push_back(library);
        auto catalog = mods::discover(discovery);
        mods::read_mod_metadata(catalog);
        mods::KnownChains known;
        if (!options.known_chains.empty()) {
            std::ifstream file(options.known_chains, std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            if (!file || text.empty()) { failure = "the known-chains file is unreadable"; return false; }
            known = mods::parse_known_chains(text);
        }
        mods::apply_known_chains(catalog, known);
        const std::string key = "workshop:" + options.mod_id;
        const auto* record = mods::find_chain_record(catalog.records, key);
        if (!record || !record->has_data) { failure = "mod " + options.mod_id + " is not installed on this host"; return false; }
        mod_name = record->name;
        const auto resolved = mods::resolve_chain(key, catalog.records, known);
        if (!std::filesystem::is_directory(expansion)) { failure = "the profile requires corruption/Data"; return false; }
        profile = "remake";
        for (const auto& layer : resolved.layers) {
            const auto* mod = mods::find_chain_record(catalog.records, layer);
            if (!mod) { failure = "missing chain layer " + layer; return false; }
            roots.emplace_back(layer, vfs::mod_data_root(std::filesystem::path(mod->root)));
        }
        roots.emplace_back("expansion", expansion);
    } else if (!options.mod_root.empty()) {
        if (!std::filesystem::is_directory(expansion)) { failure = "the Remake profile requires corruption/Data"; return false; }
        profile = "remake";
        for (const auto& layer : vfs::mod_chain_roots(options.mod_root)) roots.push_back(layer);
        roots.emplace_back("expansion", expansion);
    } else {
        profile = std::filesystem::is_directory(expansion) ? "foc" : "eaw";
        if (profile == "foc") roots.emplace_back("expansion", expansion);
    }
    roots.emplace_back("base", base);
    std::vector<vfs::MountSpec> specs;
    mount_revised_layer(roots);
    auto chain = vfs::resolve_manifest_chain(roots);
    if (!chain) { failure = core::format_diagnostic(chain.error()); return false; }
    for (auto& manifest : chain.value()) {
        layers.push_back(manifest.mount.layer_id);
        specs.push_back(std::move(manifest.mount));
    }
    auto mounted = vfs::Vfs::mount(specs);
    if (!mounted) { failure = core::format_diagnostic(mounted.error()); return false; }
    filesystem.emplace(std::move(mounted.value()));

    std::string activation = "null";
    if (translation) {
        shaders = std::make_shared<GodotShaderCache>();
        {
            // The same package location the activation owner opens (<release>/godot/<exe> -> <release>/shader-runtime):
            // recorded so a translation-ON run that finds no package says why.
            const auto executable = ViewerPath(utf8(OS::get_singleton()->get_executable_path())).native();
            const auto package = executable.parent_path().parent_path() / "shader-runtime";
            shader_runtime::Runtime probe;
            const auto status = probe.verify(package);
            runtime_report = "{\"path\":" + core::json_quote(ViewerPath::utf8(package)) + ",\"status\":"
                + std::to_string(static_cast<int>(status)) + ",\"diagnostic\":" + core::json_quote(probe.diagnostic()) + "}";
        }
        owner.set_trace(true);
        auto started = begin_mod_shaders(owner, *filesystem, roots, profile, host, shaders,
            select_mod_shaders(scene::TranslationPolicy::all, *filesystem));
        if (!started) { failure = core::format_diagnostic(started.error()); return false; }
        while (!owner.step(1U)) {}
        if (!owner.generation()) { failure = "the shader activation published no generation"; return false; }
        if (const auto receipt = owner.receipt()) {
            const auto& work = receipt->work;
            activation = "{\"elapsed_us\":" + std::to_string(receipt->elapsed_us) + ",\"effects\":" + std::to_string(receipt->effects)
                + ",\"resident_cpu_bytes\":" + std::to_string(receipt->resident_bytes)
                + ",\"source_compilations\":" + std::to_string(work.source_compilations)
                + ",\"translations\":" + std::to_string(work.translations) + ",\"cache_hits\":" + std::to_string(work.cache_hits)
                + ",\"admissions\":" + std::to_string(work.admissions) + ",\"prewarms\":" + std::to_string(work.prewarms) + "}";
        }
    }

    std::ostringstream refusals;
    {
        bool head = true;
        for (const auto& row : owner.refusal_log()) {
            refusals << (head ? "" : ",\n") << "    {\"effect\":" << core::json_quote(row.effect) << ",\"code\":" << core::json_quote(row.code)
                     << ",\"message\":" << core::json_quote(row.message) << "}";
            head = false;
        }
    }
    const auto audit = scene::audit_model_shaders(*filesystem, nullptr, true, mesh_detail);
    const auto generation = translation ? owner.generation() : nullptr;

    // Per surface (not per effect): what the renderer's own bind does with each visible surface, translator ON.
    std::string surfaces = "null";
    if (generation) {
        GodotRenderer renderer(host, shaders);
        auto textures = std::make_shared<std::map<std::string, std::optional<std::string>>>();
        const vfs::Vfs& mounted = *filesystem;
        renderer.set_shader_generation(generation,
            [textures, &mounted](std::string_view declared, ComposeTextureCache*) -> std::optional<GodotRenderer::ShaderTexture> {
                const std::string name(declared);
                auto found = textures->find(name);
                if (found == textures->end()) {
                    std::optional<std::string> identity;
                    // The shared resolver (ANR-01); a probe's misses are expected, so no miss report.
                    const auto path = assets::probe_texture(mounted, declared);
                    if (!path.empty() && assets::load_texture(mounted, path)) identity = path;
                    found = textures->emplace(name, std::move(identity)).first;
                }
                if (!found->second) return std::nullopt;
                return GodotRenderer::ShaderTexture{*found->second, {}};
            });
        renderer.set_camera(FixedCamera{});
        surfaces = surfaces_json(tally_surfaces(*filesystem, renderer, mesh_detail), audit.visible_meshes);
    }

    std::map<std::string, std::uint64_t> off_routes, on_routes;
    std::ostringstream uses;
    bool first = true;
    for (const auto& entry : audit.routes) {
        const std::string route = std::string(scene::to_string(entry.route));
        off_routes[route] += entry.use.meshes;
        EffectAnswer answer;
        if (generation) answer = answer_for(*generation, entry.use.shader);
        // With translation on, only a surface no other route handles is drawn by the translated material.
        std::string final_route = route;
        if (generation && entry.route == scene::ShaderRoute::unhandled)
            final_route = answer.translated && answer.provider == "none" ? "translated" : "unhandled";
        on_routes[generation ? final_route : route] += entry.use.meshes;
        uses << (first ? "" : ",\n") << "    {\"layer\":" << core::json_quote(entry.use.layer)
             << ",\"shader\":" << core::json_quote(entry.use.shader) << ",\"meshes\":" << entry.use.meshes
             << ",\"models\":" << entry.use.models << ",\"route_off\":" << core::json_quote(route)
             << ",\"example_model\":" << core::json_quote(entry.use.example_model);
        if (const auto identity = generation ? shader_material::routing::mounted_identity(*generation, entry.use.shader)
                                            : shader_material::routing::effect_identity(entry.use.shader))
            uses << ",\"identity\":" << core::json_quote(identity.value());
        if (generation) {
            uses << ",\"route_on\":" << core::json_quote(final_route) << ",\"translator\":{\"effect_found\":"
                 << (answer.found ? "true" : "false") << ",\"admitted\":" << (answer.translated ? "true" : "false")
                 << ",\"variants\":" << answer.variants << ",\"translated_variants\":" << answer.translated_variants
                 << ",\"provider_refusal\":" << core::json_quote(answer.provider)
                 << ",\"vertex_semantics\":" << core::json_quote(answer.vertex_semantics) << ",\"form\":" << core::json_quote(answer.form) << ",\"programs\":" << answer.programs << ",\"preshader_programs\":" << answer.preshader_programs
                 << ",\"best_technique\":" << core::json_quote(answer.best_technique) << ",\"better_refused\":" << answer.better_refused
                 << ",\"diagnostics\":" << answer.diagnostics << "}";
        }
        uses << "}";
        first = false;
    }
    const auto table = [](const std::map<std::string, std::uint64_t>& rows) {
        std::string out = "{";
        bool head = true;
        for (const auto& [name, count] : rows) {
            out += (head ? "" : ",") + core::json_quote(name) + ":" + std::to_string(count);
            head = false;
        }
        return out + "}";
    };
    std::ostringstream layer_list;
    for (std::size_t i = 0; i < layers.size(); ++i) layer_list << (i ? "," : "") << core::json_quote(layers[i]);

    std::ostringstream out;
    out << "{\n  \"mode\":\"shader_probe\",\n  \"translation\":" << (translation ? "true" : "false")
        << ",\n  \"mod_id\":" << core::json_quote(options.mod_id) << ",\n  \"mod_name\":" << core::json_quote(mod_name) << ",\n  \"mesh_detail\":" << mesh_detail << ",\n  \"profile\":" << core::json_quote(profile) << ",\n  \"layers\":[" << layer_list.str() << "]"
        << ",\n  \"models_scanned\":" << audit.models_scanned << ",\n  \"models_unreadable\":" << audit.models_unreadable
        << ",\n  \"visible_meshes\":" << audit.visible_meshes << ",\n  \"visible_meshes_by_route_off\":" << table(off_routes)
        << ",\n  \"visible_meshes_by_route_on\":" << table(on_routes) << ",\n  \"surfaces\":" << surfaces << ",\n  \"runtime\":" << runtime_report << ",\n  \"activation\":" << activation
        << ",\n  \"not_evaluated\":[\"fog_variant\"],\n  \"uses\":[\n" << uses.str() << "\n  ],\n  \"refusals\":[\n" << refusals.str() << "\n  ]\n}\n";
    if (!write(out.str())) { failure = "the report could not be written"; return false; }
    return true;
}

bool ShaderProbeMode::requested() {
    const PackedStringArray arguments = OS::get_singleton()->get_cmdline_user_args();
    for (int64_t index = 0; index < arguments.size(); ++index)
        if (utf8(arguments[index]) == "--eawr-shader-probe") return true;
    return false;
}

ShaderProbeMode::ShaderProbeMode() : state_(std::make_unique<State>()) {
    State::Options& options = state_->options;
    const PackedStringArray arguments = viewer_profile_arguments();
    for (int64_t index = 0; index + 1 < arguments.size(); ++index) {
        const std::string argument = utf8(arguments[index]);
        const std::string value = utf8(arguments[index + 1]);
        bool consumed = true;
        if (argument == "--eawr-game-root") options.game_root = ViewerPath{value}.native();
        else if (argument == "--eawr-mod-root") options.mod_root = ViewerPath{value}.native();
        else if (argument == "--eawr-shader-probe") options.report_path = ViewerPath{value}.native();
        else if (argument == "--eawr-shader-probe-mod") options.mod_id = value;
        else if (argument == "--eawr-shader-probe-chains") options.known_chains = ViewerPath{value}.native();
        else consumed = false;
        if (consumed) ++index;
    }
    // The probe translates every effect or none, and only when asked.
    state_->translation = named_shader_policy().value_or(scene::TranslationPolicy::off) != scene::TranslationPolicy::off;
}
ShaderProbeMode::~ShaderProbeMode() = default;

bool ShaderProbeMode::ready(Node3D& host) {
    State& state = *state_;
    state.completed = true;
    if (state.options.report_path.empty()) {
        UtilityFunctions::printerr("--eawr-shader-probe needs a report path");
        state.exit_code = 2;
        return false;
    }
    if (!state.run(host)) {
        UtilityFunctions::printerr(viewer_log_text("EAWR shader probe: " + state.failure));
        state.exit_code = 2;
        static_cast<void>(state.write("{\"mode\":\"shader_probe\",\"failed\":" + core::json_quote(state.failure) + "}\n"));
        return false;
    }
    return true;
}

std::optional<int> ShaderProbeMode::process() {
    return state_->completed ? std::optional<int>(state_->exit_code) : std::nullopt;
}

} // namespace eawr::presentation::godot_backend
