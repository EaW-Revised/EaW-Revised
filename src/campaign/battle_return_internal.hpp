#pragma once

#include "eawr/battle/start.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/campaign/tactical_return.hpp"
#include "../sim/galactic/emptied_transports.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::campaign {

void prune_departed_forces(ConflictRecord&, const sim::galactic::GalacticSnapshot&);
void refresh_battle_forces(ConflictRecord&, const sim::galactic::GalacticSnapshot&, std::vector<ConflictForce>);

// WGM-211/212: shared tiered closest-planet selection for both battle return paths.
[[nodiscard]] core::Result<sim::galactic::PlanetId> retreat_destination(
    const sim::galactic::GalacticSnapshot&, sim::galactic::PlanetId, sim::galactic::PlayerId, bool surface,
    std::optional<sim::galactic::PlayerId> source_orbit = {}, bool base_first = false);
// #7983: who holds the planet's orbit when a surface retreat of `owner` chooses, its lifted transports included: what is `gone` (ascending) no longer counts, nor
// does a station of the player named by `station_lost_by`.
[[nodiscard]] core::Result<sim::galactic::PlayerId> surface_retreat_orbit(const sim::galactic::GalacticSnapshot&,
    sim::galactic::PlanetId, sim::galactic::PlayerId owner, std::span<const sim::EntityId> gone, std::optional<sim::galactic::PlayerId> station_lost_by);
// The same choice before the battle's losses left the galaxy (auto-resolve): a ground base whose last structure is among the
// losses is no base any more.
[[nodiscard]] core::Result<sim::galactic::PlanetId> surface_retreat_destination(const sim::galactic::GalacticSnapshot&,
    sim::galactic::PlanetId, sim::galactic::PlayerId, std::span<const sim::EntityId> destroyed);

// WGM-56: what the galaxy no longer holds after a battle's return, ascending: `destroyed`, `despawned` (both ascending) and the
// transports they leave with nobody aboard. The return's commits remove those too, so a fleet with nothing else is no fleet that can
// still leave.
[[nodiscard]] inline std::vector<sim::EntityId> gone_after_return(const sim::galactic::GalacticSnapshot& snapshot,
    const std::span<const sim::EntityId> destroyed, const std::span<const sim::EntityId> despawned) {
    std::vector<sim::EntityId> removed;
    std::set_union(destroyed.begin(), destroyed.end(), despawned.begin(), despawned.end(), std::back_inserter(removed));
    const auto actors = snapshot.actor_records();
    const auto record = [&](const sim::EntityId id) -> const sim::galactic::CensusObject* {
        const auto at = std::lower_bound(actors.begin(), actors.end(), id, [](const auto& row, const sim::EntityId key) { return row.id < key; });
        return at == actors.end() || at->id != id ? nullptr : &*at;
    };
    const auto emptied = sim::galactic::session_detail::emptied_by_losses(removed, record, record,
        [&](auto&& visit) { for (const auto& row : actors) visit(row); });
    if (emptied.empty()) return removed;
    std::vector<sim::EntityId> gone;
    std::merge(removed.begin(), removed.end(), emptied.begin(), emptied.end(), std::back_inserter(gone));
    return gone;
}

// WGM-58: whether `player` still holds a fleet at the planet once the battle's losses leave the galaxy. `destroyed` and
// `despawned` are the return plan's sorted casualty lists, read before they are committed.
[[nodiscard]] inline bool holds_live_fleet(const sim::galactic::GalacticSnapshot& snapshot, const sim::galactic::PlanetId planet,
    const std::optional<sim::galactic::PlayerId> player, const std::span<const sim::EntityId> destroyed,
    const std::span<const sim::EntityId> despawned) {
    if (!player) return false;
    const auto gone = gone_after_return(snapshot, destroyed, despawned);
    const auto live = [&](const auto& member) { return !std::binary_search(gone.begin(), gone.end(), member.id); };
    return std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(), [&](const auto& fleet) {
        return fleet.owner == *player && fleet.orbit == planet && !fleet.motion.transit
            && std::any_of(fleet.members.begin(), fleet.members.end(), live);
    });
}

// Keep an exact binding when possible, otherwise use the lowest matching campaign ID.
template<class Eligible>
inline sim::galactic::PlayerId campaign_owner(const sim::tactical::Player& side,
    const std::map<sim::galactic::PlayerId, std::string>& names, Eligible eligible) {
    sim::galactic::PlayerId first{};
    for (const auto& [id, name] : names) {
        if (battle::faction_id(name) != side.faction_id || !eligible(id)) continue;
        if (id == side.player_id) return id;
        if (!first) first = id;
    }
    return first;
}

// A battle may hold players the galaxy does not: the battle map makes one for a faction that is no side of the conflict,
// and a story plot's reward can name it (a VICTORY for that faction). The galaxy knows only its own players, so before it
// takes the return each such id becomes the lowest galactic player of the same faction (`names` is every player's faction),
// and a battle-only player's credit ledger is dropped: it has no galactic account. The map numbers its extra players
// after the highest side id, so such an id can equal a galactic player of another faction: a battle player is that
// galactic player only when their factions agree. This is our own id contract.
inline void to_galactic_players(const sim::galactic::GalacticSnapshot& snapshot, const ConflictRecord& conflict,
    const std::map<sim::galactic::PlayerId, std::string>& names, TacticalReturnPlan& plan,
    std::map<sim::galactic::PlayerId, std::string>* controllers = nullptr) {
    if (!snapshot.control()) return;
    const auto& players = snapshot.control()->players;
    const auto galactic = [&](const sim::galactic::PlayerId id) {
        return std::any_of(players.begin(), players.end(), [&](const auto& row) { return row.player == id; });
    };
    const auto side_of = [&](const sim::galactic::PlayerId id) {
        return std::find_if(conflict.tactical.players.begin(), conflict.tactical.players.end(),
            [&](const auto& row) { return row.player_id == id; });
    };
    const auto own = [&](const sim::galactic::PlayerId id) {
        if (!galactic(id)) return false;
        const auto side = side_of(id);
        const auto name = names.find(id);
        return side == conflict.tactical.players.end() || name == names.end()
            || battle::faction_id(name->second) == side->faction_id;
    };
    const auto map = [&](sim::galactic::PlayerId& id) {
        if (!id || own(id)) return id != 0;
        const auto side = side_of(id);
        if (side == conflict.tactical.players.end()) return false;
        const auto owner = campaign_owner(*side, names, galactic);
        if (owner) id = owner;
        return owner != 0;
    };
    if (controllers) {
        // A battle-only faction with no campaign player cannot hand its controller to a namesake id.
        auto battle = std::exchange(*controllers, {});
        for (auto& [side, type] : battle) {
            auto player = side;
            if (map(player)) controllers->insert_or_assign(player, std::move(type));
        }
    }
    auto& result = plan.result;
    map(result.winner);
    if (result.retreat_player) map(*result.retreat_player);
    map(result.superweapon_killer);
    for (auto& row : result.forces) map(row.final_blow_player);
    for (auto& row : result.casualties) map(row.final_blow_player);
    for (auto& row : plan.killers) map(row.killer);
    std::erase_if(result.credits, [&](const auto& row) { return !own(row.player); });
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
    if (!returned.land) returned.station_killer = parties.invader;
    else if (result.retreat_player) returned.surface_retreat = *result.retreat_player;
    // WGM-58 / WGM-188 (#9990, #10023): a departing space-side owner of the planet's starbase takes the starbase and the
    // planet's space specials (the yards) with it, at any station level and whether or not the battle placed each as a
    // stand-in. It acts through the owner's fleet (`retreating_fleet`, holds_live_fleet): a side with only its station keeps
    // the yards, and its base follows what the battle returned (a retreat destroys the station, WR-52). An attacker's
    // retreat, or a retreat by a player who does not own the base, clears nothing. A real battle return otherwise never sets it (WGM-57); the auto-resolve return overrides both fields from its own outcome.
    const bool owner_departs = !returned.land && retreating_fleet && result.retreat_player
        && *result.retreat_player == (parties.station_owner ? parties.station_owner : parties.defender);
    returned.station_level = owner_departs ? 0 : station_level;
    returned.clear_space_structures = owner_departs;
    // WGP-98: only a station the enemy shot down has a killer; one lost by its own side's retreat (WR-52) names nobody. Its
    // disposition cannot tell: a stand-in always reads destroy_after_tactical, alive or dead.
    if (!returned.land && conflict.station && !station_level) {
        const auto station = std::find_if(result.forces.begin(), result.forces.end(), [&](const auto& row) { return row.id == conflict.station; });
        const auto owner = parties.station_owner ? parties.station_owner : parties.defender;
        if (station != result.forces.end() && station->final_blow_player != owner) returned.station_destroyer = station->final_blow_player;
    }
    returned.destroyed = std::move(destroyed);
    return returned;
}

} // namespace eawr::campaign
