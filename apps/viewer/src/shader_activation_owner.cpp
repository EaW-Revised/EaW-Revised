#include "shader_activation_owner.hpp"
#include "environment_texture.hpp"
#include "compose_texture_cache.hpp"
#include "shader_prewarm_diagnostics.hpp"
#include "viewer_path.hpp"
#include "eawr/core/json_text.hpp"
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include "eawr/scene/scene.hpp"
#include "eawr/assets/asset_names.hpp"
#include "eawr/assets/effect_file.hpp"
#include "eawr/core/text.hpp"
#include "eawr/mods/chain.hpp"
#include "eawr/platform/effect_attempts.hpp"
#include "eawr/presentation/lighting/effect_fog.hpp"
#include "eawr/presentation/shader_activation_mods.hpp"
#include "eawr/presentation/shader_bone_palette.hpp" // include-guard: keep -- refusal_of uses shader_bone_palette::refusal_code
#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/presentation/translator_state.hpp"
#include "eawr/presentation/space/environment_scene.hpp"
#include "eawr/presentation/space/space.hpp"
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <algorithm>
#include <chrono>
#include <ostream>

namespace eawr::presentation::godot_backend {
namespace {
// ST-O1 (docs/ui/ui-settings.md): detail controls are disabled/stored-only.
// This desktop policy is the same for player and evidence runs. The UI work
// can replace it with applied settings without making stored-only fields live.
constexpr std::array<std::uint32_t, 2U> desktop_detail_policy{3U, 2U};
std::string utf8(const godot::String& value) { return value.utf8().get_data(); }
std::optional<GodotRenderer::ShaderTexture> resolve_shader_texture(const vfs::Vfs& mounted, std::string_view declared,
    const bool environment_texture, ComposeTextureCache* compose) {
    auto path = assets::resolve_texture_name("data/art/textures/", declared,
        [&](std::string_view name) { return bool(mounted.stat(name)); });
    if (path.empty()) return {};
    if (environment_texture && compose) {
        auto held = compose->shader_texture(mounted, path);
        if (!held) return {};
        // Block-compressed pixels already have the exact layout normalize_texture returns.
        if (held->format == assets::PixelFormat::bgra8 || held->format == assets::PixelFormat::bgr8
            || held->format == assets::PixelFormat::l8 || held->format == assets::PixelFormat::rgba8) {
            if (auto normal = space::normalize_texture(*held))
                held = std::make_shared<const assets::Texture>(std::move(normal.value()));
        }
        return std::pair{std::move(path), std::move(held)};
    }
    auto loaded = environment_texture ? load_environment_texture(mounted, path) : assets::load_texture(mounted, path);
    if (!loaded) return {};
    // RGBA rows top-left where the decoder kept BGRA/BGR channels or bottom-left rows: the renderer uploads the bytes as they
    // are, and the hand adapters normalize the same textures first.
    if (auto normal = space::normalize_texture(loaded.value())) return std::pair{std::move(path), std::make_shared<const assets::Texture>(std::move(normal.value()))};
    return std::pair{std::move(path), std::make_shared<const assets::Texture>(std::move(loaded).value())};
}
void log_shader_note(const std::string& note) {
    godot::UtilityFunctions::print(godot::String::utf8(("EAWR shader translation: " + note).c_str()));
}
// The translator's reason for an effect it admitted nothing of (no compiler or shader text).
std::string refusal_of(const shader_activation::EffectResult& effect, const std::vector<shader_material::Compiler::Refusal>& refusals) {
    if (effect.input.snapshot_failure) return std::string(shader_report::to_string(effect.input.snapshot_failure->reason));
    // SAC-27: the bone and vertex format steps' own sentences say more than the reason they are filed under.
    for (const auto& row : refusals) if (row.effect == effect.input.effect
        && (row.code == presentation::shader_bone_palette::refusal_code || row.code == "EAWR-SHADER-VERTEX-0001")) return row.message;
    // SAC-15: what the best technique failed on says more than that none passed.
    if (const auto choice = shader_activation::technique_choice(effect); !choice.taken && !choice.refused.empty()) {
        const auto& best = choice.refused.front();
        return std::string(shader_report::to_string(best.diagnostic.reason))
            + (best.technique->detail.empty() ? "" : ": " + shader_report::escaped(best.technique->detail));
    }
    return effect.diagnostics.empty() ? std::string("unknown") : std::string(shader_report::to_string(effect.diagnostics.front().reason));
}
// SAC-41: the helper was lost for the rest of a `gaps` load; its own line said so once for all effects.
bool translator_missing(const shader_activation::Generation& generation, const shader_activation::EffectResult& effect) {
    if (!generation.gaps_only) return false;
    const auto* first = effect.diagnostics.empty() ? nullptr : &effect.diagnostics.front();
    for (const auto& variant : effect.variants) if (!first && !variant.diagnostics.empty()) first = &variant.diagnostics.front();
    return first && first->reason == shader_report::Reason::dependency_unavailable;
}
// CEV-08: one line per effect whose mounted file is not a checked version: drawn from the file, or by our own shader and why.
void log_unchecked_effects(const shader_activation::Generation& generation, const ShaderSelection& selection,
    const std::vector<shader_material::Compiler::Refusal>& refusals) {
    for (const auto& item : selection.unchecked) {
        const auto identity = shader_material::routing::effect_identity(item.place());
        std::string refusal = "missing_effect";
        bool missing{};
        if (identity) for (const auto& effect : generation.effects) if (effect.input.effect == identity.value()) {
            const bool drawn = shader_material::find(generation, identity.value()) != nullptr;
            refusal = drawn ? std::string() : refusal_of(effect, refusals);
            missing = !drawn && translator_missing(generation, effect);
        }
        if (missing) continue;
        // The layer's name comes from the mod.
        log_shader_note(shader_report::escaped(scene::unchecked_effect_line(item, refusal)));
    }
}
// SAC-15: one line per refused effect, with the translator's reason (no compiler or shader text); for `gaps` also the counts.
void log_refused(const shader_activation::Generation& generation, const ShaderSelection& selection,
    const std::vector<shader_material::Compiler::Refusal>& refusals) {
    std::size_t admitted{};
    for (const auto& effect : generation.effects) {
        if (const auto* drawn = shader_material::find(generation, effect.input.effect)) {
            ++admitted;
            if (const auto& note = drawn->program.filter_note; !note.empty()) // S-31
                godot::UtilityFunctions::print(godot::String::utf8(("EAWR shader translation: "
                    + shader_report::escaped(effect.input.effect) + ": " + note).c_str()));
            continue;
        }
        if (!generation.gaps_only && effect.input.form == shader_report::SelectedForm::absent) continue; // only our own shader has it
        if (std::binary_search(generation.unchecked.begin(), generation.unchecked.end(), effect.input.effect)) continue; // named already
        if (translator_missing(generation, effect)) continue;
        // capture_notes named these already.
        if (effect.input.snapshot_failure && (effect.input.snapshot_failure->reason == shader_report::Reason::source_effect
            || effect.input.snapshot_failure->reason == shader_report::Reason::failed_before)) continue;
        godot::UtilityFunctions::print(godot::String::utf8(((generation.gaps_only ? "EAWR shader gaps: " : "EAWR shader translation: ")
            + shader_report::refusal_line(effect.input.effect, refusal_of(effect, refusals))).c_str()));
    }
    if (!generation.gaps_only) return;
    godot::UtilityFunctions::print(godot::String::utf8(("EAWR shader gaps: shaders=" + std::to_string(selection.gaps.size())
        + " unchecked=" + std::to_string(selection.unchecked.size())
        + " translated=" + std::to_string(admitted) + " effects_read=" + std::to_string(selection.effects_read)
        + " select_us=" + std::to_string(selection.elapsed_us)).c_str()));
}
// A step waits this long for an effect that is still being prepared, so stored effects cost no extra frame each.
constexpr std::chrono::milliseconds prepare_wait{5};
// Where a release keeps the two parts: <release>/shader-runtime beside <release>/godot/Godot.exe, and the helper in the project.
// No drive search, mod-owned DLL path or mutable package manifest is trusted.
struct TranslatorFiles final { std::filesystem::path package, helper; };
TranslatorFiles translator_files() {
    const auto executable = ViewerPath(utf8(godot::OS::get_singleton()->get_executable_path())).native();
    return {executable.parent_path().parent_path() / "shader-runtime",
        ViewerPath(utf8(godot::ProjectSettings::get_singleton()->globalize_path("res://common/eawr_shader_helper.exe"))).native()};
}
shader_activation::TranslatorState& translator_state() {
    static shader_activation::TranslatorState state;
    return state;
}
void say_off(const std::string& problem) {
    translator_state().off(problem);
    if (const auto line = translator_state().take_line(); !line.empty()) log_shader_note(line);
}
} // namespace
std::optional<scene::TranslationPolicy> named_shader_policy() {
    std::optional<scene::TranslationPolicy> policy;
    const auto arguments = godot::OS::get_singleton()->get_cmdline_user_args();
    for (std::int64_t index = 0; index < arguments.size(); ++index) {
        const auto argument = utf8(arguments[index]);
        if (!scene::is_translation_argument(argument)) continue;
        const auto parsed = scene::parse_translation_policy(argument);
        if (!parsed) godot::UtilityFunctions::printerr("EAWR shader translation: unknown value, use off, gaps or all; translation stays off");
        policy = parsed.value_or(scene::TranslationPolicy::off);
    }
    return policy;
}
scene::TranslationPolicy requested_shader_policy() {
    // A policy named on the command line reports what is missing for each effect instead of being off without the translator.
    if (const auto named = named_shader_policy()) return *named;
    if (scene::default_translation_policy == scene::TranslationPolicy::off) return scene::TranslationPolicy::off;
    std::error_code error;
    const bool found = std::filesystem::is_regular_file(translator_files().package / "manifest.json", error); // anew for each mod setup
    if (!found) say_off("the translator package is not installed");
    return found ? scene::default_translation_policy : scene::TranslationPolicy::off;
}
// SAC-16: the folder that holds `shader-cache` and `shader-attempts`. Normally this window's own user data; the launcher names the
// first window's for its extra windows (--eawr-shader-store), so a mod is prepared once for all of them.
static std::filesystem::path shader_store_root() {
    auto* os = godot::OS::get_singleton();
    const auto arguments = os->get_cmdline_user_args();
    for (std::int64_t index = 0; index + 1 < arguments.size(); ++index)
        if (utf8(arguments[index]) == "--eawr-shader-store" && !arguments[index + 1].is_empty())
            return ViewerPath(utf8(arguments[index + 1])).native();
    return ViewerPath(utf8(os->get_user_data_dir())).native();
}
ShaderSelection select_mod_shaders(const scene::TranslationPolicy policy, const vfs::Vfs& mounted) {
    ShaderSelection selection{.policy = policy, .gaps = {}, .unchecked = {}, .effects_read = {}, .elapsed_us = {}};
    if (policy != scene::TranslationPolicy::gaps) return selection;
    const auto started = std::chrono::steady_clock::now();
    auto survey = scene::survey_effects(mounted);
    selection.gaps = std::move(survey.gaps);
    selection.unchecked = std::move(survey.unchecked);
    selection.effects_read = survey.files_read;
    selection.filters = std::move(survey.filters);
    selection.elapsed_us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started).count());
    return selection;
}
ShaderActivationOwner::~ShaderActivationOwner() { cancel(); }
core::Result<void> ShaderActivationOwner::begin(const ShaderSelection& selection, const vfs::Vfs& mounted,
    std::string chain_identity, std::span<const shader_activation::LayerPolicy> layers,
    godot::Node3D& host, std::shared_ptr<GodotShaderCache> shaders) {
    cancel();
    work_ = {};
    started_us_ = godot::Time::get_singleton()->get_ticks_usec();
    // No inventory, package, user cache or renderer access with `off`, nor for `gaps` when no mounted effect asks for anything.
    if (!selection.any() && selection.filters.empty()) return core::Result<void>::success();
    const bool gaps_only = selection.policy == scene::TranslationPolicy::gaps;
    const auto files = translator_files();
    // SAC-26: this process only checks the package's files; the libraries are loaded by the helper program.
    shader_runtime::Runtime runtime;
    if (runtime.verify(files.package) != shader_runtime::Status::verified) {
        if (gaps_only) {
            // SAC-41: a damaged package or one of another version is like none, also for the texture filters; said once, not for each effect.
            say_off("the translator package cannot be used (" + runtime.diagnostic() + ")");
            return core::Result<void>::success();
        }
        static std::string said; // the same reason is not repeated at the next load
        if (said != runtime.diagnostic()) {
            said = runtime.diagnostic();
            log_shader_note("the translator package cannot be used, our own shaders draw everything they can: " + said);
        }
    }
    if (!selection.filters.empty()) {
        auto receipt = std::make_shared<ShaderActivationReceipt>();
        receipt->filters = selection.filters;
        receipt_ = std::move(receipt);
    }
    if (!selection.any()) {
        translator_state().worked();
        return core::Result<void>::success();
    }
    request_ = selection;
    std::vector<std::string> unchecked;
    if (gaps_only) for (const auto& item : selection.unchecked) unchecked.emplace_back(item.place());
    std::vector<std::string> only = selection.gaps;
    only.insert(only.end(), unchecked.begin(), unchecked.end());
    only = shader_material::routing::effect_identities(only);
    unchecked = shader_material::routing::effect_identities(unchecked);
    if (!shaders || !godot::RenderingServer::get_singleton())
        return core::Result<void>::failure({.code = "EAWR-SHADER-OWNER-0001",
            .message = "shader activation requires a shared renderer cache",
            .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
    const auto vendor = shader_material::routing::recognized_pci_vendor(
        utf8(godot::RenderingServer::get_singleton()->get_video_adapter_vendor()));
    if (!vendor) return core::Result<void>::failure({.code = "EAWR-SHADER-OWNER-0002",
        .message = "shader activation requires a recognized actual video adapter vendor",
        .logical_path = "apps/viewer/src/shader_activation_owner.cpp",
        .line = {}, .column = {}, .source_id = {}});
    selection_ = {desktop_detail_policy[0U], desktop_detail_policy[1U], *vendor, false};
    id_ = publisher_.begin();
    auto* os = godot::OS::get_singleton();
    helper_ = std::make_shared<shader_runtime::Helper>(shader_runtime::HelperSettings{
        .program = files.helper.wstring(), .package = files.package.wstring()});
    shader_runtime::CompilerSession session(std::move(runtime), helper_);
    const auto verified = shader_runtime::compiler_identity(session);
    shader_activation::Identity key;
    shader_activation::Guard guard;
    std::function<void(const shader_activation::Input&)> remember;
    const auto cache_folder = shader_store_root() / "shader-cache"; // shader-attempts lies beside it (SAC-23)
    if (verified) {
        const auto attempts = std::make_shared<const platform::EffectAttempts>(ViewerPath::utf8(cache_folder.parent_path() / "shader-attempts"));
        can_store_ = attempts->usable();
        if (!can_store_) log_shader_note("the folder shader-attempts cannot be written; an effect that stops the game would be tried again at the next start");
        // Work that did not finish may be our own fault: a change of our rules tries it again, like another package (SAC-24).
        const auto package = shader_material::stored_stage_identity(*verified, {}).package_sha256 + ":" + std::to_string(shader_material::policy_version);
        guard.failed_before = [attempts, package](const shader_activation::Input& input) {
            return attempts->failed(platform::EffectAttempts::key(input.sha256, package));
        };
        guard.running = [attempts, package](const shader_activation::Input& input) {
            return attempts->begin(platform::EffectAttempts::key(input.sha256, package));
        };
        remember = [attempts, package](const shader_activation::Input& input) {
            attempts->remember(platform::EffectAttempts::key(input.sha256, package));
        };
        const auto base = shader_material::stored_stage_identity(*verified, utf8(os->get_name()));
        key = [base](const shader_activation::Input&) { return std::optional(base); };
    }
    shader_activation::Cancellation cancellation;
    auto snapshot = shader_activation::capture(mounted, std::move(chain_identity), layers, {},
        [](std::string_view effect) {
            effect = assets::effect_file_name(effect); // our own shaders go by the name a material says
            if (effect.empty()) return std::string{};
            for (const auto extension : {".fx", ".fxo"}) {
                const auto candidate = std::string(effect) + extension;
                if (const auto* adapter = scene::find_legacy_selector(candidate)) return std::string(adapter->program);
                if (space::has_environment_adapter(candidate)) return candidate;
            }
            return std::string{};
        }, shader_activation::FreezeSource{}, cancellation, // SAC-22: an effect that exists only as source is refused unread
        {}, key, gaps_only ? &only : nullptr, guard);
    if (!snapshot) { publisher_.cancel(id_); return core::Result<void>::failure(snapshot.error()); }
    for (const auto& note : shader_activation::capture_notes(snapshot.value())) log_shader_note(note);
    snapshot_bytes_ = snapshot.value().input_bytes;
    effects_ = snapshot.value().inputs.size();
    auto renderer = std::make_shared<GodotRenderer>(host, std::move(shaders), false);
    auto cache = std::make_shared<shader_cache::Cache>(cache_folder,
        shader_cache::Limits{256U * 1024U * 1024U, 32U * 1024U * 1024U, 4096U, 8192U});
    compiler_ = std::make_unique<shader_material::Compiler>(std::move(session), std::move(cache),
        [this, renderer](const shader_material::Program& program) -> std::shared_ptr<const shader_activation::Artifact> {
            if (trace_) godot::UtilityFunctions::printerr(godot::String::utf8(("EAWR-PREWARM " + std::to_string(++prewarm_count_) + " pass="
                + std::to_string(static_cast<int>(program.material.pass)) + "\n" + program.material.program_text()).c_str()));
            auto warmed = renderer->prewarm_shader_material(program.material);
            if (!warmed) {
                append_prewarm_refusal(prewarm_refusals_, warmed.error());
                return nullptr;
            }
            return std::move(warmed).value();
        }, selection_);
    compiler_->set_capture_glsl(trace_);
    auto operations = shader_activation::guarded_operations(compiler_->operations(), guard);
    helper_problem_ = std::make_shared<std::string>();
    if (helper_) operations.prepare = [helper = helper_, gaps_only, problem = helper_problem_, remember = std::move(remember), inner = std::move(operations.prepare)](
        const shader_activation::Input& input, const shader_activation::Cancellation& cancellation) {
        helper->next_effect(input.layer);
        auto result = inner(input, cancellation);
        if (helper->take_failure() && remember) remember(input);
        if (auto note = helper->take_note(); gaps_only && helper->cannot_run()) { if (!note.empty()) *problem = std::move(note); } // step() says it
        else if (!note.empty()) log_shader_note(note + " (effect " + shader_report::escaped(input.effect) + ")");
        return result;
    };
    if (trace_) {
        // Evidence only (the #3824 probe): stderr lines around each prepare and admission, so a crash names its effect.
        const auto say = [](const std::string& text) { godot::UtilityFunctions::printerr(godot::String::utf8(text.c_str())); };
        operations.prepare = [say, inner = std::move(operations.prepare)](const shader_activation::Input& input,
                                 const shader_activation::Cancellation& cancellation) {
            say("EAWR-OP prepare " + shader_report::escaped(input.effect));
            auto result = inner(input, cancellation);
            say("EAWR-OP prepared " + shader_report::escaped(input.effect) + " variants=" + std::to_string(result.variants.size()));
            return result;
        };
        operations.admit = [say, inner = std::move(operations.admit)](const shader_activation::Input& input,
                               const shader_activation::Prepared& prepared, shader_activation::Variant variant,
                               const shader_activation::Cancellation& cancellation) {
            say("EAWR-OP admit " + shader_report::escaped(input.effect) + " technique=" + std::to_string(variant.technique));
            auto result = inner(input, prepared, variant, cancellation);
            say("EAWR-OP admitted " + shader_report::escaped(input.effect) + " diagnostics=" + std::to_string(result.diagnostics.size()));
            return result;
        };
    }
    // The libraries stay on the thread that loaded them when they are in this process.
    if (helper_) operations = shader_activation::background_prepare(std::move(operations), prepare_wait);
    job_ = std::make_unique<shader_activation::Job>(id_, std::move(snapshot.value().chain_identity),
        std::move(snapshot.value().inputs), std::move(operations), shader_activation::Limits{}, gaps_only, std::move(unchecked));
    return core::Result<void>::success();
}
bool ShaderActivationOwner::step(std::size_t budget) {
    if (!job_) return true;
    job_->step(budget);
    if (job_->waiting()) return false; // the compiler is at work on another thread
    // SAC-41: something is not stored and no helper gets ready. What was stored is not used either: everything is as with `off`.
    if (request_.policy == scene::TranslationPolicy::gaps && helper_ && helper_->cannot_run()) {
        say_off(*helper_problem_);
        cancel();
        work_ = {};
        return true;
    }
    work_ = compiler_->work();
    if (job_->progress().state == shader_activation::State::running) return false;
    if (job_->progress().state == shader_activation::State::complete) {
        if (request_.policy == scene::TranslationPolicy::gaps) translator_state().worked();
        const auto policy = "selection_policy=desktop (ST-O1; player and evidence runs) shader_detail="
            + std::to_string(selection_.shader_detail) + " water_detail=" + std::to_string(selection_.water_detail)
            + " vendor_pci=" + std::to_string(selection_.vendor) + "\n";
        auto completion = shader_activation::complete(publisher_, *job_,
            {65536U, 262144U, 4096U, 16U, 4096U, 256U * 1024U - policy.size() - prewarm_refusals_.size()});
        if (completion) {
            for (const auto& note : shader_activation::technique_notes(*completion->generation)) log_shader_note(note);
            if (completion->generation->gaps_only) {
                drawable_ = shader_material::admits_any(*completion->generation);
                log_unchecked_effects(*completion->generation, request_, compiler_->refusal_log());
            }
            log_refused(*completion->generation, request_, compiler_->refusal_log());
            report_ = std::move(completion->report);
            report_->details.insert(0U, policy);
            report_->details += prewarm_refusals_;
            receipt_ = std::make_shared<const ShaderActivationReceipt>(ShaderActivationReceipt{
                work_, snapshot_bytes_, compiler_->resident_bytes(), effects_,
                godot::Time::get_singleton()->get_ticks_usec() - started_us_, report_->details, request_.filters});
        }
    }
    if (compiler_) refusal_log_ = compiler_->refusal_log();
    // Drop callback borrows before the compiler, its DLLs and prewarm renderer.
    job_.reset(); compiler_.reset(); helper_.reset(); return true;
}
void ShaderActivationOwner::cancel() {
    if (job_) job_->cancel();
    if (id_) publisher_.cancel(id_);
    job_.reset(); compiler_.reset(); helper_.reset(); report_.reset(); receipt_.reset(); prewarm_refusals_.clear(); id_ = 0U;
    request_ = {}; drawable_ = true;
}
std::shared_ptr<const shader_activation::Generation> ShaderActivationOwner::generation() const {
    if (!drawable_) return nullptr; // every surface keeps the route and the frame it has without translation
    auto active = publisher_.active();
    return active && active->id == id_ ? active : nullptr;
}
core::Result<void> begin_mod_shaders(ShaderActivationOwner& owner, const vfs::Vfs& mounted,
    std::span<const vfs::LayerRoot> roots, std::string_view profile, godot::Node3D& host,
    std::shared_ptr<GodotShaderCache> shaders, const ShaderSelection& selection) {
    if (!selection.any()) return owner.begin(selection, mounted, {}, {}, host, std::move(shaders));
    std::vector<shader_activation::LayerPolicy> policies;
    mods::Catalog contributors;
    std::string chain(profile);
    for (const auto& [id, root] : roots) {
        chain += ":" + std::to_string(id.size()) + ":" + id;
        if (id == "base" || id == "expansion") { policies.push_back({id, false}); continue; }
        mods::ModRecord record; record.key = id;
        record.root = ViewerPath::utf8(core::iequals(ViewerPath::utf8(root.filename()), "Data") ? root.parent_path() : root);
        contributors.records.push_back(std::move(record));
    }
    mods::read_mod_metadata(contributors);
    for (const auto& record : contributors.records) policies.push_back(shader_activation::contributor_policy(record.key, record));
    return owner.begin(selection, mounted, std::move(chain), policies, host, std::move(shaders));
}
namespace {
// SAC-14: in `gaps` the renderer asks the one route rule before it tries a translated material, then whether the effect's file is
// one our own shader was not checked against (CEV-07). The generation holds only effects some model names, so a file that is
// absent is never among them. Both answers come from memory.
GodotRenderer::ShaderAdmission admission_of(const std::shared_ptr<const shader_activation::Generation>& generation) {
    if (!generation->gaps_only) return {};
    return [generation](const std::string_view shader) {
        if (scene::translation_tries(scene::TranslationPolicy::gaps, shader, false)) return true;
        if (generation->unchecked.empty()) return false;
        const auto identity = shader_material::routing::mounted_identity(*generation, shader);
        return identity && std::binary_search(generation->unchecked.begin(), generation->unchecked.end(), identity.value());
    };
}
} // namespace
void install_mod_shaders(GodotRenderer& renderer, std::shared_ptr<const shader_activation::Generation> generation,
    std::shared_ptr<const vfs::Vfs> mounted, const bool environment_textures) {
    if (!generation || !mounted) return;
    auto admission = admission_of(generation);
    renderer.set_shader_generation(std::move(generation),
        [mounted = std::move(mounted), environment_textures](std::string_view declared, ComposeTextureCache* compose) {
            return resolve_shader_texture(*mounted, declared, environment_textures, compose);
        }, std::move(admission));
}
void install_mod_shaders(GodotRenderer& renderer, std::shared_ptr<const shader_activation::Generation> generation,
    const vfs::Vfs& mounted, const bool environment_textures) {
    if (!generation) return;
    auto admission = admission_of(generation);
    renderer.set_shader_generation(std::move(generation),
        [&mounted, environment_textures](std::string_view declared, ComposeTextureCache* compose) {
            return resolve_shader_texture(mounted, declared, environment_textures, compose);
        },
        std::move(admission));
}
void install_fog_curves(GodotRenderer& renderer, const vfs::Vfs& mounted, const std::span<const std::string_view> ground) {
    const auto curves = lighting::EffectFogCurves::read(mounted, ground);
    std::string own, unrecognised, missing;
    for (const auto& [program, curve] : curves.own())
        own += (own.empty() ? "" : ", ") + shader_report::escaped(program) + " " + std::to_string(curve.decay) + "/" + std::to_string(curve.range_offset);
    for (const auto& file : curves.unrecognised()) unrecognised += (unrecognised.empty() ? "" : ", ") + shader_report::escaped(file);
    for (const auto& file : curves.missing()) missing += (missing.empty() ? "" : ", ") + shader_report::escaped(file);
    if (!own.empty()) godot::UtilityFunctions::print(godot::String::utf8(("EAWR load note: distance fog decay/range offset from the effect files: " + own).c_str()));
    if (!unrecognised.empty()) godot::UtilityFunctions::print(godot::String::utf8(("EAWR load note: distance fog not recognised, drawn as the "
        "original's straight line: " + unrecognised).c_str()));
    if (!missing.empty()) godot::UtilityFunctions::print(godot::String::utf8(("EAWR load note: distance fog, no effect file mounted, "
        "the original's straight line is used: " + missing).c_str()));
    renderer.set_fog_curves(curves);
}
void write_distance_fog_report(std::ostream& output) {
    const auto fog = GodotRenderer::drawn_distance_fog();
    output << "  \"distance_fog\": {\"enabled\": " << (fog.enabled > 0.0F ? "true" : "false") << ", \"slope\": " << fog.vals.x
        << ", \"offset\": " << fog.vals.y << ", \"color\": [" << fog.color[0] << ", " << fog.color[1] << ", " << fog.color[2] << "]},\n";
}
void admit_scene_shaders(scene::VfsAssetCache& cache, GodotRenderer& renderer) {
    if (renderer.shader_translation_enabled()) cache.set_admitted_shaders(
        [&renderer](const assets::Submesh& surface) { return renderer.usable_shader(surface); });
}
void write_shader_activation_report(std::ostream& output, const ShaderActivationReceipt* receipt) {
    if (!receipt || receipt->details.empty()) return; // a filter-only selection did no translation work
    const auto& work = receipt->work;
    output << "  \"shader_activation\":{\"elapsed_us\":" << receipt->elapsed_us
        << ",\"effects\":" << receipt->effects << ",\"snapshot_bytes\":" << receipt->snapshot_bytes
        << ",\"resident_cpu_bytes\":" << receipt->resident_bytes
        << ",\"source_compilations\":" << work.source_compilations << ",\"translations\":" << work.translations
        << ",\"cache_hits\":" << work.cache_hits << ",\"admissions\":" << work.admissions
        << ",\"prewarms\":" << work.prewarms << ",\"details\":" << core::json_quote(receipt->details) << "},\n";
}
void write_shader_route_report(std::ostream& output, const GodotRenderer* renderer) {
    if (!renderer || !renderer->shader_translation_enabled()) return;
    const auto work = renderer->translation_work();
    shader_material::routing::write_route_report(output, true, work.uploaded, work.approximated, work.refused, work.missing_green, work.late_compiles,
        work.late_refusals, work.second_materials, work.second_meshes);
    renderer->write_translation_memory(output);
}
} // namespace eawr::presentation::godot_backend
