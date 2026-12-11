#pragma once

#include "eawr/campaign/conflict_policy.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace eawr::campaign {

// WGM-211/212: shared tiered closest-planet selection for both battle return paths.
[[nodiscard]] core::Result<sim::galactic::PlanetId> retreat_destination(
    const sim::galactic::GalacticSnapshot&, sim::galactic::PlanetId, sim::galactic::PlayerId, bool surface);

// Both return paths supply their qualified station level and casualty list;
// transport survival remains qualified by the caller's retained roster.
[[nodiscard]] inline sim::galactic::ControlBattleReturn build_control_battle_return(
    const ConflictRecord& conflict, const BattleResult& result, const ConflictParties& parties,
    std::uint32_t station_level, std::vector<sim::EntityId> destroyed = {}) {
    sim::galactic::ControlBattleReturn returned;
    returned.planet = conflict.planet;
    returned.invader = parties.invader;
    returned.defender = parties.defender;
    returned.station_owner = parties.station_owner;
    returned.winner = result.winner;
    returned.land = conflict.layer == BattleLayer::land;
    returned.station_level = station_level;
    // WGM-58 / WGM-188 (#9990): a departing space-side owner takes its starbase and the planet's space specials with it.
    // The retreating owner of the base that ends the return at level 0 leaves no base for the structures it carried (the
    // yards), whether or not the battle placed each as a stand-in; an attacker's retreat, or a base that survives, clears nothing.
    // A real battle return otherwise never sets it (WGM-57); the auto-resolve return overrides this from its own outcome.
    returned.clear_space_structures = !returned.land && result.retreat_player && station_level == 0
        && *result.retreat_player == (parties.station_owner ? parties.station_owner : parties.defender);
    returned.destroyed = std::move(destroyed);
    return returned;
}

} // namespace eawr::campaign
