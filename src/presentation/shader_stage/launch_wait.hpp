#pragma once
#include <atomic>
#include <chrono>
#include <cstddef>
#include <string>
#include <thread>
#include <utility>

namespace eawr::presentation::shader_runtime::detail {

// The outcome of one helper start, or of the two tries together.
enum class StartOutcome { ok, timed_out, cancelled, failed };

// Runs one start under a short limit, and if that start ran over its limit (and was not cancelled), one more
// under the REST of the one deadline, so the two tries together never exceed `full`. `launch_one(limit)` does
// a single start and owns its own note through the captures it holds (setting it on failure, clearing it when
// a start is adopted). This function adds only what spans the two tries: a Skip seen between them is a cancel,
// not a timeout, and it must not leave the first try's note; it also records the try count and the total wait.
template <class LaunchOne, class Clock = std::chrono::steady_clock>
StartOutcome start_with_retry(LaunchOne&& launch_one, const std::chrono::milliseconds full,
                              const std::atomic<bool>* const cancelled, std::string& note,
                              std::size_t& tries, typename Clock::duration& waited,
                              const std::chrono::milliseconds short_first = std::chrono::milliseconds(5000)) {
    const auto begin = Clock::now();
    const auto deadline = begin + full;
    const auto first = full < short_first ? full : short_first;
    tries = 1;
    auto outcome = launch_one(first);
    if (outcome == StartOutcome::timed_out) {
        if (cancelled != nullptr && cancelled->load()) {
            note = "the translator's helper program was still starting when it was cancelled between tries";
            return StartOutcome::cancelled;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        if (remaining.count() > 0) {
            tries = 2;
            outcome = launch_one(remaining);
        }
    }
    if (outcome == StartOutcome::ok) waited = Clock::now() - begin;
    return outcome;
}
// Waits for `done` to be set, but no longer than `limit`, and gives up at once if `cancelled`
// turns true. Returns whether `done` was set in time, and writes how long it waited into `took`.
// The helper start uses this so the game thread never stands in CreateProcessAsUserW, which the
// system may hold for a while: a start that has not come back is left to finish on its own thread
// while this returns, so a Skip or a close never waits without a limit.
inline bool await_start(const std::atomic<bool>& done, const std::chrono::milliseconds limit,
                        const std::atomic<bool>* const cancelled, std::chrono::steady_clock::duration& took) {
    const auto begin = std::chrono::steady_clock::now();
    const auto deadline = begin + limit;
    for (;;) {
        if (done.load(std::memory_order_acquire)) { took = std::chrono::steady_clock::now() - begin; return true; }
        if ((cancelled != nullptr && cancelled->load()) || std::chrono::steady_clock::now() >= deadline) {
            took = std::chrono::steady_clock::now() - begin;
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
}
} // namespace eawr::presentation::shader_runtime::detail
