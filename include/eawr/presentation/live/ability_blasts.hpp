#pragma once

#include "eawr/sim/tactical/snapshot.hpp"

#include <algorithm>
#include <cstdint>

// Which spawned ability objects blew up in one step, for the blast's effect and sound. It reads the published snapshots
// only and never writes sim state.
namespace eawr::presentation::live {

// BA-85, WLAB-26, WLAB-39: `before` is a spawn of the snapshot before `tick`, `after` the snapshot at `tick`. A countdown
// names its tick. A remote bomb has none until the order, which sets it off in the same step, so it went off when it is
// gone from `after` (or marked as spent there). Without `after` nothing is known.
[[nodiscard]] inline bool ability_spawn_blasted(const sim::tactical::AbilitySpawnState& before,
    const sim::tactical::TacticalSnapshot* const after, const std::uint64_t tick) {
    if (before.detonated) return false;
    if (before.kind != sim::tactical::AbilityKind::place_remote_bomb) return before.due + 1 == tick;
    if (after == nullptr) return false;
    const auto spawns = after->ability_spawns(); // in id order
    const auto found = std::lower_bound(spawns.begin(), spawns.end(), before.id,
        [](const auto& spawn, const std::uint64_t id) { return spawn.id < id; });
    return found == spawns.end() || found->id != before.id || found->detonated;
}

} // namespace eawr::presentation::live
