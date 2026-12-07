#include "shader_probe_mode.hpp"

#include "revised_layer.hpp"
#include "shader_activation_owner.hpp"
#include "viewer_path.hpp"
#include "viewer_profile_arguments.hpp"
#include "eawr/assets/effect.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/mods/chain.hpp"
#include "eawr/mods/discovery.hpp"
#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/presentation/shader_runtime.hpp"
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
#include <sstream>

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

std::string_view reason_name(const report::Reason reason) noexcept {
    constexpr std::array<std::string_view, 23U> names{"opted_out", "malformed_policy", "unsupported_profile",
        "unsupported_state", "unsupported_semantic", "unsupported_option", "unsupported_resource",
        "unsupported_interface", "malformed_effect", "malformed_stage", "dependency_unavailable",
        "dependency_integrity", "dependency_abi", "compile_failure", "backend_failure", "reflection_failure",
        "admission_failure", "link_failure", "no_fallback", "missing_effect", "cache_failure", "budget_exceeded",
        "cancelled"};
    const auto index = static_cast<std::size_t>(reason);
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
            + std::string(reason_name(diagnostic.reason)) + "\",\"severity\":\""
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
    // Step 3 (#5418): a compiled effect lists its stage programs; a stage preshader refuses the whole stage. A source-form
    // effect is compiled by the runtime and is not counted here (-1).
    std::string form{"unknown"};
    long programs{-1}, preshader_programs{-1};
};

EffectAnswer answer_for(const activation::Generation& generation, std::string_view shader) {
    EffectAnswer answer;
    const auto identity = shader_material::routing::effect_identity(shader);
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
        answer.provider = std::string(provider_name(
            shader_material::routing::provider_refusal(resident->program, false, false)));
        answer.vertex_semantics = shader_material::vertex_semantic_names(resident->program.vertex_semantics);
    }
    return answer;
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
    const std::filesystem::path expansion = options.game_root / "corruption" / "Data";
    const std::filesystem::path base = options.game_root / "GameData" / "Data";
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
            const auto status = probe.open(package);
            runtime_report = "{\"path\":" + core::json_quote(ViewerPath::utf8(package)) + ",\"status\":"
                + std::to_string(static_cast<int>(status)) + ",\"diagnostic\":" + core::json_quote(probe.diagnostic()) + "}";
        }
        owner.set_trace(true);
        auto started = begin_mod_shaders(owner, *filesystem, roots, profile, host, shaders);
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
        if (const auto identity = shader_material::routing::effect_identity(entry.use.shader))
            uses << ",\"identity\":" << core::json_quote(identity.value());
        if (generation) {
            uses << ",\"route_on\":" << core::json_quote(final_route) << ",\"translator\":{\"effect_found\":"
                 << (answer.found ? "true" : "false") << ",\"admitted\":" << (answer.translated ? "true" : "false")
                 << ",\"variants\":" << answer.variants << ",\"translated_variants\":" << answer.translated_variants
                 << ",\"provider_refusal\":" << core::json_quote(answer.provider)
                 << ",\"vertex_semantics\":" << core::json_quote(answer.vertex_semantics) << ",\"form\":" << core::json_quote(answer.form) << ",\"programs\":" << answer.programs << ",\"preshader_programs\":" << answer.preshader_programs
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
        << ",\n  \"visible_meshes_by_route_on\":" << table(on_routes) << ",\n  \"runtime\":" << runtime_report << ",\n  \"activation\":" << activation
        << ",\n  \"not_evaluated\":[\"fog_variant\",\"skinning\"],\n  \"uses\":[\n" << uses.str() << "\n  ],\n  \"refusals\":[\n" << refusals.str() << "\n  ]\n}\n";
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
    state_->translation = OS::get_singleton()->get_cmdline_user_args().has("--eawr-shader-translation");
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
        UtilityFunctions::printerr(String::utf8(("EAWR shader probe: " + state.failure).c_str()));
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
