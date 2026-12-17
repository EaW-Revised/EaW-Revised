#pragma once

#include "eawr/campaign/conflict_policy.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace eawr::campaign {

// WGM-211/212: shared tiered closest-planet selection for both battle return paths.
[[nodiscard]] core::Result<sim::galactic::PlanetId> retreat_destination(
    const sim::galactic::GalacticSnapshot&, sim::galactic::PlanetId, sim::galactic::PlayerId, bool surface);

// WGM-58: whether `player` still holds a fleet at the planet once the battle's losses leave the galaxy. `destroyed` and
// `despawned` are the return plan's sorted casualty lists, read before they are committed.
[[nodiscard]] inline bool holds_live_fleet(const sim::galactic::GalacticSnapshot& snapshot, const sim::galactic::PlanetId planet,
    const std::optional<sim::galactic::PlayerId> player, const std::span<const sim::EntityId> destroyed,
    const std::span<const sim::EntityId> despawned) {
    if (!player) return false;
    const auto live = [&](const auto& member) {
        return !std::binary_search(destroyed.begin(), destroyed.end(), member.id)
            && !std::binary_search(despawned.begin(), despawned.end(), member.id);
    };
    return std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(), [&](const auto& fleet) {
        return fleet.owner == *player && fleet.orbit == planet && !fleet.motion.transit
            && std::any_of(fleet.members.begin(), fleet.members.end(), live);
    });
}

// Both return paths supply their qualified station level and casualty list;
// transport survival remains qualified by the caller's retained roster.
[[nodiscard]] inline sim::galactic::ControlBattleReturn build_control_battle_return(
    const ConflictRecord& conflict, const BattleResult& result, const ConflictParties& parties,
    std::uint32_t station_level, const bool retreating_fleet, std::vector<sim::EntityId> destroyed = {}) {
    sim::galactic::ControlBattleReturn returned;
    returned.planet = conflict.planet;
    returned.invader = parties.invader;
    returned.defender = parties.defender;
    returned.station_owner = parties.station_owner;
    returned.winner = result.winner;
    returned.land = conflict.layer == BattleLayer::land;
    // WGM-58 / WGM-188 (#9990, #10023): a departing space-side owner of the planet's starbase takes the starbase and the
    // planet's space specials (the yards) with it, at any station level and whether or not the battle placed each as a
    // stand-in. It acts through the owner's fleet (`retreating_fleet`, holds_live_fleet): a side with only its station keeps
    // the yards, and its base follows what the battle returned (a retreat destroys the station, WR-52). An attacker's
    // retreat, or a retreat by a player who does not own the base, clears nothing. A real battle return otherwise never sets it (WGM-57); the auto-resolve return overrides both fields from its own outcome.
    const bool owner_departs = !returned.land && retreating_fleet && result.retreat_player
        && *result.retreat_player == (parties.station_owner ? parties.station_owner : parties.defender);
    returned.station_level = owner_departs ? 0 : station_level;
    returned.clear_space_structures = owner_departs;
    returned.destroyed = std::move(destroyed);
    return returned;
}

} // namespace eawr::campaign
