#include "eawr/presentation/shader_helper.hpp"
#include "child_start.hpp"
#include "helper_protocol.hpp"
#include "internal.hpp"
#include "launch_wait.hpp"
#include "role_switch.hpp"

#include <string>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <vector>
#endif

namespace eawr::presentation::shader_runtime {
namespace {
StageResult refused(const DiagnosticPhase phase, const DiagnosticReason reason, const char* detail) {
    return {{}, {{phase, reason, Severity::error, std::nullopt, detail}}};
}
} // namespace
#ifdef _WIN32
struct Helper::Impl {
    explicit Impl(HelperSettings values) : settings(std::move(values)) {}
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    [[nodiscard]] bool running() const noexcept { return child.running(); }

    enum class Wait { answered, ended, timeout, cancelled };

    Wait wait(const std::atomic<bool>* cancelled) const {
        const std::array<HANDLE, 2> handles{child.response.get(), child.process.get()};
        const auto deadline = std::chrono::steady_clock::now() + settings.time_limit;
        for (;;) {
            const auto result = WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, 25);
            if (result == WAIT_OBJECT_0) return Wait::answered;
            if (result != WAIT_TIMEOUT) return Wait::ended;
            if (cancelled && cancelled->load()) return Wait::cancelled;
            if (std::chrono::steady_clock::now() >= deadline) return Wait::timeout;
        }
    }
    // The head as it is now, read once.
    [[nodiscard]] helper::Exchange head() const {
        helper::Exchange copy;
        std::memcpy(&copy, child.shared, sizeof(copy));
        return copy;
    }
    // One start of the helper, waited for only up to `limit` (child_start.hpp). A note records how long it took either way.
    using Start = detail::StartOutcome;
    Start launch(const std::atomic<bool>* cancelled, const std::chrono::milliseconds limit) {
        helper::Exchange first;
        first.capacity = helper::capacity;
        helper::ChildPlan plan{.program = settings.program, .role_build = settings.role_build, .role = helper::role_shader,
            .argument = settings.package, .shared_bytes = sizeof(first) + helper::capacity, .memory_bytes = settings.memory_bytes, .head = {}, .body = {}};
        plan.head.resize(sizeof(first));
        std::memcpy(plan.head.data(), &first, sizeof(first));
        const auto start = helper::start_child(plan, limit, cancelled, child);
        const auto took = milliseconds(start.took);
        using Outcome = helper::ChildStart::Outcome;
        switch (start.outcome) {
        case Outcome::started: break;
        case Outcome::no_module:
            note = "the translator's helper program could not start (pin, Windows error " + std::to_string(start.code) + ")";
            return Start::failed;
        case Outcome::no_thread:
            note = "the translator's helper program could not start (thread)";
            return Start::failed;
        case Outcome::cancelled:
            note = "the translator's helper program was still starting when it was cancelled, after " + took + " ms";
            return Start::cancelled;
        case Outcome::timed_out:
            note = "the translator's helper program did not start within " + took + " ms";
            return Start::timed_out;
        case Outcome::busy:
            note = "the translator's helper program was not started, because Windows still holds earlier starts";
            return Start::failed;
        case Outcome::missing:
            note = "the translator's helper program is missing, checked in " + took + " ms";
            return Start::failed;
        case Outcome::other_build:
            note = "the launcher program EAWR.exe belongs to another version of the game, so it was not started as the translator's helper";
            return Start::failed;
        case Outcome::failed:
            note = std::string("the translator's helper program could not start (") + start.step
                 + ", Windows error " + std::to_string(start.code) + ") after " + took + " ms";
            return Start::failed;
        }
        last_start_ = start.took;
        note.clear(); // a stale note from an earlier timed-out try must not outlive a start that came back
        ++starts;
        effects = 0;
        return Start::ok;
    }
    // One start under a short limit first, then one more under the REST of the one deadline (not a fresh
    // budget: if the first wait resumed late, the second gets only what is left, so both together never run
    // past the time limit). If the block that holds process creation clears in a moment, the owner gets real
    // translation instead of our own shaders. Only a timed-out start is retried, and only if it was not
    // cancelled in between. start_tries_ and start_waited_ keep how many starts and how long in all, so a
    // success after a retry is logged as a success with its true wait, never as a failure.
    Start launch_with_retry(const std::atomic<bool>* cancelled) {
        return detail::start_with_retry([this, cancelled](const std::chrono::milliseconds limit) { return launch(cancelled, limit); },
            settings.time_limit, cancelled, note, start_tries_, start_waited_);
    }
    static std::string milliseconds(const std::chrono::steady_clock::duration value) {
        return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(value).count());
    }
    // Starts the helper when none runs. The first wait is for the package it verifies and loads.
    std::optional<StageResult> ensure(const std::atomic<bool>* cancelled) {
        constexpr auto package = DiagnosticPhase::package_load;
        if (absent) return refused(package, DiagnosticReason::dependency_unavailable, "the translator's helper program is not available");
        // It may have ended while nothing was asked of it; that is no effect's fault.
        if (child.process && !child.running()) child.stop();
        if (child.process) return {};
        if (const auto start = launch_with_retry(cancelled); start != Start::ok) {
            // A start the player cancelled is no fault of the helper's, so it may still start later.
            if (start == Start::cancelled) return refused(package, DiagnosticReason::cancelled, "shader operation cancelled");
            absent = true;
            return refused(package, DiagnosticReason::dependency_unavailable, "the translator's helper program is not available");
        }
        const auto handshake_begin = std::chrono::steady_clock::now();
        const auto result = wait(cancelled);
        const auto handshake = std::chrono::steady_clock::now() - handshake_begin;
        const auto first = result == Wait::answered ? head() : helper::Exchange{};
        if (first.status == static_cast<std::uint32_t>(helper::Status::ready) && helper::same_versions(first)) {
            got_ready = true;
            // The third of the three starts the log tells apart: the start came back and the helper is ready.
            // Both parts separately: how long the process took to spawn, and how long until it said ready. If
            // it took a retry, say so with the total wait, so a success is never read as a failure.
            note = "the translator's helper program started in " + milliseconds(last_start_) + " ms"
                 + (start_tries_ > 1 ? " on try " + std::to_string(start_tries_) + " (" + milliseconds(start_waited_) + " ms in all)" : "")
                 + ", ready after " + milliseconds(handshake) + " ms";
            return {};
        }
        const auto status = first.status;
        child.stop();
        if (result == Wait::cancelled) return refused(package, DiagnosticReason::cancelled, "shader operation cancelled");
        absent = true;
        if (status == static_cast<std::uint32_t>(helper::Status::package_refused)) {
            note = "the translator's helper program refused the translator package";
            return refused(package, DiagnosticReason::dependency_integrity, "the translator's helper program refused the package");
        }
        if (status == static_cast<std::uint32_t>(helper::Status::ready)) {
            note = "the translator's helper program belongs to another version of the game";
            return refused(package, DiagnosticReason::dependency_abi, "the translator's helper program has another version");
        }
        // The second of the three cases: the start came back (in last_start_ ms), but the helper never said ready.
        note = result == Wait::timeout
            ? "the translator's helper program started in " + milliseconds(last_start_) + " ms but was not ready within " + milliseconds(handshake) + " ms"
            : "the translator's helper program started in " + milliseconds(last_start_) + " ms, then ended after " + milliseconds(handshake) + " ms before it was ready";
        return refused(package, DiagnosticReason::dependency_unavailable, "the translator's helper program is not available");
    }
    // The request in the shared memory ended badly. Only a request the helper has begun to read is to blame for it, and never for
    // the time it took: a computer that stands still looks the same (SHP-06).
    StageResult fail(const char* what, const bool by_time = false) {
        const bool taken = child.shared && head().status != static_cast<std::uint32_t>(helper::Status::waiting);
        child.stop();
        failure = taken && !by_time;
        note = std::string("the translator's helper program ") + what;
        if (++in_a_row >= settings.failures_in_a_row) {
            absent = true;
            note += "; it is not started again in this load";
        }
        if (!taken) return refused(DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable, "the translator's helper program is not available");
        return refused(DiagnosticPhase::stage_compile, DiagnosticReason::translator_stopped, "the translator's helper program stopped");
    }

    HelperSettings settings;
    helper::Child child;
    std::string note, layer;
    std::chrono::steady_clock::duration last_start_{}; // how long the start that came back took to spawn
    std::chrono::steady_clock::duration start_waited_{}; // total wall time across the tries until it came back
    std::size_t start_tries_{}; // how many starts it took
    std::size_t starts{}, effects{}, in_a_row{};
    std::atomic<bool> busy{};
    bool absent{}, failure{}, got_ready{};
};

StageResult Helper::translate(const assets::EffectProgram& program, const PreparedStageRequest& asked, const std::atomic<bool>* cancelled) {
    auto& state = *impl_;
    struct Busy { std::atomic<bool>& flag; explicit Busy(std::atomic<bool>& value) : flag(value) { flag = true; } ~Busy() { flag = false; } };
    const Busy busy(state.busy);
    if (cancelled && cancelled->load()) return refused(DiagnosticPhase::stage_input, DiagnosticReason::cancelled, "shader operation cancelled");
    const auto request = helper::encode_request(program, asked);
    if (request.size() > helper::capacity) return refused(DiagnosticPhase::stage_input, DiagnosticReason::budget_exceeded, "stage input budget exceeded");
    if (auto problem = state.ensure(cancelled)) return std::move(*problem);

    helper::Exchange head;
    head.capacity = helper::capacity;
    head.request_size = request.size();
    std::memcpy(static_cast<std::byte*>(state.child.shared) + sizeof(head), request.data(), request.size());
    std::memcpy(state.child.shared, &head, sizeof(head));
    if (!SetEvent(state.child.request.get())) return state.fail("could not be asked");
    switch (state.wait(cancelled)) {
    case Impl::Wait::answered: break;
    case Impl::Wait::ended: return state.fail("ended while it translated");
    case Impl::Wait::timeout: return state.fail("ran over the time limit", true);
    case Impl::Wait::cancelled:
        state.child.stop(); // it still works on the stage; the next one gets a new helper
        return refused(DiagnosticPhase::stage_compile, DiagnosticReason::cancelled, "shader operation cancelled");
    }
    const auto answer = state.head();
    if (answer.status != static_cast<std::uint32_t>(helper::Status::answered) || !helper::same_versions(answer) || answer.answer_size > helper::capacity)
        return state.fail("gave an answer that is not valid");
    // A copy of our own first: the helper could change the shared memory while we check it.
    const auto* begin = static_cast<const std::byte*>(state.child.shared) + sizeof(head);
    const std::vector<std::byte> bytes(begin, begin + static_cast<std::size_t>(answer.answer_size));
    auto result = helper::decode_answer(bytes, asked);
    if (!result) return state.fail("gave an answer that is not valid");
    if (result->artifact) state.in_a_row = 0; // a refusal says nothing about whether the helper works
    return std::move(*result);
}
void Helper::next_effect(const std::string_view layer) {
    auto& state = *impl_;
    const auto limit = state.settings.effects_per_helper;
    if (state.child.process && (layer != state.layer || (limit != 0U && ++state.effects >= limit))) state.child.stop();
    state.layer = layer;
}
#else
struct Helper::Impl {
    explicit Impl(HelperSettings values) : settings(std::move(values)) {}
    HelperSettings settings;
    std::string note;
    std::size_t starts{};
    std::atomic<bool> busy{};
    bool absent{true}, failure{}, got_ready{};
    [[nodiscard]] bool running() const noexcept { return false; }
};
StageResult Helper::translate(const assets::EffectProgram&, const PreparedStageRequest&, const std::atomic<bool>*) {
    return refused(DiagnosticPhase::package_load, DiagnosticReason::dependency_unavailable, "the translator's helper program is for Windows only");
}
void Helper::next_effect(std::string_view) {}
#endif

Helper::Helper(HelperSettings settings) : impl_(std::make_unique<Impl>(std::move(settings))) {}
Helper::~Helper() = default;
bool Helper::take_failure() noexcept { return std::exchange(impl_->failure, false); }
std::string Helper::take_note() { return std::exchange(impl_->note, {}); }
std::size_t Helper::starts() const noexcept { return impl_->starts; }
bool Helper::running() const noexcept { return impl_->running(); }
bool Helper::busy() const noexcept { return impl_->busy.load(); }
bool Helper::cannot_run() const noexcept { return impl_->absent && !impl_->got_ready; }
} // namespace eawr::presentation::shader_runtime
