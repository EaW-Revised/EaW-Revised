// The client of the translator's own process and what both sides say (docs/behaviour/shader-helper.md).
//   shader_helper_tests                          the byte forms, on every platform
//   shader_helper_tests --fake <program>         a helper that misbehaves (Windows)
//   shader_helper_tests --package-env <program>  the real helper with the real package (Windows)
//   shader_helper_tests --other-package <program>  a helper built for another package than the one given (Windows)
//   shader_helper_tests --fake-role <program>      the same stand-in, asked as EAWR.exe is (Windows)
//   shader_helper_tests --package-role <EAWR.exe>  EAWR.exe in its helper role with the real package (Windows)
#include "../../../src/presentation/shader_stage/child_start.hpp"
#include "../../../src/presentation/shader_stage/helper_role.hpp"
#include "../../../src/presentation/shader_stage/internal.hpp"
#include "../../../src/presentation/shader_stage/launch_wait.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/presentation/shader_helper.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "held_program.hpp"
#include <tlhelp32.h>
#endif

using namespace eawr::presentation::shader_runtime;
namespace {
void check(const bool condition, const std::string& message) { if (!condition) throw std::runtime_error(message); }
std::vector<std::byte> words(const std::initializer_list<std::uint32_t> values) {
    std::vector<std::byte> out;
    for (const auto word : values) for (unsigned shift = 0U; shift < 32U; shift += 8U) out.push_back(static_cast<std::byte>(word >> shift));
    return out;
}
// The smallest vertex program: it hands its position on.
std::vector<std::byte> vertex() { return words({0xfffe0101, 0x1f, 0x80000000, 0x900f0000, 0x01, 0xc00f0000, 0x90e40000, 0xffff}); }
StageOptions options() {
    StageOptions out;
    out.required_capabilities = {CapabilityToken::d3d_bytecode_to_spirv, CapabilityToken::spirv_to_glsl_330,
        CapabilityToken::typed_resource_reflection, CapabilityToken::typed_interface_reflection, CapabilityToken::combined_sampler_relationships};
    out.variants = {VariantToken::desktop_glsl_330, VariantToken::preserve_clip_depth, VariantToken::preserve_vertex_y,
        VariantToken::uniform_blocks, VariantToken::combine_image_samplers};
    return out;
}
PreparedStageRequest asked_for(const StageOptions& plan) {
    PreparedStageRequest asked{plan, {}, {}};
    asked.canonical_options_manifest = detail::options_manifest(plan);
    return asked;
}
bool refused(const StageResult& result, const DiagnosticPhase phase, const DiagnosticReason reason) {
    return !result.artifact && result.diagnostics.size() == 1U && result.diagnostics[0].phase == phase && result.diagnostics[0].reason == reason;
}
void byte_forms() {
    const auto bytes = vertex();
    const auto program = eawr::assets::read_shader_program(bytes);
    check(bool(program), "the program is read");
    const auto asked = asked_for(options());
    const auto request = helper::encode_request(program.value(), asked);
    const auto read = helper::decode_request(request);
    check(read && read->program == bytes && detail::options_manifest(read->options) == asked.canonical_options_manifest, "a request comes back as sent");
    for (std::size_t size = 0U; size < request.size(); ++size)
        check(!helper::decode_request(std::span(request).first(size)), "a request that ends early is refused");
    auto longer = request;
    longer.push_back(std::byte{});
    check(!helper::decode_request(longer), "a request with a tail is refused");
    for (const auto at : {8U, 12U}) for (const auto value : {0x00U, 0x7fU, 0xffU}) {
        auto changed = request;
        for (unsigned index = 0U; index < 4U; ++index) changed[at + index] = static_cast<std::byte>(value);
        check(!helper::decode_request(changed), "a request with another size is refused");
    }
    std::size_t allowed{};
    for (unsigned phase = 0U; phase < 16U; ++phase) for (unsigned reason = 0U; reason < 32U; ++reason) {
        const auto answer = helper::encode_answer({{}, {{static_cast<DiagnosticPhase>(phase), static_cast<DiagnosticReason>(reason), Severity::error, {}, "text"}}});
        const auto result = helper::decode_answer(answer, asked);
        if (!result) continue;
        ++allowed;
        check(refused(*result, static_cast<DiagnosticPhase>(phase), static_cast<DiagnosticReason>(reason)), "a refusal comes back as sent");
        check(result->diagnostics[0].detail.find("text") == std::string::npos, "no text of the other side is kept");
        check(result->diagnostics[0].reason != DiagnosticReason::cancelled && result->diagnostics[0].reason != DiagnosticReason::translator_stopped
            && result->diagnostics[0].reason != DiagnosticReason::dependency_unavailable && result->diagnostics[0].phase != DiagnosticPhase::cache_read,
            "the other side cannot name a state only this side knows");
    }
    helper::Exchange head;
    check(!helper::same_versions(head), "a head without its capacity is not ours");
    head.capacity = helper::capacity;
    check(helper::same_versions(head), "both sides fill in their versions");
    for (auto* field : {&head.magic, &head.version, &head.checks}) {
        ++*field;
        check(!helper::same_versions(head), "another mark, protocol or version of our checks is refused");
        --*field;
    }
    check(allowed == 50U, "five phases with ten reasons");
    const auto refusal = helper::encode_answer({{}, {{DiagnosticPhase::stage_compile, DiagnosticReason::invalid_shader, Severity::error, {}, {}}}});
    for (std::size_t size = 0U; size < refusal.size(); ++size)
        check(!helper::decode_answer(std::span(refusal).first(size), asked), "an answer that ends early is refused");
    auto result = refusal;
    result[8] = std::byte{1};
    for (std::size_t at = 12U; at < 20U; ++at) result[at] = std::byte{};
    check(!helper::decode_answer(result, asked), "a result without an envelope is refused");
    CompilerSession closed{Runtime{}};
    const auto nonsense = helper::decode_answer(helper::answer_request(closed, std::span(request).first(7U)), asked);
    check(nonsense && refused(*nonsense, DiagnosticPhase::stage_input, DiagnosticReason::malformed_stage), "the helper answers a request it cannot read");
    struct Counting final : RemoteTranslator {
        std::size_t calls{};
        StageResult translate(const eawr::assets::EffectProgram&, const PreparedStageRequest&, const std::atomic<bool>*) override { ++calls; return {}; }
    };
    const auto counting = std::make_shared<Counting>();
    CompilerSession unverified(Runtime{}, counting);
    check(refused(translate_stage(unverified, program.value(), options()), DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable)
        && !compiler_identity(unverified) && counting->calls == 0U, "without a verified package nothing is asked");
}
// The helper start waits on its own thread so a Skip or a close is never held by a start the system
// is sitting on. This is the heart of that wait: it never runs past its limit, cancel ends it at once,
// and a start that comes back is taken. The real launch leaves a start that never returns to finish on
// its own thread; here the wait is exercised with a flag that may never be set.
void launch_wait_forms() {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    // A start that never comes back: the wait gives up at its limit instead of hanging.
    {
        std::atomic<bool> done{false};
        Clock::duration took{};
        const auto begin = Clock::now();
        const bool in_time = detail::await_start(done, 100ms, nullptr, took);
        const auto waited = Clock::now() - begin;
        check(!in_time, "a start that never returns is not waited for without end");
        check(waited < 5s, "the wait ends near its limit, not forever");
        check(took >= 90ms, "the wait does last about its limit");
    }
    // Cancel ends the wait at once, long before a 60 s limit: this is what Skip and close rely on.
    {
        std::atomic<bool> done{false};
        std::atomic<bool> cancelled{true};
        Clock::duration took{};
        const auto begin = Clock::now();
        const bool in_time = detail::await_start(done, 60s, &cancelled, took);
        check(!in_time, "a cancelled start is not taken");
        check(Clock::now() - begin < 5s, "cancel ends the wait at once");
    }
    // A start that comes back in time is taken as done.
    {
        std::atomic<bool> done{false};
        std::thread setter([&] { std::this_thread::sleep_for(50ms); done.store(true, std::memory_order_release); });
        Clock::duration took{};
        const bool in_time = detail::await_start(done, 10s, nullptr, took);
        setter.join();
        check(in_time, "a start that comes back in time is taken");
    }
}
// The retry across the two tries: a cancelled or failed first try does the right thing, and no stale note
// from a timed-out first try survives. The single start is a fake here, because a real timed-out start needs
// the system to hold CreateProcess, which cannot be staged in a test.
void retry_forms() {
    using namespace std::chrono_literals;
    using detail::StartOutcome;
    using Clock = std::chrono::steady_clock;
    // A start that comes back on the first try: taken once, no retry, and the adopted start's cleared note stays.
    {
        std::string note = "stale";
        std::size_t tries = 0; Clock::duration waited{}; int calls = 0;
        const auto out = detail::start_with_retry([&](std::chrono::milliseconds) { ++calls; note.clear(); return StartOutcome::ok; },
            20s, nullptr, note, tries, waited, 5s);
        check(out == StartOutcome::ok && calls == 1 && tries == 1 && note.empty(), "a first-try start is taken once and keeps its cleared note");
    }
    // Timed out first, then ready: retried, and the first try's note does not survive the success.
    {
        std::string note;
        std::size_t tries = 0; Clock::duration waited{}; int calls = 0;
        const auto out = detail::start_with_retry([&](std::chrono::milliseconds) {
            if (++calls == 1) { note = "the translator's helper program did not start within 5000 ms"; return StartOutcome::timed_out; }
            note.clear(); return StartOutcome::ok; }, 20s, nullptr, note, tries, waited, 5s);
        check(out == StartOutcome::ok && calls == 2 && tries == 2 && note.empty(),
              "a timed-out first try is retried and the stale note does not survive a success");
    }
    // A Skip seen between the tries: cancelled, not timed_out, no second try, and the did-not-start note is replaced.
    {
        std::string note;
        std::atomic<bool> cancelled{false};
        std::size_t tries = 0; Clock::duration waited{}; int calls = 0;
        const auto out = detail::start_with_retry([&](std::chrono::milliseconds) {
            ++calls; cancelled.store(true);
            note = "the translator's helper program did not start within 5000 ms"; return StartOutcome::timed_out; },
            20s, &cancelled, note, tries, waited, 5s);
        check(out == StartOutcome::cancelled && calls == 1, "a Skip between the tries is a cancel and starts no second try");
        check(note.find("did not start") == std::string::npos && note.find("cancelled") != std::string::npos,
              "the first try's did-not-start note is replaced on a cancel between tries");
    }
    // A failed first try (not a timeout) is not retried.
    {
        std::string note = "the translator's helper program could not start (pin, Windows error 5)";
        std::atomic<bool> cancelled{false};
        std::size_t tries = 0; Clock::duration waited{}; int calls = 0;
        const auto out = detail::start_with_retry([&](std::chrono::milliseconds) { ++calls; return StartOutcome::failed; },
            20s, &cancelled, note, tries, waited, 5s);
        check(out == StartOutcome::failed && calls == 1, "a failed first try is not retried");
    }
}
#ifdef _WIN32
using Clock = std::chrono::steady_clock;
std::string role_build; // not empty: the program is asked to take the helper role, as EAWR.exe of this build
constexpr const char* fake_build = "0.3.16+1111111111111111111111111111111111111111+gcsync1"; // fake_shader_helper.cpp
HelperSettings settings(const std::filesystem::path& program, const std::filesystem::path& package = L"C:\\none") {
    return {.program = program.wstring(), .package = package.wstring(), .role_build = role_build, .time_limit = std::chrono::milliseconds(20000), .memory_bytes = std::size_t{128U} * 1024U * 1024U,
        .effects_per_helper = 0U, .failures_in_a_row = 3U};
}
void mode(const wchar_t* name) { SetEnvironmentVariableW(L"EAWR_FAKE_HELPER", name); }
void misbehaving(const std::filesystem::path& program_path) {
    const auto bytes = vertex();
    const auto program = eawr::assets::read_shader_program(bytes).value();
    const auto asked = asked_for(options());
    constexpr auto stopped = DiagnosticReason::translator_stopped;
    const auto compile = DiagnosticPhase::stage_compile;
    {
        mode(L"answers");
        Helper helper(settings(program_path));
        check(helper.starts() == 0U && !helper.running() && helper.take_note().empty(), "nothing starts before the first stage");
        helper.next_effect("base");
        for (int index = 0; index < 3; ++index)
            check(refused(helper.translate(program, asked), compile, DiagnosticReason::invalid_shader), "the request arrives and the answer comes back");
        helper.next_effect("base");
        check(refused(helper.translate(program, asked), compile, DiagnosticReason::invalid_shader) && helper.starts() == 1U, "one helper serves a layer");
        helper.next_effect("mod");
        check(helper.starts() == 1U, "another layer alone starts nothing");
        check(refused(helper.translate(program, asked), compile, DiagnosticReason::invalid_shader) && helper.starts() == 2U, "another layer gets a new helper");
        check(!helper.take_failure() && !helper.busy(), "a refusal is no failure of the helper");
    }
    {
        auto one = settings(program_path);
        one.effects_per_helper = 1U;
        Helper helper(one);
        for (int index = 0; index < 3; ++index) { helper.next_effect("base"); static_cast<void>(helper.translate(program, asked)); }
        check(helper.starts() == 3U, "the number of effects per helper can be limited");
    }
    for (const auto* name : {L"ends", L"faults", L"too-much", L"far-too-much", L"no-status", L"nonsense", L"empty", L"another-reason", L"tail"}) {
        mode(name);
        Helper helper(settings(program_path));
        const auto label = std::filesystem::path(name).string();
        check(refused(helper.translate(program, asked), compile, stopped) && helper.take_failure() && !helper.take_failure(), label + " is a failure, told once");
        check(!helper.take_note().empty() && helper.take_note().empty(), label + " has one line");
        mode(L"answers");
        check(refused(helper.translate(program, asked), compile, DiagnosticReason::invalid_shader) && helper.starts() == 2U && !helper.take_failure(),
            label + " leaves the next stage a new helper");
    }
    {
        mode(L"hangs");
        auto quick = settings(program_path);
        quick.time_limit = std::chrono::milliseconds(4000);
        Helper helper(quick);
        const auto begin = Clock::now();
        check(refused(helper.translate(program, asked), compile, stopped) && !helper.take_failure() && helper.take_note().find("time limit") != std::string::npos,
            "a helper that hangs is ended, and no effect is to blame");
        check(Clock::now() - begin < std::chrono::seconds(20), "after the time limit");
        for (int index = 0; index < 2; ++index) check(refused(helper.translate(program, asked), compile, stopped), "it may fail three times");
        check(refused(helper.translate(program, asked), DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable) && helper.starts() == 3U,
            "then it counts as absent");
        check(!helper.cannot_run(), "but the translator did run");
    }
    {
        Helper helper(settings(program_path));
        std::atomic<bool> cancelled{};
        std::thread skip([&] { std::this_thread::sleep_for(std::chrono::milliseconds(700)); cancelled = true; });
        const auto begin = Clock::now();
        const auto result = helper.translate(program, asked, &cancelled);
        const auto took = Clock::now() - begin;
        skip.join();
        check(!result.artifact && result.diagnostics[0].reason == DiagnosticReason::cancelled && !helper.take_failure(), "a skip is no failure");
        check(took < std::chrono::seconds(10), "a skip does not wait for the time limit");
    }
    {
        // A line that nobody has read yet belongs to the helper before; it must not be told after a skip while the next one gets ready.
        mode(L"ends");
        Helper helper(settings(program_path));
        check(refused(helper.translate(program, asked), compile, stopped) && helper.starts() == 1U, "the first helper ends and leaves its line");
        mode(L"start-hangs");
        std::atomic<bool> cancelled{};
        std::thread skip([&] { std::this_thread::sleep_for(std::chrono::milliseconds(700)); cancelled = true; });
        const auto result = helper.translate(program, asked, &cancelled);
        skip.join();
        check(!result.artifact && result.diagnostics[0].reason == DiagnosticReason::cancelled, "a skip while the helper gets ready is a skip");
        check(helper.starts() == 2U && helper.take_note().empty(), "and the old line is gone");
    }
    for (const auto* name : {L"start-ends", L"package-refused", L"start-hangs"}) {
        mode(name);
        auto quick = settings(program_path);
        quick.time_limit = std::chrono::milliseconds(4000);
        Helper helper(quick);
        for (int index = 0; index < 2; ++index) {
            const auto result = helper.translate(program, asked);
            check(!result.artifact && result.diagnostics[0].phase == DiagnosticPhase::package_load, "a helper that does not get ready is absent");
        }
        check(helper.starts() == 1U && !helper.take_failure() && !helper.take_note().empty(), "it is tried once, and no effect is to blame");
        check(helper.cannot_run(), "and the translator cannot run");
    }
    for (const auto* name : {L"old-checks", L"old-protocol"}) {
        mode(name);
        Helper helper(settings(program_path));
        for (int index = 0; index < 2; ++index)
            check(refused(helper.translate(program, asked), DiagnosticPhase::package_load, DiagnosticReason::dependency_abi) || index == 1,
                "a helper of another version is not used, so none of its refusals is stored");
        check(helper.starts() == 1U && !helper.take_failure() && helper.take_note().find("another version") != std::string::npos, "and the log says why");
        check(helper.cannot_run(), "and the translator cannot run");
    }
    {
        mode(L"ends-idle");
        Helper helper(settings(program_path));
        for (std::size_t index = 1U; index <= 5U; ++index) {
            check(refused(helper.translate(program, asked), compile, DiagnosticReason::invalid_shader) && helper.starts() == index && !helper.take_failure(),
                "a helper that ended between two stages is replaced, and no effect is to blame");
            const auto until = Clock::now() + std::chrono::seconds(60); // a busy host may take its time
            while (helper.running() && Clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            check(!helper.running(), "the stand-in has ended");
        }
    }
    {
        mode(L"ends-before-reading");
        Helper helper(settings(program_path));
        check(refused(helper.translate(program, asked), DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable) && !helper.take_failure(),
            "a request the helper never read is not to blame");
    }
    {
        mode(L"second-hangs");
        auto quick = settings(program_path);
        quick.time_limit = std::chrono::milliseconds(4000);
        Helper helper(quick);
        for (std::size_t index = 1U; index <= 3U; ++index) {
            check(refused(helper.translate(program, asked), compile, DiagnosticReason::invalid_shader), "a refusal");
            check(refused(helper.translate(program, asked), compile, stopped) && !helper.take_failure() && helper.starts() == index, "then a hang");
        }
        check(refused(helper.translate(program, asked), DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable) && helper.starts() == 3U,
            "refusals between the failures do not start a fourth helper");
    }
    {
        Helper helper(settings(program_path.parent_path() / "no-such-helper.exe"));
        check(refused(helper.translate(program, asked), DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable) && helper.starts() == 0U
            && !helper.take_failure() && helper.take_note().starts_with("the translator's helper program is missing"), "a missing helper is an absent translator");
        check(helper.cannot_run() && !Helper(settings(program_path)).cannot_run(), "only a helper that was needed can be missed");
        Helper by_name(settings(program_path.filename()));
        check(refused(by_name.translate(program, asked), DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable) && by_name.starts() == 0U
            && by_name.take_note().starts_with("the translator's helper program is missing"), "a helper is never looked up in the current folder");
    }
    {
        const auto file = std::filesystem::temp_directory_path() / ("eawr-shader-helper-" + std::to_string(GetCurrentProcessId()) + ".txt");
        SetEnvironmentVariableW(L"EAWR_FAKE_HELPER_FILE", file.c_str());
        mode(L"confined");
        Helper helper(settings(program_path));
        const auto result = helper.translate(program, asked);
        std::error_code error;
        const bool written = std::filesystem::remove(file, error);
        check(!written && refused(result, compile, DiagnosticReason::invalid_shader), "no file, no child process, no memory over the limit");
    }
}
// EAWR.exe is started as the helper only when the file says that it belongs to this build, and nobody can change it meanwhile.
void other_program(const std::filesystem::path& program_path) {
    const auto bytes = vertex();
    const auto program = eawr::assets::read_shader_program(bytes).value();
    const auto asked = asked_for(options());
    mode(L"answers");
    const auto absent = [&](const std::filesystem::path& file, const std::string& build, const std::string_view line, const std::string& what) {
        auto one = settings(file);
        one.role_build = build;
        Helper helper(one);
        const auto begin = Clock::now();
        check(refused(helper.translate(program, asked), DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable)
            && helper.starts() == 0U && helper.cannot_run() && !helper.take_failure(), what);
        const auto note = helper.take_note();
        check(note.find(line) != std::string::npos, what + ": " + note);
        check(Clock::now() - begin < std::chrono::seconds(4), what + " is known at once");
    };
    absent(program_path, "0.3.16+2222222222222222222222222222222222222222+gcsync1", "another version", "the same version of another commit is not started");
    absent(program_path, "0.3.17+1111111111111111111111111111111111111111+gcsync1", "another version", "another version of the same commit is not started");
    absent(program_path, "0.3.16", "another version", "the whole identity counts, not its beginning");
    absent(program_path, std::string(fake_build) + std::string(80, 'x'), "another version", "an identity that no record can hold");
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    absent(std::filesystem::path(self).parent_path() / "no-such-launcher.exe", fake_build, "missing", "a program that is not there");
    const auto copy = std::filesystem::temp_directory_path() / ("eawr-role-" + std::to_string(GetCurrentProcessId()) + ".exe");
    std::filesystem::copy_file(program_path, copy, std::filesystem::copy_options::overwrite_existing);
    {
        // Somebody writes to it right now, as an update does.
        const auto writer = CreateFileW(copy.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(writer != INVALID_HANDLE_VALUE, "the copy can be written");
        absent(copy, fake_build, "could not start", "a program that is being written");
        CloseHandle(writer);
    }
    {
        auto one = settings(copy);
        one.role_build = fake_build;
        Helper helper(one);
        check(refused(helper.translate(program, asked), DiagnosticPhase::stage_compile, DiagnosticReason::invalid_shader) && helper.starts() == 1U, "then it starts");
    }
    std::error_code error;
    std::filesystem::remove(copy, error);
    check(!GetEnvironmentVariableW(helper::role_variable, nullptr, 0), "the sign is only in the child's environment");
}
// Starts that the system does not let go: they never pile up, whoever gives them up, and leave nothing behind when they come back.
void starts_that_hang(const std::filesystem::path& program_path) {
    using Outcome = helper::ChildStart::Outcome;
    mode(L"answers");
    const auto copy = std::filesystem::temp_directory_path() / ("eawr-held-" + std::to_string(GetCurrentProcessId()) + ".exe");
    HeldProgram held(program_path, copy);
    check(held.held(), "the program can be held");
    const auto none_under_way = [] {
        for (int tries = 0; tries < 400 && helper::starts_under_way() != 0; ++tries) std::this_thread::sleep_for(std::chrono::milliseconds(25));
        return helper::starts_under_way() == 0;
    };
    const auto start = [&](const std::filesystem::path& file, const std::chrono::milliseconds limit, const std::atomic<bool>* cancelled) {
        helper::Child child;
        const helper::ChildPlan plan{.program = file.wstring(), .role_build = fake_build, .role = helper::role_shader, .argument = L"C:\\none",
            .shared_bytes = sizeof(helper::Exchange) + helper::capacity, .memory_bytes = std::size_t{128U} * 1024U * 1024U, .head = {}, .body = {}};
        const auto outcome = helper::start_child(plan, limit, cancelled, child).outcome;
        check((outcome == Outcome::started) == static_cast<bool>(child.process), "a child only with a start");
        return outcome;
    };
    const std::atomic<bool> already{true};
    check(start(copy, std::chrono::seconds(20), &already) == Outcome::cancelled && helper::starts_under_way() == 0, "who is cancelled starts nothing");
    {
        std::atomic<bool> cancelled{false};
        std::thread later([&] { std::this_thread::sleep_for(std::chrono::milliseconds(200)); cancelled = true; });
        const auto outcome = start(copy, std::chrono::seconds(20), &cancelled);
        later.join();
        check(outcome == Outcome::cancelled && helper::starts_under_way() == 1, "a cancel during the start leaves one");
    }
    check(start(program_path, std::chrono::seconds(20), nullptr) == Outcome::started && helper::starts_under_way() == 1, "another start still finds a place");
    check(start(copy, std::chrono::milliseconds(200), nullptr) == Outcome::timed_out && helper::starts_under_way() == 2, "a second one that hangs");
    for (int more = 0; more < 5; ++more) {
        const auto begin = Clock::now();
        check(start(copy, std::chrono::seconds(20), nullptr) == Outcome::busy && start(program_path, std::chrono::seconds(20), nullptr) == Outcome::busy
            && helper::starts_under_way() == 2 && Clock::now() - begin < std::chrono::seconds(4), "no third one, and it is known at once");
    }
    {
        Helper asked(settings(program_path));
        const auto bytes = vertex();
        check(refused(asked.translate(eawr::assets::read_shader_program(bytes).value(), asked_for(options())), DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable)
            && asked.take_note().find("still holds earlier starts") != std::string::npos, "the log says why");
    }
    held.release();
    check(none_under_way(), "both come back and free their places");
    check(start(copy, std::chrono::seconds(20), nullptr) == Outcome::started, "then it starts again");
    std::error_code error;
    for (int tries = 0; tries < 100 && !std::filesystem::remove(copy, error); ++tries) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check(!std::filesystem::exists(copy, error), "no late helper keeps the program open");
}
// The libraries of the one child this process has, by file name.
std::string child_libraries() {
    DWORD child{};
    const auto processes = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    check(processes != INVALID_HANDLE_VALUE, "the processes can be listed");
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(processes, &entry); more; more = Process32NextW(processes, &entry))
        if (entry.th32ParentProcessID == GetCurrentProcessId()) child = entry.th32ProcessID;
    CloseHandle(processes);
    check(child != 0U, "the helper is running");
    HANDLE modules = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < 20 && modules == INVALID_HANDLE_VALUE; ++tries) {
        modules = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, child);
        if (modules == INVALID_HANDLE_VALUE) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    check(modules != INVALID_HANDLE_VALUE, "its libraries can be listed");
    std::string names;
    MODULEENTRY32W module{};
    module.dwSize = sizeof(module);
    for (BOOL more = Module32FirstW(modules, &module); more; more = Module32NextW(modules, &module)) {
        for (const auto* letter = module.szModule; *letter; ++letter)
            names += static_cast<char>(*letter >= L'A' && *letter <= L'Z' ? *letter - L'A' + L'a' : *letter);
        names += ' ';
    }
    CloseHandle(modules);
    return names;
}
std::wstring test_package() {
    std::wstring package(32768, L'\0');
    package.resize(GetEnvironmentVariableW(L"EAWR_SHADER_RUNTIME_TEST_PACKAGE", package.data(), static_cast<DWORD>(package.size())));
    return package;
}
// An update can leave a helper beside the libraries of another version: it refuses them and translates nothing.
int other_package(const std::filesystem::path& program_path) {
    const auto package = test_package();
    if (package.empty()) { std::cout << "optional shader package absent\n"; return 77; }
    const auto bytes = vertex();
    const auto program = eawr::assets::read_shader_program(bytes).value();
    Helper helper(settings(program_path, package));
    const auto refusal = helper.translate(program, asked_for(options()));
    check(!refusal.artifact && !refusal.diagnostics.empty()
              && refusal.diagnostics[0].reason == DiagnosticReason::dependency_integrity && helper.starts() == 1U && !helper.take_failure(),
        "a helper refuses the libraries of another version");
    return 0;
}
// The system files a library loads at its start, as its own table names them. Nothing of it runs.
std::string loaded_at_start(const std::filesystem::path& file) {
    const auto image = LoadLibraryExW(file.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    check(image != nullptr, "the table of " + file.filename().string() + " is read");
    const auto* base = reinterpret_cast<const std::byte*>(image);
    const auto* head = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    check(head->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress == 0U, "nothing is loaded later by the table");
    std::string names;
    const auto table = head->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (table) for (const auto* row = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + table); row->Name; ++row) {
        std::string name = reinterpret_cast<const char*>(base + row->Name);
        for (auto& letter : name) if (letter >= 'A' && letter <= 'Z') letter = static_cast<char>(letter - 'A' + 'a');
        if (names.find(name) == std::string::npos) names += name + " ";
    }
    FreeLibrary(image);
    return names;
}
int real(const std::filesystem::path& program_path) {
    const auto package = test_package();
    if (package.empty()) { std::cout << "optional shader package absent\n"; return 77; }
    const auto bytes = vertex();
    const auto program = eawr::assets::read_shader_program(bytes).value();
    // A new Windows has these two; a compiler's own runtime would be missing there. The helper built for this test has that runtime,
    // the one players get does not, so only the libraries are looked at here.
    for (const auto& file : {std::filesystem::path(package) / "libvkd3d-shader-1.dll", std::filesystem::path(package) / "libspirv-cross-c-shared.dll"}) {
        const auto names = loaded_at_start(file);
        check(names == "kernel32.dll " || names == "kernel32.dll msvcrt.dll ", file.filename().string() + " needs only what every Windows has: " + names);
    }
    std::vector<std::byte> outside;
    {
        Runtime runtime;
        check(runtime.verify(package) == Status::verified && !runtime.verified_lock_sha256().empty(), "the package is verified: " + runtime.diagnostic());
        check(!runtime.public_export(Backend::vkd3d, "vkd3d_shader_compile"), "a verified package has no functions");
        const auto client = std::make_shared<Helper>(HelperSettings{.program = program_path.wstring(), .package = package, .role_build = role_build});
        CompilerSession session(std::move(runtime), client);
        check(compiler_identity(session).has_value() && client->starts() == 0U, "the identity needs no helper");
        check(!prepare_stage(session, program, options()).request, "a scan needs the libraries");
        const auto begin = Clock::now();
        const auto first = translate_stage(session, program, options());
        const auto middle = Clock::now();
        check(first.artifact.has_value(), "the helper translates: " + client->take_note());
        const auto second = translate_stage(session, program, options());
        const auto end = Clock::now();
        check(second.artifact && client->starts() == 1U, "one helper translates both");
        if (!role_build.empty()) {
            const auto names = child_libraries();
            std::cout << "libraries of the role: " << names << '\n';
            check(names.find("libvkd3d-shader-1.dll") != std::string::npos, "the translator runs in the child");
            for (const auto* window : {"user32.dll", "shell32.dll", "ole32.dll", "combase.dll", "comctl32.dll", "gdi32.dll", "advapi32.dll"})
                check(names.find(window) == std::string::npos, std::string("the role does not load ") + window);
        }
        outside = *encode_stage_result(*first.artifact).bytes;
        check(encode_stage_result(*second.artifact).bytes == outside, "the same stage gives the same bytes");
        const auto ms = [](const auto time) { return std::chrono::duration_cast<std::chrono::milliseconds>(time).count(); };
        std::cout << "helper first_ms=" << ms(middle - begin) << " next_ms=" << ms(end - middle) << '\n';
        for (const auto* name : {L"libvkd3d-shader-1.dll", L"libspirv-cross-c-shared.dll"})
            check(!GetModuleHandleW(name), "no translator library is in this process");
    }
    Runtime runtime;
    check(runtime.open(package) == Status::ready, "the package opens here too");
    CompilerSession session(std::move(runtime));
    const auto inside = translate_stage(session, program, options());
    check(inside.artifact && encode_stage_result(*inside.artifact).bytes == outside, "the helper's result is the result this process would make");
    Helper wrong(settings(program_path, std::filesystem::path(package) / "licenses"));
    const auto refusal = wrong.translate(program, asked_for(options()));
    check(!refusal.artifact && refusal.diagnostics[0].reason == DiagnosticReason::dependency_integrity && !wrong.take_failure(),
        "the helper checks the package itself");
    return 0;
}
#endif
} // namespace
int main(int argc, char** argv) {
    try {
        const std::string_view what = argc > 1 ? argv[1] : "";
#ifdef _WIN32
        if (what == "--fake" && argc == 3) { misbehaving(argv[2]); std::cout << "a misbehaving helper leaves the game running\n"; return 0; }
        if (what == "--fake-role" && argc == 3) {
            role_build = fake_build;
            misbehaving(argv[2]);
            other_program(argv[2]);
            starts_that_hang(argv[2]);
            std::cout << "a program in its helper role is held to the same\n";
            return 0;
        }
        if (what == "--package-env" && argc == 3) return real(argv[2]);
        if (what == "--package-role" && argc == 3) {
            // Both come from the same commit, so the launcher has to hold the identity that the game asks for. This needs no package.
            role_build = std::string(eawr::core::build_identity());
            std::ifstream file(argv[2], std::ios::binary);
            const std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            check(helper::offers_role(std::as_bytes(std::span(bytes)), role_build), "EAWR.exe offers the role for " + role_build);
            return real(argv[2]);
        }
        if (what == "--other-package" && argc == 3) return other_package(argv[2]);
#endif
        check(what.empty(), "unknown arguments");
        byte_forms();
        launch_wait_forms();
        retry_forms();
        std::cout << "the byte forms of the helper pass\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
