#pragma once

#include "eawr/sim/tactical/instance.hpp"

#include <cstdint>
#include <string>
#include <string_view>

// AB-51: the live view's log line for an ability that went off, so an "ended too soon" report can be read from a run.
namespace eawr::presentation::godot_backend::ability_end_log {

// Whether the ability's last end is news to a view that has logged up to the snapshot `logged` ticks completed: that
// snapshot holds the ends of ticks 0 to logged - 1. Ends between two frames' snapshots are kept by the status itself.
[[nodiscard]] inline bool fresh(const sim::tactical::AbilityStatus& status, const std::uint64_t logged) noexcept {
    return status.ended.cause != sim::tactical::AbilityEndCause::none && status.ended.tick >= logged;
}

[[nodiscard]] inline std::string line(const sim::EntityId unit, const std::string_view type,
                                      const sim::tactical::AbilityStatus& status) {
    std::string text = "EAWR ability end tick=" + std::to_string(status.ended.tick) + " unit=" + std::to_string(unit);
    if (!type.empty()) text.append(" type=").append(type);
    text.append(" ability=").append(sim::tactical::to_string(status.kind));
    text.append(" cause=").append(sim::tactical::to_string(status.ended.cause));
    text.append(" started=").append(std::to_string(status.started_tick));
    return text;
}

} // namespace eawr::presentation::godot_backend::ability_end_log
