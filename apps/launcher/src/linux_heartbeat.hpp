#pragma once

#include "watchdog_policy.hpp"

#include <cstdint>
#include <optional>

namespace eawr::launcher {

// Allow startup to create its window and enter the main loop, then monitor even without a first answer.
inline constexpr std::uint64_t kManagerStartupGraceMs = 30000;
struct LinuxHeartbeat {
    std::optional<std::uint64_t> sequence;
    std::optional<std::uint64_t> started_at_ms;
    std::uint64_t answered_at_ms = 0;
    HangTracker hang;

    HangVerdict sample(std::optional<std::uint64_t> next, std::uint64_t now_ms) {
        if (!started_at_ms) started_at_ms = now_ms;
        if (next && (!sequence || *sequence != *next)) {
            sequence = next;
            answered_at_ms = now_ms;
        }
        const bool timeout = sequence ? now_ms >= answered_at_ms && now_ms - answered_at_ms >= kProbeTimeoutMs
            : now_ms >= *started_at_ms && now_ms - *started_at_ms >= kManagerStartupGraceMs;
        return observe_hang(hang, timeout, now_ms);
    }
};
} // namespace eawr::launcher
