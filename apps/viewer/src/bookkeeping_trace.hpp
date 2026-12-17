#pragma once

#include <array>
#include <cstddef>
#include <iterator>

namespace eawr::presentation::godot_backend::bookkeeping_trace {

// Consecutive main-thread laps inside bookkeeping_ms, before the particle kick.
// The clock is read only when --eawr-perf-trace is enabled.
enum Lap : std::size_t {
    rosters, events, snapshot, fog, visibility, interpolate, bind, compose, wrecks, projectiles, preview, count
};
inline constexpr const char* names[] = {
    "bookkeeping_rosters_ms", "bookkeeping_events_ms", "bookkeeping_snapshot_ms",
    "bookkeeping_fog_ms", "bookkeeping_visibility_ms", "bookkeeping_interpolate_ms",
    "bookkeeping_bind_ms", "bookkeeping_compose_ms", "bookkeeping_wrecks_ms",
    "bookkeeping_projectiles_ms", "bookkeeping_preview_ms"
};
static_assert(std::size(names) == count);
using Laps = std::array<double, count>;

} // namespace eawr::presentation::godot_backend::bookkeeping_trace
