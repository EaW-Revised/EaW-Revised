#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace eawr::launcher {

// When the native watchdog may raise its Force close prompt. A busy manager (a big load notes block, a slow
// disk) recovers by itself within seconds. The prompt waits for a hang that lasts (consecutive failed probes),
// so a short stall never alarms the player.
inline constexpr std::uint64_t kHungPromptAfterMs = 15000;
// The watchdog samples about once per second. A longer gap means this loop itself did not run (sleep, a
// suspended launcher), so earlier observations say nothing about the time in between.
inline constexpr std::uint64_t kHungSampleGapMs = 5000;

struct HangTracker {
    bool hung = false;           // The last sample was hung.
    std::uint64_t since_ms = 0;  // When the current continuous hang was first seen.
    std::uint64_t last_ms = 0;   // The last sample time.
};

// A launcher that is still hung this long after the prompt came up is ended without asking: it is only the mod
// manager (a running game is a separate job and is not touched), the player may be away from the screen, and the
// frozen window can otherwise sit there for hours (a GPU reset left it waiting on the graphics driver for good).
inline constexpr std::uint64_t kHungAutoEndAfterPromptMs = 60000;

struct HangVerdict {
    bool hung = false;           // The last probe of the window timed out.
    std::uint64_t hung_ms = 0;   // How long it has been continuously hung as observed (0 when responding).
    bool prompt = false;         // Show the Force close prompt.
    bool auto_end = false;       // End the hung launcher now: still hung kHungAutoEndAfterPromptMs after the prompt.
};

// How the prompt window comes up. While a game runs it must never take the focus away from it (a fullscreen game
// would be minimised or lose its input): the window then only shows and flashes its taskbar button. With no game
// it is activated so the player sees it at once.
enum class PromptShow { activate, flash_only };
[[nodiscard]] constexpr PromptShow choose_prompt_show(bool game_running) {
    return game_running ? PromptShow::flash_only : PromptShow::activate;
}

// How long one probe waits for the window to answer a no-op message before the probe counts as failed.
inline constexpr std::uint64_t kProbeTimeoutMs = 2000;

// What one probe of one window found. Only a real timeout says the window is not answering: Windows' own
// "not responding" flag is never consulted, because an idle Godot window (which peeks its queue with filtered
// ranges) is flagged by it within seconds while it answers messages in milliseconds.
enum class ProbeResult {
    answered,    // The window handled the message.
    timeout,     // The message was not handled within kProbeTimeoutMs.
    window_gone, // The window closed or cannot be probed (destroyed, access denied): says nothing about a hang.
};

struct ProbeSummary {
    bool hung = false;           // At least one probed window timed out.
    std::size_t hung_index = 0;  // Which window (index into the probed list) timed out first.
    bool answered = false;       // No window timed out and at least one actually answered (zero windows, or only
                                 // closed ones, is not an answer).
};

// Pure: probe each window in order with `probe(handle)` and stop at the first one that times out.
template <typename Handle, typename Probe>
[[nodiscard]] ProbeSummary first_unanswered(const std::vector<Handle>& windows, Probe&& probe) {
    bool any_answer = false;
    for (std::size_t index = 0; index < windows.size(); ++index) {
        const ProbeResult result = probe(windows[index]);
        if (result == ProbeResult::timeout) return {true, index, false};
        if (result == ProbeResult::answered) any_answer = true;
    }
    return {false, 0, any_answer};
}

// Pure: feed one sample (`hung_now` from the probe, `now_ms` from a monotonic clock) and get the verdict.
// The prompt shows once the hang has lasted `prompt_after_ms`, and goes away the moment the window responds.
[[nodiscard]] inline HangVerdict observe_hang(HangTracker& tracker, bool hung_now, std::uint64_t now_ms,
                                              std::uint64_t prompt_after_ms = kHungPromptAfterMs,
                                              std::uint64_t auto_end_after_prompt_ms = kHungAutoEndAfterPromptMs) {
    const bool gap = tracker.last_ms != 0 && now_ms > tracker.last_ms && now_ms - tracker.last_ms > kHungSampleGapMs;
    tracker.last_ms = now_ms;
    if (!hung_now) {
        tracker.hung = false;
        return {};
    }
    if (!tracker.hung || gap) {
        tracker.hung = true;
        tracker.since_ms = now_ms;
    }
    const std::uint64_t duration = now_ms > tracker.since_ms ? now_ms - tracker.since_ms : 0;
    return {true, duration, duration >= prompt_after_ms, duration >= prompt_after_ms + auto_end_after_prompt_ms};
}

// What the last probes said about how fast the window answers, written into watchdog.json each sample so a
// report can tell a real stall (a long probe, a growing time since the last answer) from a false "not
// responding" flag (probes answered in milliseconds).
struct ProbeTiming {
    bool probed = false;                 // At least one probe has finished.
    std::uint64_t last_probe_ms = 0;     // How long the last finished probe took (the timeout length when it timed out).
    std::uint64_t last_answer_at_ms = 0; // When a probe last got an answer (monotonic clock); 0 when none yet.
};

// Pure: record one finished probe (`latency_ms`, `answered`, `now_ms` from a monotonic clock).
inline void note_probe(ProbeTiming& timing, bool answered, std::uint64_t latency_ms, std::uint64_t now_ms) {
    timing.probed = true;
    timing.last_probe_ms = latency_ms;
    if (answered) timing.last_answer_at_ms = now_ms;
}

// Pure: time since a probe last got an answer, 0 when none has yet (nothing to measure from).
[[nodiscard]] inline std::uint64_t since_answer_ms(const ProbeTiming& timing, std::uint64_t now_ms) {
    return timing.last_answer_at_ms != 0 && now_ms > timing.last_answer_at_ms ? now_ms - timing.last_answer_at_ms : 0;
}

// --- waits: events first, timers only as a floor ---------------------------------------------------
// The wrapper sleeps on handles (child process, folder change, stop, session close) instead of waking on a fixed
// short timer. These constants are the longest it may sleep without an event.

// The hung-window sample and the watchdog.json refresh.
inline constexpr std::uint64_t kSampleIntervalMs = 1000;
// While the window answers, one sample every two seconds is enough (the prompt needs a hang that lasts
// kHungPromptAfterMs, and a gap above kHungSampleGapMs resets the tracker); a suspect window is sampled every second.
inline constexpr std::uint64_t kIdleSampleIntervalMs = 2000;
static_assert(kIdleSampleIntervalMs < kHungSampleGapMs, "the idle cadence must stay inside the hang tracker's gap limit");
[[nodiscard]] constexpr std::uint64_t sample_interval_ms(bool suspect) {
    return suspect ? kSampleIntervalMs : kIdleSampleIntervalMs;
}
// With no folder notification (it could not be created) the watchdog falls back to polling the request file this often.
inline constexpr std::uint64_t kRequestPollFallbackMs = 100;
// A manager-poll wake with no event: a safety net only (a launch request normally arrives as a folder change).
inline constexpr std::uint64_t kManagerSafetyPollMs = 5000;
// A child with no poll (a running game) is waited for on its handle; the session-close event wakes the wait.
inline constexpr std::uint64_t kChildSafetyWaitMs = 10000;

// Pure: how long until something is due at `last_ms + interval_ms` (0 when it is due now, never negative).
[[nodiscard]] constexpr std::uint64_t ms_until_due(std::uint64_t now_ms, std::uint64_t last_ms, std::uint64_t interval_ms) {
    if (now_ms < last_ms) return interval_ms; // The clock went backwards: wait one interval, never spin or stall.
    const std::uint64_t elapsed = now_ms - last_ms;
    return elapsed >= interval_ms ? 0 : interval_ms - elapsed;
}

// Pure: the watchdog thread's sleep. It wakes for the next sample, and for a request-file poll only when it has no
// folder notification to wake it. `have_notification`: the folder watch exists.
[[nodiscard]] constexpr std::uint64_t watchdog_wait_ms(std::uint64_t now_ms, std::uint64_t last_sample_ms, bool have_notification,
                                                       std::uint64_t interval_ms = kSampleIntervalMs) {
    const std::uint64_t until_sample = ms_until_due(now_ms, last_sample_ms, interval_ms);
    return have_notification || until_sample < kRequestPollFallbackMs ? until_sample : kRequestPollFallbackMs;
}

// watchdog.json is rewritten only when what a reader acts on changed (the hung / prompt / auto_end flags, who ended
// the launcher, the hung process), while the window is hung (its timings move every sample), and as a slow heartbeat
// so the probe timings stay fresh for a report. Each rewrite is a file create + rename (and, with a folder watch, a
// wake-up), which dominated an idle wrapper's CPU (#8659).
inline constexpr std::uint64_t kStatusHeartbeatMs = 10000;

struct StatusSignature {
    bool hung = false;
    bool prompt = false;
    bool auto_end = false;
    char ended = 0;   // First letter of how the launcher was last ended ("force" / "auto"), 0 for none.
    std::uint32_t pid = 0;
    friend constexpr bool operator==(const StatusSignature&, const StatusSignature&) = default;
};

// Pure: should this sample rewrite watchdog.json? `last_write_ms` 0 = never written.
[[nodiscard]] constexpr bool should_write_status(const StatusSignature& now_state, const StatusSignature& written,
                                                 std::uint64_t now_ms, std::uint64_t last_write_ms) {
    if (last_write_ms == 0) return true;
    if (now_state.hung || written.hung) return true; // Timings move each sample while it is hung.
    if (!(now_state == written)) return true;
    return now_ms >= last_write_ms && now_ms - last_write_ms >= kStatusHeartbeatMs;
}

// A folder notification is re-armed after every wake-up. If that fails (the folder is gone or the handle is bad) the
// handle stays signalled and a loop waiting on it would spin, so the watch is dropped and the old timer poll takes over.
enum class WatchOutcome { keep_watching, fall_back_to_poll };
[[nodiscard]] constexpr WatchOutcome watch_after_rearm(bool rearm_succeeded) {
    return rearm_succeeded ? WatchOutcome::keep_watching : WatchOutcome::fall_back_to_poll;
}

// Pure: how long the launch loop sleeps on the child's handle. A manager (has a poll) wakes on a folder change and
// otherwise only on the safety interval; a game has no poll and sleeps until its handle or the session-close event.
[[nodiscard]] constexpr std::uint64_t child_wait_ms(bool has_poll, bool have_request_notification) {
    if (!has_poll) return kChildSafetyWaitMs;
    return have_request_notification ? kManagerSafetyPollMs : 100;
}

} // namespace eawr::launcher
