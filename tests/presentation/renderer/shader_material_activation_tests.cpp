#include "eawr/presentation/shader_material_activation.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/sha256.hpp"
#include "../../../apps/viewer/src/shader_prewarm_diagnostics.hpp"
#include "../../../src/presentation/shader_stage/internal.hpp"
#include "../../support/check.hpp"
#include "../../support/temp_dir.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <chrono>
#include <iterator>
#include <map>
#include <tuple>
#include <algorithm>
#include <utility>

namespace {
using namespace eawr;
namespace material = presentation::shader_material;
namespace activation = presentation::shader_activation;
namespace runtime = presentation::shader_runtime;
testing::Checker checks;
void check(bool condition, std::string_view message) { checks.check(condition, message, std::cerr); }
struct Device final : activation::Artifact {};
// Synthetic recognized PCI vendor; this is not the build host's adapter.
constexpr presentation::shader_techniques::Settings desktop_settings{3U, 2U, 0x10deU, false};
std::vector<std::byte> refusal_effect(const bool translatable = false) {
    // EFX-02/08: authored object slots and shader words, independent of game data.
    using Bytes = std::vector<std::byte>;
    const auto append = [](Bytes& bytes, const std::initializer_list<std::uint32_t> words) {
        for (const auto word : words) for (unsigned shift = 0U; shift < 32U; shift += 8U)
            bytes.push_back(static_cast<std::byte>((word >> shift) & 255U));
    };
    Bytes pool;
    append(pool, {0U});
    const auto add = [&](const std::initializer_list<std::uint32_t> words) {
        const auto offset = static_cast<std::uint32_t>(pool.size());
        append(pool, words); return offset;
    };
    const auto vertex = add({16U, 4U, 0U, 0U, 0U});
    const auto pixel = add({15U, 4U, 0U, 0U, 0U});
    const auto one = add({1U}), two = add({2U});
    Bytes bytes;
    append(bytes, {0xfeff0901U, static_cast<std::uint32_t>(pool.size())});
    bytes.insert(bytes.end(), pool.begin(), pool.end());
    append(bytes, {0U, 1U, 0U, 3U, 0U, 0U, 1U, 0U, 0U, 2U,
        146U, 0U, vertex, one, 147U, 0U, pixel, two, 2U, 0U});
    // Same late refusal used by the public stage-wrapper contracts: our own check and the library's scan accept it, the
    // library's translation does not know its instruction (expp).
    Bytes late;
    if (translatable) append(late, {0xfffe0101U, 0x1fU, 0x80000000U, 0x900f0000U, 0x01U, 0xc00f0000U, 0x90e40000U, 0xffffU}); // hands its position on
    else append(late, {0xfffe0101U, 0x1fU, 0x80000000U, 0x900f0000U,
        0x4eU, 0x800f0000U, 0x90000000U, 0xffffU});
    append(bytes, {1U, static_cast<std::uint32_t>(late.size())});
    bytes.insert(bytes.end(), late.begin(), late.end());
    Bytes color;
    append(color, {0xffff0200U, 0x05000051U, 0xa00f0000U,
        0x3f800000U, 0x3f800000U, 0x3f800000U, 0x3f800000U,
        0x02000001U, 0x800f0800U, 0xa0e40000U, 0xffffU});
    append(bytes, {2U, static_cast<std::uint32_t>(color.size())});
    bytes.insert(bytes.end(), color.begin(), color.end());
    return bytes;
}
int forced_compile_status{};
int fail_compile(const runtime::abi::Compile*, runtime::abi::Code*, char**) { return forced_compile_status; }
int fail_scan(const runtime::abi::Compile*, char**) { return forced_compile_status; }
// Every library call of a stage begins with one of these three; the other functions are taken away, so that a call of one
// that slipped through ends the test.
unsigned library_calls{};
void count_library_calls(runtime::abi::Api& api) {
    api = {};
    library_calls = 0U;
    api.vkd3d_shader_scan = [](const runtime::abi::Compile*, char**) { ++library_calls; return -1; };
    api.vkd3d_shader_compile = [](const runtime::abi::Compile*, runtime::abi::Code*, char**) { ++library_calls; return -1; };
    api.spvc_context_create = [](runtime::abi::H*) { ++library_calls; return -1; };
    api.vkd3d_shader_free_messages = [](char*) {};
}
void refusal_reuse(const std::filesystem::path& directory, const std::filesystem::path& root) {
    activation::Input input;
    input.effect = "invented-refusal"; input.logical = "data/art/shaders/invented-refusal.fxo";
    input.form = presentation::shader_report::SelectedForm::compiled;
    input.bytes = refusal_effect();
    input.sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(input.bytes.data()), input.bytes.size()});
    input.cache_key = presentation::shader_cache::Key{input.sha256};
    const auto parsed = assets::read_compiled_effect(input.bytes);
    check(parsed && parsed.value().programs.size() == 2U, "refusal effect has two authored stage descriptors");
    if (!parsed) return;
    enum class Library { real, counted, scan_fails };
    const auto run = [&](const char* label, std::optional<int> status = {}, unsigned identity_field = 5U,
                         Library functions = Library::real, std::uint32_t checks_version = runtime::stage_check_version) {
        runtime::Runtime library;
        check(library.open(directory) == runtime::Status::ready, "refusal regression opens the verified package");
        // Each launch uses a fresh session and cache object; only disk survives.
        auto cache = std::make_shared<presentation::shader_cache::Cache>(root / "refusal-cache",
            presentation::shader_cache::Limits{16U * 1024U * 1024U, 4U * 1024U * 1024U, 64U, 128U});
        runtime::CompilerSession session(std::move(library));
        // Deliberately perturb only this test session's private identity/status.
        // Production still verifies the complete package before every lookup.
        auto& internal = runtime::StageSessionAccess::get(session);
        if (status) {
            forced_compile_status = *status;
            if (functions == Library::scan_fails) internal.api.vkd3d_shader_scan = fail_scan;
            else internal.api.vkd3d_shader_compile = fail_compile;
        }
        if (functions == Library::counted) count_library_calls(internal.api);
        internal.check_version = checks_version;
        if (identity_field == 0U) internal.identity.package_lock_sha256[0U] ^= std::byte{1U};
        if (identity_field == 1U) internal.identity.capability_manifest_sha256[0U] ^= std::byte{1U};
        if (identity_field == 2U) internal.identity.public_c_abi.manifest_sha256[0U] ^= std::byte{1U};
        if (identity_field == 3U) ++internal.identity.result_schema_version;
        if (identity_field == 4U) ++internal.identity.options_manifest_version;
        material::Compiler compiler(std::move(session), cache, {}, desktop_settings);
        activation::Job job(1U, label, {input}, compiler.operations());
        job.step(16U);
        const auto result = job.result();
        check(result && result->effects.size() == 1U && job.progress().admitted == 0U,
            "refusal never publishes a resident material");
        std::vector<activation::Diagnostic> diagnostics;
        if (result && result->effects.size() == 1U) {
            check(result->effects.front().fallback == presentation::shader_report::Route::surface_omitted,
                "cached refusal retains the established omission");
            diagnostics = result->effects.front().diagnostics;
        }
        const auto stage = functions == Library::scan_fails ? presentation::shader_report::FailureStage::descriptor_scan
            : presentation::shader_report::FailureStage::stage_compile;
        check(functions == Library::counted || std::any_of(diagnostics.begin(), diagnostics.end(), [&](const auto& diagnostic) {
            return diagnostic.stage == stage
                && diagnostic.reason == presentation::shader_report::Reason::compile_failure;
        }), "late failure retains its typed compile refusal");
        return std::pair{compiler.work(), diagnostics};
    };
    const auto cold = run("refusal-cold"), warm = run("refusal-warm");
    check(cold.first.translations > 0U, "cold refusal reaches the actual stage compiler");
    check(warm.first.translations == 0U && warm.first.source_compilations == 0U && warm.first.cache_hits > 0U,
        "fresh-session warm refusal performs zero translation or source compilation");
    const auto same = [](const activation::Diagnostic& a, const activation::Diagnostic& b) {
        return a.stage == b.stage && a.reason == b.reason && a.severity == b.severity;
    };
    check(cold.second.size() == warm.second.size()
        && std::equal(cold.second.begin(), cold.second.end(), warm.second.begin(), same),
        "warm refusal preserves every typed diagnostic in order");
    // The effect holds a stage with a stored result and one with a stored refusal.
    const auto silent = run("full-cache", {}, 5U, Library::counted);
    check(library_calls == 0U && silent.first.translations == 0U && silent.first.cache_hits == 2U,
        "a start with everything stored calls no library function, neither for the result nor for the refusal");
    check(cold.second.size() == silent.second.size()
        && std::equal(cold.second.begin(), cold.second.end(), silent.second.begin(), same),
        "without the library the stored refusal gives the same typed diagnostics");
    // The same with the libraries in another process: this one only verified the package, and `elsewhere` is never asked.
    struct Elsewhere final : runtime::RemoteTranslator {
        std::size_t calls{};
        runtime::StageResult translate(const assets::EffectProgram&, const runtime::PreparedStageRequest&, const std::atomic<bool>* flag) override {
            ++calls;
            check(flag != nullptr, "a skip reaches the other process");
            return {{}, {{runtime::DiagnosticPhase::stage_compile, runtime::DiagnosticReason::translator_stopped, runtime::Severity::error, {}, {}}}};
        }
    };
    std::size_t elsewhere_calls{};
    const auto elsewhere = [&](const activation::Input& effect) {
        runtime::Runtime checked;
        check(checked.verify(directory) == runtime::Status::verified, "the package is verified without loading it");
        auto cache = std::make_shared<presentation::shader_cache::Cache>(root / "refusal-cache",
            presentation::shader_cache::Limits{16U * 1024U * 1024U, 4U * 1024U * 1024U, 64U, 128U});
        const auto remote = std::make_shared<Elsewhere>();
        material::Compiler compiler(runtime::CompilerSession(std::move(checked), remote), cache, {}, desktop_settings);
        activation::Cancellation token;
        auto prepared = compiler.prepare(effect, token);
        elsewhere_calls = remote->calls;
        return std::pair{std::move(prepared), compiler.work()};
    };
    const auto stored = elsewhere(input);
    check(elsewhere_calls == 0U && stored.second.cache_hits == 2U && stored.second.translations == 0U && !stored.first.artifact,
        "a start with everything stored asks no other process");
    auto unknown = input;
    unknown.cache_key = presentation::shader_cache::Key{std::string(64U, 'e')};
    for (int start = 0; start < 2; ++start) {
        const auto left = elsewhere(unknown);
        check(elsewhere_calls == 1U && left.first.diagnostics.size() == 1U
            && left.first.diagnostics.front().reason == presentation::shader_report::Reason::translator_stopped,
            "an effect that stops the other process is left after that stage, and the failure is not stored as a refusal");
    }
    // STC-11: a store that takes nothing (a file stands where its folder should be) changes no result, and each lost one counts.
    check(cold.first.unsaved == 0U && stored.second.unsaved == 0U, "a store that takes everything loses nothing");
    {
        std::ofstream(root / "no-folder") << "invented";
        runtime::Runtime library;
        check(library.open(directory) == runtime::Status::ready, "the blocked store opens the verified package");
        material::Compiler compiler(runtime::CompilerSession(std::move(library)),
            std::make_shared<presentation::shader_cache::Cache>(root / "no-folder",
                presentation::shader_cache::Limits{16U * 1024U * 1024U, 4U * 1024U * 1024U, 64U, 128U}), {}, desktop_settings);
        activation::Cancellation token;
        static_cast<void>(compiler.prepare(input, token));
        check(compiler.work().translations > 0U && compiler.work().unsaved == compiler.work().translations,
            "every translation that could not be stored is counted");
    }
    const auto newer = run("other-checks", {}, 5U, Library::real, runtime::stage_check_version + 1U);
    check(newer.first.translations == 1U && newer.first.cache_hits == 1U,
        "another version of our checks asks the library again for the refused stage and keeps the stored result");
    std::cout << "refusal work cold_translate=" << cold.first.translations
        << " warm_translate=" << warm.first.translations << " warm_cache_hits=" << warm.first.cache_hits << '\n';
    auto warm_disk = std::make_shared<presentation::shader_cache::Cache>(root / "refusal-cache",
        presentation::shader_cache::Limits{16U * 1024U * 1024U, 4U * 1024U * 1024U, 64U, 128U});
    material::Compiler unavailable(runtime::CompilerSession(runtime::Runtime{}), warm_disk, {}, desktop_settings);
    activation::Cancellation cancellation;
    const auto missing = unavailable.prepare(input, cancellation);
    check(!missing.artifact && missing.diagnostics.size() == 1U
        && missing.diagnostics.front().reason == presentation::shader_report::Reason::dependency_unavailable
        && unavailable.work().cache_hits == 0U && unavailable.work().translations == 0U,
        "a negative entry never substitutes for the current verified compiler dependency");
    runtime::Runtime library;
    check(library.open(directory) == runtime::Status::ready, "cancellation control opens the verified package");
    material::Compiler cancelled(runtime::CompilerSession(std::move(library)), warm_disk, {}, desktop_settings);
    cancellation.requested.store(true);
    const auto stopped = cancelled.prepare(input, cancellation);
    check(!stopped.artifact && stopped.diagnostics.size() == 1U
        && stopped.diagnostics.front().reason == presentation::shader_report::Reason::cancelled
        && cancelled.work().cache_hits == 0U && cancelled.work().translations == 0U,
        "cancellation takes priority over a persisted refusal");
    const auto outer = input.cache_key;
    for (unsigned field = 0U; field < 5U; ++field) {
        const auto changed = run("changed-compiler", {}, field);
        check(changed.first.translations == cold.first.translations,
            "every current compiler identity component partitions negative reuse");
    }
    input.cache_key = presentation::shader_cache::Key{std::string(64U, '9')};
    check(run("changed-outer").first.translations == cold.first.translations,
        "the current outer input identity partitions negative reuse");
    input.cache_key = outer;
    const auto program_offset = static_cast<std::size_t>(parsed.value().programs.front().bytes.data() - input.bytes.data());
    input.bytes[program_offset + 26U] = std::byte{0x55U}; // different source swizzle, still an unknown instruction
    input.sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(input.bytes.data()), input.bytes.size()});
    check(run("changed-stage").first.translations == 1U,
        "fresh stage bytes partition refusals even with the same outer cache key");
    input.bytes = refusal_effect();
    input.sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(input.bytes.data()), input.bytes.size()});
    presentation::shader_cache::Cache disk(root / "refusal-cache",
        {16U * 1024U * 1024U, 4U * 1024U * 1024U, 64U, 128U});
    std::optional<presentation::shader_cache::Key> negative;
    const auto any = [](auto) { return true; };
    for (const auto& entry : std::filesystem::directory_iterator(root / "refusal-cache")) {
        if (entry.path().extension() != ".eawrshader") continue;
        presentation::shader_cache::Key candidate{entry.path().stem().string()};
        const auto cached = disk.lookup(candidate, true, any);
        constexpr std::string_view marker = "eawr-stage-refusal/2:stage_compile:invalid_shader:error";
        if (cached.payload.size() == marker.size()
            && std::equal(cached.payload.begin(), cached.payload.end(), marker.begin())) {
            // Invalidate every negative record; rebuilding the current one
            // below identifies its key without duplicating key derivation.
            check(disk.invalidate(candidate, true) == presentation::shader_cache::Status::invalidated,
                "test owns and invalidates a negative entry");
        }
    }
    check(run("identify-current-negative").first.translations == 1U, "only the invalid stage recompiles after invalidation");
    for (const auto& entry : std::filesystem::directory_iterator(root / "refusal-cache")) {
        if (entry.path().extension() != ".eawrshader") continue;
        presentation::shader_cache::Key candidate{entry.path().stem().string()};
        const auto cached = disk.lookup(candidate, true, any);
        if (cached.payload.size() < 100U) negative = candidate;
    }
    check(negative.has_value(), "canonical refusal has a bounded independent disk record");
    if (negative) {
        const auto original = disk.lookup(*negative, true, any).payload;
        for (unsigned mutation = 0U; mutation < 3U; ++mutation) {
            auto damaged = original;
            if (mutation == 0U) damaged.push_back(0U);
            else if (mutation == 1U) damaged.pop_back();
            else damaged.front() ^= 1U;
            check(disk.store(*negative, true, damaged, any) == presentation::shader_cache::Status::stored,
                "semantic corruption control has a valid outer checksum");
            check(run("corrupt-negative").first.translations == 1U,
                "malformed negative payload is a recoverable miss");
        }
    }
    for (const auto status : {-2, -1, -3, -5, -999, 1}) {
        input.cache_key = presentation::shader_cache::Key{core::sha256_hex(
            {reinterpret_cast<const std::uint8_t*>(&status), sizeof(status)})};
        const auto failed = run("retryable-cold", status);
        const auto retried = run("retryable-warm", status);
        check(failed.first.translations == 2U && retried.first.translations == 2U && retried.first.cache_hits == 0U,
            "resource, unknown and other non-qualified compiler failures retry in a fresh session");
    }
    for (const auto status : {-4, -2, -1, -3, -5, -999, 1}) {
        const auto name = "scan" + std::to_string(status);
        input.cache_key = presentation::shader_cache::Key{core::sha256_hex(
            {reinterpret_cast<const std::uint8_t*>(name.data()), name.size()})};
        const auto failed = run("scan-cold", status, 5U, Library::scan_fails);
        const auto again = run("scan-warm", {}, 5U, Library::counted);
        check(failed.first.translations == 2U && again.first.cache_hits == (status == -4 ? 2U : 0U)
            && library_calls == (status == -4 ? 0U : 2U),
            "a program the scan calls invalid is not scanned again; every other status of the scan is tried again");
    }
}
// SAC-41: three helpers are lost in a row. Nothing new is translated after that, but an effect with everything stored is drawn.
void stored_after_failures(const std::filesystem::path& directory, const std::filesystem::path& root) {
    struct Remote final : runtime::RemoteTranslator {
        runtime::CompilerSession inside;
        std::size_t good, calls{};
        Remote(runtime::Runtime library, const std::size_t count) : inside(std::move(library)), good(count) {}
        runtime::StageResult translate(const assets::EffectProgram& program, const runtime::PreparedStageRequest& asked, const std::atomic<bool>*) override {
            if (++calls <= good) return runtime::translate_stage(inside, program, asked.resolved_options);
            if (calls <= good + 3U) return {{}, {{runtime::DiagnosticPhase::stage_compile, runtime::DiagnosticReason::translator_stopped, runtime::Severity::error, {}, {}}}};
            return {{}, {{runtime::DiagnosticPhase::package_load, runtime::DiagnosticReason::dependency_unavailable, runtime::Severity::error, {}, {}}}};
        }
    };
    const auto load = [&](const std::string_view names, const std::size_t good) {
        std::vector<activation::Input> inputs;
        for (const char name : names) {
            activation::Input input;
            input.effect = std::string("invented-") + name; input.adapter = input.effect;
            input.logical = "data/art/shaders/" + input.effect + ".fxo";
            input.form = presentation::shader_report::SelectedForm::compiled;
            input.bytes = refusal_effect(true);
            input.sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(input.bytes.data()), input.bytes.size()});
            input.cache_key = presentation::shader_cache::Key{std::string(64U, name)};
            inputs.push_back(std::move(input));
        }
        runtime::Runtime checked, library;
        check(checked.verify(directory) == runtime::Status::verified && library.open(directory) == runtime::Status::ready, "the package opens on both sides");
        const auto remote = std::make_shared<Remote>(std::move(library), good);
        auto cache = std::make_shared<presentation::shader_cache::Cache>(root / "lost-cache",
            presentation::shader_cache::Limits{16U * 1024U * 1024U, 4U * 1024U * 1024U, 64U, 128U});
        material::Compiler compiler(runtime::CompilerSession(std::move(checked), remote), cache,
            [](const material::Program&) -> std::shared_ptr<const activation::Artifact> { return std::make_shared<Device>(); }, desktop_settings);
        activation::Job job(1U, "lost", std::move(inputs), compiler.operations());
        job.step(64U);
        std::string drawn;
        if (const auto result = job.result()) for (const char name : names)
            if (material::find(*result, std::string("invented-") + name)) drawn += name;
        return std::pair{std::move(drawn), remote->calls};
    };
    check(load("e", 2U) == std::pair{std::string("e"), std::size_t{2U}}, "an earlier start stored both programs of the last effect");
    check(load("abcde", 2U) == std::pair{std::string("ae"), std::size_t{5U}},
        "the first effect stays, three lose the translator, and the stored one is drawn without asking it");
    // One call for each of the three that lose it, then both programs of the last one: only a lost helper ends an effect early.
    check(load("abcdef", 0U) == std::pair{std::string("ae"), std::size_t{3U + 2U}}, "an effect that is not stored is not translated after that");
}
void offline() {
    std::string refusal_details;
    core::Diagnostic prewarm_error{.code = "EAWR-RENDER-0007", .severity = core::Severity::error,
        .message = "offscreen coverage incomplete; draw_calls=0\n\"bounded\"", .logical_path = {},
        .line = {}, .column = {}, .source_id = {}};
    presentation::godot_backend::append_prewarm_refusal(refusal_details, prewarm_error);
    check(refusal_details.find("EAWR-RENDER-0007") != std::string::npos
        && refusal_details.find("draw_calls=0\\n\\\"bounded\\\"") != std::string::npos,
        "the report retains the exact prewarm reason and quotes controls");
    prewarm_error.message.assign(65536U, 'x');
    for (unsigned i = 0U; i < 128U; ++i)
        presentation::godot_backend::append_prewarm_refusal(refusal_details, prewarm_error);
    check(refusal_details.size() <= presentation::godot_backend::prewarm_diagnostic_bytes,
        "prewarm refusals cannot exhaust the activation report budget");
    runtime::CompilerIdentity identity;
    const presentation::shader_cache::Key outer{std::string(64U, '7')};
    const auto original = material::source_stage_cache_key(outer, "VertexEntry", "vs_3_0", identity);
    for (unsigned field = 0U; field < 5U; ++field) {
        auto changed = identity;
        if (field == 0U) changed.package_lock_sha256[0U] = std::byte{1U};
        else if (field == 1U) changed.capability_manifest_sha256[0U] = std::byte{1U};
        else if (field == 2U) changed.public_c_abi.manifest_sha256[0U] = std::byte{1U};
        else if (field == 3U) ++changed.result_schema_version;
        else ++changed.options_manifest_version;
        check(material::source_stage_cache_key(outer, "VertexEntry", "vs_3_0", changed).sha256 != original.sha256,
            "every compiler identity component partitions source-stage reuse");
    }
    runtime::CompilerSession closed(runtime::Runtime{});
    check(!runtime::compiler_identity(closed), "closed session exposes no activation cache identity");
    material::Compiler compiler(std::move(closed), {}, {}, desktop_settings);
    activation::Input input; input.form = presentation::shader_report::SelectedForm::compiled;
    input.policy = activation::Policy::opted_out;
    activation::Cancellation cancellation;
    const auto result = compiler.prepare(input, cancellation);
    check(!result.artifact && compiler.work().translations == 0U, "opt-out never enters translation");
    input.policy = activation::Policy::allowed;
    cancellation.requested.store(true);
    check(!compiler.prepare(input, cancellation).artifact && compiler.work().translations == 0U,
        "cancelled mod activation never enters translation");
    activation::Generation generation;
    check(material::find(generation, "late") == nullptr && compiler.work().translations == 0U,
        "unknown battle-time effect is a pure failed lookup");
    input.form = presentation::shader_report::SelectedForm::absent;
    input.effect = "absent"; input.adapter = "qualified-same-name";
    activation::Publisher publisher;
    activation::Job missing(publisher.begin(), "missing", {input}, compiler.operations()); missing.step(8U);
    check(missing.result() && missing.result()->effects[0U].fallback == presentation::shader_report::Route::missing_effect_green,
        "absent effects retain the explicit missing-effect policy");
    input.form = presentation::shader_report::SelectedForm::compiled;
    input.sha256 = core::sha256_hex({});
    input.effect = "present";
    activation::Job adapter(publisher.begin(), "adapter", {input}, compiler.operations()); adapter.step(8U);
    check(adapter.result() && adapter.result()->effects[0U].fallback == presentation::shader_report::Route::hand_adapter_approximation,
        "present refused effects keep their qualified same-name approximation");
    input.adapter.clear();
    activation::Job omitted(publisher.begin(), "omitted", {input}, compiler.operations()); omitted.step(8U);
    check(omitted.result() && omitted.result()->effects[0U].fallback == presentation::shader_report::Route::surface_omitted,
        "present refused effects without an adapter remain explicit omissions");
}
void package(const std::filesystem::path& directory) {
    const auto root = std::filesystem::temp_directory_path() / ("eawr-material-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { testing::remove_temp_directory(path); } } cleanup{root};
    std::filesystem::create_directories(root / "mod/art/shaders");
    refusal_reuse(directory, root);
    stored_after_failures(directory, root);
    constexpr std::string_view text =
        "float4 Tint=float4(1.0,1.0,1.0,1.0);\n"
        "float4 VertexEntry(float4 p:POSITION):POSITION{return p*Tint;}\n"
        "float4 PixelEntry():COLOR0{return float4(0.25,0.5,0.75,1.0);}\n"
        "technique main {pass draw {VertexShader=compile vs_3_0 VertexEntry();PixelShader=compile ps_3_0 PixelEntry();}}\n";
    // Same position-only source as the shipped five-launch control. This
    // exercises real compilation, lowering and renderer CPU validation without a GPU.
    constexpr std::string_view route_text =
        "float4 VertexEntry(float4 p:POSITION):POSITION {return float4(p.x * 0.002, p.z * 0.002, 0.5, 1.0);}\n"
        "float4 PixelEntry():COLOR0 {return float4(0.25,0.5,0.75,1.0);}\n"
        "technique main {pass draw {VertexShader=compile vs_3_0 VertexEntry();PixelShader=compile ps_3_0 PixelEntry();}}\n";
    { std::ofstream output(root / "mod/art/shaders/invented.fx", std::ios::binary); output << text; }
    { std::ofstream output(root / "mod/art/shaders/route.fx", std::ios::binary); output << route_text; }
    // SAC-37: two passes, then a screen derivative (which the lowering refuses), then the technique above.
    constexpr std::string_view lower_text =
        "float4 VertexRamp(float4 p:POSITION,out float4 c:TEXCOORD0):POSITION{c=p;return p;}\n"
        "float4 PixelRamp(float4 c:TEXCOORD0):COLOR0{return ddx(c);}\n"
        "float4 VertexEntry(float4 p:POSITION):POSITION{return p;}\n"
        "float4 PixelEntry():COLOR0{return float4(0.25,0.5,0.75,1.0);}\n"
        "technique two {pass a {VertexShader=compile vs_3_0 VertexEntry();PixelShader=compile ps_3_0 PixelEntry();}"
        "pass b {VertexShader=compile vs_3_0 VertexEntry();PixelShader=compile ps_3_0 PixelEntry();}}\n"
        "technique ramp {pass draw {VertexShader=compile vs_3_0 VertexRamp();PixelShader=compile ps_3_0 PixelRamp();}}\n"
        "technique main {pass draw {VertexShader=compile vs_3_0 VertexEntry();PixelShader=compile ps_3_0 PixelEntry();}}\n";
    { std::ofstream output(root / "mod/art/shaders/lower.fx", std::ios::binary); output << lower_text; }
    auto unsupported_profile = std::string(text);
    unsupported_profile.replace(unsupported_profile.find("vs_3_0"), 6U, "vs_4_0");
    auto unsupported_semantic = std::string(text);
    unsupported_semantic.replace(unsupported_semantic.find("p:POSITION"), 10U, "p:BLENDWEIGHT");
    { std::ofstream output(root / "mod/art/shaders/profile.fx", std::ios::binary); output << unsupported_profile; }
    { std::ofstream output(root / "mod/art/shaders/semantic.fx", std::ios::binary); output << unsupported_semantic; }
    const std::array layers{vfs::MountSpec{"mod", root / "mod", "data", {}}};
    auto mounted = vfs::Vfs::mount(layers);
    check(bool(mounted), "invented source mount"); if (!mounted) return;
    runtime::Runtime library;
    check(library.open(directory) == runtime::Status::ready, "exact pinned package opens");
    runtime::CompilerSession session(std::move(library));
    const auto verified = runtime::compiler_identity(session);
    check(verified && verified->public_c_abi.pointer_bits == 64U, "activation obtains verified identity without translation");
    assets::ShaderSourceProvider provider(mounted.value(), "data/art/shaders");
    auto frozen = runtime::preprocess_source(session, provider, "data/art/shaders/invented.fx");
    check(frozen.source.has_value(), "invented source is preprocessed through the mounted provider");
    if (!frozen.source) return;
    auto context = std::make_shared<activation::SourceSnapshot>(); context->source = std::move(*frozen.source);
    activation::Input input;
    input.effect = "invented"; input.form = presentation::shader_report::SelectedForm::source;
    input.logical = "data/art/shaders/invented.fx"; input.context = context;
    input.bytes.assign(reinterpret_cast<const std::byte*>(text.data()), reinterpret_cast<const std::byte*>(text.data()) + text.size());
    input.sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
    input.cache_key = presentation::shader_cache::Key{std::string(64U, '7')};
    auto cache = std::make_shared<presentation::shader_cache::Cache>(root / "cache",
        presentation::shader_cache::Limits{16U * 1024U * 1024U, 4U * 1024U * 1024U, 64U, 128U});
    std::size_t prewarms{};
    material::Compiler compiler(std::move(session), cache, [&](const material::Program& program)
        -> std::shared_ptr<const activation::Artifact> {
        const auto valid = presentation::validate_material(program.material);
        check(bool(valid), "translated program passes production renderer CPU preflight");
        if (!valid) {
            std::cerr << valid.error().code << ": " << valid.error().message << '\n';
            return {};
        }
        ++prewarms; return std::make_shared<Device>();
    }, desktop_settings);
    activation::Publisher publisher;
    activation::Job cold(publisher.begin(), "cold", {input}, compiler.operations()); cold.step(16U);
    check(cold.progress().state == activation::State::complete && cold.progress().admitted == 1U, "cold activation admits a complete invented program");
    if (cold.progress().admitted != 1U) {
        if (const auto& diagnostic = compiler.wrapper_refusal())
            std::cerr << "material wrapper refusal " << diagnostic->code << ": " << diagnostic->message << '\n';
        if (const auto result = cold.result()) for (const auto& effect : result->effects)
            for (const auto& diagnostic : effect.diagnostics) std::cerr << "activation refusal " << static_cast<int>(diagnostic.stage)
                << '/' << static_cast<int>(diagnostic.reason) << '\n';
        return;
    }
    check(publisher.publish(cold), "complete cold generation publishes atomically");
    const auto old = publisher.active();
    const auto* resident = material::find(*old, "invented");
    check(resident && !resident->program.vertex.uniforms.empty(),
        "real compiler fixture reconciles a numeric uniform rather than only constant-only stages");
    if (resident) {
        auto instance = material::make_instance(resident->program);
        check(bool(material::update(resident->program, {}, instance)) && instance.valid,
            "real source parameter defaults execute through the retained P5 plan");
    }
    const auto counts = compiler.work();
    const auto cold_bytes = compiler.resident_bytes();
    check(cold_bytes > 0U && cold_bytes <= 64U * 1024U * 1024U, "cold generation reports its charged CPU payload");
    check(counts.source_compilations == 2U && counts.translations == 2U && prewarms == 1U,
        "cold work counters cover both stage compiles and translations before publication");
    activation::Job warm(publisher.begin(), "warm", {input}, compiler.operations()); warm.step(16U);
    const auto warm_counts = compiler.work();
    check(warm.progress().admitted == 1U && warm_counts.source_compilations == counts.source_compilations
        && warm_counts.translations == counts.translations && warm_counts.cache_hits >= counts.cache_hits + 4U,
        "warm activation has zero source compilations and zero backend translations");
    check(publisher.publish(warm) && material::find(*old, "invented") && material::find(*publisher.active(), "invented"),
        "mod-generation handover retains old admitted readers");
    check(compiler.resident_bytes() == 2U * cold_bytes,
        "old and current generation payloads both remain charged during handover");
    // STC-08: another graphics card, other detail settings and an engine that refuses the shader leave the same stored files.
    using Stored = std::map<std::string, std::string>;
    const auto stored_files = [](const std::filesystem::path& folder) {
        Stored files;
        for (const auto& entry : std::filesystem::directory_iterator(folder)) if (entry.path().extension() == ".eawrshader") {
            std::ifstream in(entry.path(), std::ios::binary);
            files[entry.path().filename().string()] = std::string(std::istreambuf_iterator<char>(in), {});
        }
        return files;
    };
    const auto launch = [&](const std::filesystem::path& folder, const presentation::shader_techniques::Settings& settings, const bool accepts) {
        runtime::Runtime loaded;
        check(loaded.open(directory) == runtime::Status::ready, "stored-output control opens the verified package");
        auto disk = std::make_shared<presentation::shader_cache::Cache>(folder,
            presentation::shader_cache::Limits{16U * 1024U * 1024U, 4U * 1024U * 1024U, 64U, 128U});
        std::size_t asked{};
        material::Compiler fresh(runtime::CompilerSession(std::move(loaded)), disk,
            [&](const material::Program&) -> std::shared_ptr<const activation::Artifact> {
                ++asked;
                return accepts ? std::make_shared<Device>() : nullptr;
            }, settings);
        activation::Job job(1U, "stored-output", {input}, fresh.operations()); job.step(16U);
        return std::tuple{job.progress().admitted, fresh.work().translations, asked};
    };
    constexpr presentation::shader_techniques::Settings other_card{0U, 0U, 0x1002U, false};
    check(launch(root / "card-one", desktop_settings, true) == std::tuple{std::size_t{1U}, std::size_t{2U}, std::size_t{1U}}, "one card translates and draws");
    check(std::get<1>(launch(root / "card-two", other_card, false)) == 2U, "another card translates the same two stages");
    const auto card_one = stored_files(root / "card-one");
    check(!card_one.empty() && card_one == stored_files(root / "card-two"), "both store the same files with the same bytes");
    // The engine's answer is asked for at every start and never stored, neither yes nor no.
    check(launch(root / "card-one", desktop_settings, false) == std::tuple{std::size_t{0U}, std::size_t{0U}, std::size_t{1U}}, "a stored shader the engine refuses today is not drawn");
    // The choice of a technique is made anew too: at detail 0 none fits, so nothing is asked, drawn or translated.
    check(launch(root / "card-one", other_card, true) == std::tuple{std::size_t{0U}, std::size_t{0U}, std::size_t{0U}}, "a stored shader does not answer for another choice");
    check(launch(root / "card-one", desktop_settings, true) == std::tuple{std::size_t{1U}, std::size_t{0U}, std::size_t{1U}}, "and is asked for again at the next start");
    check(launch(root / "card-two", desktop_settings, true) == std::tuple{std::size_t{1U}, std::size_t{0U}, std::size_t{1U}}, "a refusal at the first start does not stick");
    check(card_one == stored_files(root / "card-one"), "no answer of the engine changes a stored file");
    // The same files one place lower in the chain: the frozen source, and with it every key and stored byte, is the same.
    std::filesystem::create_directories(root / "top");
    const std::array lower_layers{vfs::MountSpec{"mod", root / "top", "data", {}}, vfs::MountSpec{"mod-parent-1", root / "mod", "data", {}}};
    auto lower_mounted = vfs::Vfs::mount(lower_layers);
    check(bool(lower_mounted), "the same source mounts one place lower");
    if (lower_mounted) {
        assets::ShaderSourceProvider lower_provider(lower_mounted.value(), "data/art/shaders");
        runtime::Runtime lower_library;
        check(lower_library.open(directory) == runtime::Status::ready, "mod order control opens the verified package");
        runtime::CompilerSession lower_session(std::move(lower_library));
        const auto lower = runtime::preprocess_source(lower_session, lower_provider, "data/art/shaders/invented.fx");
        check(lower.source && lower.source->dependencies.front().source.layer_id == "mod-parent-1"
            && lower.source->manifest_sha256 == context->source.manifest_sha256, "a mod order that changes no file changes no source identity");
    }
    // Seed only source entries produced under another verified-identity partition.
    // If the production key becomes constant, these become hits and the measured
    // source compilation assertion fails, even though bytecode is otherwise valid.
    auto foreign_cache = std::make_shared<presentation::shader_cache::Cache>(root / "foreign-cache",
        presentation::shader_cache::Limits{16U * 1024U * 1024U, 4U * 1024U * 1024U, 64U, 128U});
    if (verified) {
        auto changed = *verified; changed.package_lock_sha256[0U] ^= std::byte{1U};
        const auto accept = [](std::span<const std::uint8_t> bytes) { return !bytes.empty(); };
        for (const auto& [entry, profile] : std::array{
            std::pair{"VertexEntry", "vs_3_0"}, std::pair{"PixelEntry", "ps_3_0"}}) {
            const auto current_key = material::source_stage_cache_key(*input.cache_key, entry, profile, *verified);
            const auto foreign_key = material::source_stage_cache_key(*input.cache_key, entry, profile, changed);
            const auto cached = cache->lookup(current_key, true, accept);
            check(cached.status == presentation::shader_cache::Status::hit,
                "identity replacement control obtains real compiled source bytes");
            check(foreign_cache->store(foreign_key, true, cached.payload, accept)
                == presentation::shader_cache::Status::stored, "foreign identity source partition is seeded");
        }
    }
    const auto open_session = [&]() {
        runtime::Runtime loaded;
        check(loaded.open(directory) == runtime::Status::ready, "budget/identity control opens verified package");
        return runtime::CompilerSession(std::move(loaded));
    };
    const auto device = [](const material::Program&) { return std::make_shared<Device>(); };
    {
        auto lower_session = open_session();
        auto lower_source = runtime::preprocess_source(lower_session, provider, "data/art/shaders/lower.fx");
        check(lower_source.source.has_value(), "the effect with two refused techniques is preprocessed");
        if (lower_source.source) {
            auto lower_context = std::make_shared<activation::SourceSnapshot>(); lower_context->source = std::move(*lower_source.source);
            auto lower_input = input;
            lower_input.effect = "lower"; lower_input.logical = "data/art/shaders/lower.fx"; lower_input.context = lower_context;
            lower_input.bytes.assign(reinterpret_cast<const std::byte*>(lower_text.data()), reinterpret_cast<const std::byte*>(lower_text.data()) + lower_text.size());
            lower_input.sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(lower_text.data()), lower_text.size()});
            lower_input.cache_key = presentation::shader_cache::Key{std::string(64U, '8')};
            material::Compiler lower_compiler(std::move(lower_session), cache, device, desktop_settings);
            activation::Job lower_job(1U, "lower", {lower_input}, lower_compiler.operations()); lower_job.step(16U);
            const auto generation = lower_job.result();
            check(generation && lower_job.progress().admitted == 1U, "the lowest technique is admitted");
            if (generation) {
                const auto choice = activation::technique_choice(generation->effects[0U]);
                check(choice.taken && choice.taken->name == "main" && choice.refused.size() == 2U, "the record names the technique taken and both better ones");
                if (choice.refused.size() == 2U) {
                    check(choice.refused[0U].technique->name == "two"
                        && choice.refused[0U].diagnostic.reason == presentation::shader_report::Reason::unsupported_technique
                        && !choice.refused[0U].technique->detail.empty(), "a technique with two draw passes is refused as such");
                    check(choice.refused[1U].technique->name == "ramp" && !choice.refused[1U].technique->detail.empty(), "a refused program keeps its reason");
                }
                for (const auto& line : activation::technique_notes(*generation)) std::cerr << line << '\n';
            }
        }
    }
    material::Compiler replaced(open_session(), foreign_cache, device, desktop_settings);
    activation::Cancellation replacement_token;
    const auto replacement = replaced.prepare(input, replacement_token);
    const auto replacement_work = replaced.work();
    check(replacement.artifact && replacement_work.source_compilations == 2U && replacement_work.translations == 2U,
        "changed compiler identity misses foreign source bytes and recompiles/retranslates both stages");
    std::cout << "identity replacement source=" << replacement_work.source_compilations
        << " translate=" << replacement_work.translations << '\n';
    const auto budget_reason = [](const auto& result) {
        return std::any_of(result.diagnostics.begin(), result.diagnostics.end(), [](const auto& diagnostic) {
            return diagnostic.reason == presentation::shader_report::Reason::budget_exceeded;
        });
    };
    for (unsigned tier = 0U; tier < 3U; ++tier) {
        material::ActivationLimits limits;
        if (tier == 0U) limits.stages = 1U;
        else if (tier == 1U) limits.programs = 1U;
        else limits.prepared = 1U;
        material::Compiler bounded(open_session(), cache, device, desktop_settings, limits);
        const auto over = bounded.prepare(input, replacement_token);
        check(!over.artifact && budget_reason(over) && bounded.resident_bytes() == 0U,
            "each tightened per-effect payload limit takes its real refusal branch");
    }
    material::ActivationLimits resident_limit; resident_limit.resident = cold_bytes;
    material::Compiler bounded(open_session(), cache, device, desktop_settings, resident_limit);
    const auto bounded_prepared = bounded.prepare(input, replacement_token);
    check(bounded_prepared.artifact && !bounded_prepared.variants.empty(), "resident cap control prepares a real program");
    if (bounded_prepared.artifact && !bounded_prepared.variants.empty()) {
        auto first = bounded.admit(input, bounded_prepared, bounded_prepared.variants.front(), replacement_token);
        const auto over = bounded.admit(input, bounded_prepared, bounded_prepared.variants.front(), replacement_token);
        check(first.artifact && !over.artifact && budget_reason(over) && bounded.resident_bytes() == cold_bytes,
            "resident cap refuses retained payload before a second device prewarm");
        first.artifact.reset();
        check(bounded.resident_bytes() == 0U
            && bounded.admit(input, bounded_prepared, bounded_prepared.variants.front(), replacement_token).artifact,
            "released resident charge permits admission again");
    }
    activation::Cancellation prewarm_token;
    material::Compiler cancelled_prewarm(open_session(), cache, [&](const material::Program&) {
        prewarm_token.requested.store(true); return std::make_shared<Device>();
    }, desktop_settings);
    const auto before_cancel = cancelled_prewarm.prepare(input, prewarm_token);
    check(before_cancel.artifact && !before_cancel.variants.empty(), "prewarm cancellation control prepares");
    if (before_cancel.artifact && !before_cancel.variants.empty())
        check(!cancelled_prewarm.admit(input, before_cancel, before_cancel.variants.front(), prewarm_token).artifact
            && cancelled_prewarm.resident_bytes() == 0U && cancelled_prewarm.work().admissions == 1U
            && cancelled_prewarm.work().prewarms == 0U,
            "cancellation during prewarm releases CPU charge and prevents resident publication");
    const auto before_late = compiler.work().translations;
    check(material::find(*publisher.active(), "late") == nullptr && compiler.work().translations == counts.translations,
        "battle-time late lookup does zero translation work");
    const auto late_translations = compiler.work().translations - before_late;
    activation::Job stale(publisher.begin(), "stale", {input}, compiler.operations()); stale.step(16U);
    const auto latest = publisher.begin(); publisher.cancel(latest);
    check(!publisher.publish(stale), "cancelled/superseded mod generation cannot publish");
    material::Compiler unavailable(runtime::CompilerSession(runtime::Runtime{}), cache, [&](const material::Program&) {
        ++prewarms; return std::make_shared<Device>();
    }, desktop_settings);
    activation::Job no_package(publisher.begin(), "no-package", {input}, unavailable.operations()); no_package.step(16U);
    check(no_package.progress().admitted == 0U && unavailable.work().translations == 0U
        && unavailable.work().cache_hits == 0U, "missing package cannot admit even a previously cached program");
    runtime::Runtime no_device_library;
    check(no_device_library.open(directory) == runtime::Status::ready, "device refusal uses a valid compiler session");
    material::Compiler refused_device(runtime::CompilerSession(std::move(no_device_library)), cache, {}, desktop_settings);
    activation::Cancellation token;
    const auto cpu_only = refused_device.prepare(input, token);
    check(cpu_only.artifact && !cpu_only.variants.empty()
        && !refused_device.admit(input, cpu_only, cpu_only.variants.front(), token).artifact
        && refused_device.resident_bytes() == 0U,
        "a CPU payload without real renderer prewarm cannot become resident");
    for (const auto& entry : std::filesystem::directory_iterator(root / "cache")) if (entry.is_regular_file()) {
        std::ofstream corrupt(entry.path(), std::ios::binary | std::ios::trunc); corrupt << "corrupt";
    }
    activation::Job recovery(publisher.begin(), "recovery", {input}, compiler.operations()); recovery.step(16U);
    check(recovery.progress().admitted == 1U && compiler.work().translations > counts.translations,
        "corrupt cache is regenerated during activation");
    runtime::Runtime acquisition_library;
    check(acquisition_library.open(directory) == runtime::Status::ready, "refusal fixtures use verified source acquisition");
    runtime::CompilerSession acquisition(std::move(acquisition_library));
    const auto refusal = [&](std::string_view name, presentation::shader_report::Reason reason) {
        const auto logical = std::string("data/art/shaders/") + std::string(name) + ".fx";
        auto source = runtime::preprocess_source(acquisition, provider, logical);
        check(source.source.has_value(), "refusal fixture is independently preprocessed");
        if (!source.source) return;
        auto snapshot = std::make_shared<activation::SourceSnapshot>(); snapshot->source = std::move(*source.source);
        auto candidate = input; candidate.logical = logical; candidate.effect = name;
        candidate.context = snapshot; candidate.cache_key.reset();
        candidate.bytes = snapshot->source.expanded;
        candidate.sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(candidate.bytes.data()), candidate.bytes.size()});
        const auto prepared = compiler.prepare(candidate, token);
        check(!prepared.artifact && std::any_of(prepared.diagnostics.begin(), prepared.diagnostics.end(),
            [&](const auto& diagnostic) { return diagnostic.reason == reason; }), "profile/semantic refusal retains its named cause");
    };
    refusal("profile", presentation::shader_report::Reason::unsupported_profile);
    refusal("semantic", presentation::shader_report::Reason::unsupported_semantic);
    auto route_source = runtime::preprocess_source(acquisition, provider, "data/art/shaders/route.fx");
    check(route_source.source.has_value(), "five-launch source preprocesses without a GPU");
    if (route_source.source) {
        auto route_snapshot = std::make_shared<activation::SourceSnapshot>();
        route_snapshot->source = std::move(*route_source.source);
        auto route_input = input;
        route_input.effect = "route"; route_input.logical = "data/art/shaders/route.fx";
        route_input.context = route_snapshot; route_input.cache_key.reset();
        route_input.bytes = route_snapshot->source.expanded;
        route_input.sha256 = core::sha256_hex({reinterpret_cast<const std::uint8_t*>(route_input.bytes.data()), route_input.bytes.size()});
        activation::Job route_cpu(publisher.begin(), "route-cpu", {route_input}, compiler.operations());
        route_cpu.step(16U);
        check(route_cpu.progress().admitted == 1U,
            "five-launch source reaches successful renderer CPU preflight before device admission");
    }
    std::cout << "material work cold_source=" << counts.source_compilations << " cold_translate=" << counts.translations
        << " warm_source=" << warm_counts.source_compilations - counts.source_compilations
        << " warm_translate=" << warm_counts.translations - counts.translations
        << " warm_admitted=" << warm.progress().admitted << " battle_translate=" << late_translations
        << " cold_cpu_payload_bytes=" << cold_bytes << '\n';
}
} // namespace
int main(int argc, char** argv) {
    offline();
    if (argc == 2 && std::string_view(argv[1]) == "--package-env") {
#ifdef _WIN32
        char* path{};
        std::size_t length{};
        if (_dupenv_s(&path, &length, "EAWR_SHADER_RUNTIME_TEST_PACKAGE") != 0 || !path || length <= 1U) return 77;
        const std::unique_ptr<char, decltype(&std::free)> owner(path, &std::free);
#else
        const auto* path = std::getenv("EAWR_SHADER_RUNTIME_TEST_PACKAGE");
        if (!path || !*path) return 77;
#endif
        package(path);
    }
    return checks.finish();
}
