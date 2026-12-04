#include "eawr/campaign/stayout_orders.hpp"

#include <algorithm>

namespace eawr::campaign {
namespace gc = sim::galactic;
namespace {
bool force_names(const ConflictRecord& conflict, const sim::EntityId id) noexcept {
    return std::any_of(conflict.forces.begin(), conflict.forces.end(), [&](const ConflictForce& force) {
        return force.id == id || (force.parent && force.parent == id) || (force.carrier && force.carrier == id);
    });
}
bool fleet_locked(const ConflictRecord& conflict, const gc::Fleet& fleet) noexcept {
    return fleet.orbit == conflict.planet || (fleet.raid_destination && *fleet.raid_destination == conflict.planet)
        || force_names(conflict, fleet.id)
        || std::any_of(fleet.members.begin(), fleet.members.end(), [&](const gc::FleetMember& member) { return force_names(conflict, member.id); });
}
bool path_locked(const ConflictRecord& conflict, const std::vector<gc::PlanetId>& path) noexcept {
    return std::find(path.begin(), path.end(), conflict.planet) != path.end();
}
} // namespace

bool stayout_planet_locked(const ConflictRecord& conflict, const gc::PlanetId planet) noexcept { return planet == conflict.planet; }

bool stayout_entity_locked(const ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot, const sim::EntityId id) noexcept {
    if (!id) return false;
    if (force_names(conflict, id)) return true;
    for (const auto& fleet : snapshot.fleets()) {
        if (fleet.id == id) return fleet_locked(conflict, fleet);
        if (std::any_of(fleet.members.begin(), fleet.members.end(), [&](const gc::FleetMember& member) { return member.id == id; }))
            return fleet_locked(conflict, fleet);
    }
    for (const auto& planet : snapshot.planets()) if (planet.id == id) return planet.id == conflict.planet;
    return false;
}

bool stayout_treasury_locked(const ConflictRecord& conflict, const gc::PlayerId player) noexcept {
    if (!player || !conflict.tactical.campaign) return false;
    const auto& players = conflict.tactical.campaign->players;
    return std::any_of(players.begin(), players.end(), [&](const auto& row) { return row.player == player; });
}

StayoutVerdict stayout_order_verdict(const gc::CommandPayload& payload, const ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot,
    const gc::PlayerId issuer) {
    StayoutVerdict out{true, std::nullopt};
    const auto lock = [&](const bool locked) { if (locked) out.refusal = std::string(stayout_battle_reason); };
    const auto planet = [&](const gc::PlanetId id) { lock(stayout_planet_locked(conflict, id)); };
    const auto entity = [&](const sim::EntityId id) { lock(stayout_entity_locked(conflict, snapshot, id)); };
    const auto entities = [&](const std::vector<sim::EntityId>& ids) { for (const auto id : ids) entity(id); };
    std::visit([&](const auto& order) {
        using T = std::decay_t<decltype(order)>;
        if constexpr (std::is_same_v<T, gc::CreateFleet>) { planet(order.planet); entities(order.members); }
        else if constexpr (std::is_same_v<T, gc::AddFleetMembers> || std::is_same_v<T, gc::RemoveFleetMembers>) { entity(order.fleet); entities(order.members); }
        else if constexpr (std::is_same_v<T, gc::MergeFleets>) { entity(order.source); entity(order.target); }
        else if constexpr (std::is_same_v<T, gc::SetFleetOrbitSlot>) entity(order.fleet);
        else if constexpr (std::is_same_v<T, gc::SetFleetPathfinder>) { entity(order.fleet); entity(order.member); }
        else if constexpr (std::is_same_v<T, gc::TransferFleetMembers>) {
            entity(order.target);
            for (const auto& ref : order.members) { entity(ref.fleet); entity(ref.member); }
        }
        else if constexpr (std::is_same_v<T, gc::ProductionCommand>) planet(order.planet);
        else if constexpr (std::is_same_v<T, gc::SellObject>) { planet(order.planet); entity(order.object); }
        else if constexpr (std::is_same_v<T, gc::MoveFleet>) { entity(order.fleet); lock(path_locked(conflict, order.path)); entity(order.destination_actor); }
        else if constexpr (std::is_same_v<T, gc::LandFleet>) { entity(order.fleet); planet(order.planet); }
        else if constexpr (std::is_same_v<T, gc::LandUnits>) { planet(order.planet); entities(order.units); }
        else if constexpr (std::is_same_v<T, gc::SetGroundLayout>) {
            planet(order.planet);
            for (const auto& entry : order.entries) entity(entry.object);
        }
        else if constexpr (std::is_same_v<T, gc::LaunchFromSurface>) { entities(order.units); entity(order.target); }
        else if constexpr (std::is_same_v<T, gc::LaunchFleet>) { entities(order.units); lock(path_locked(conflict, order.path)); entity(order.destination_actor); }
        else if constexpr (std::is_same_v<T, gc::TransferSurface>) { entities(order.units); lock(path_locked(conflict, order.path)); }
        else if constexpr (std::is_same_v<T, gc::PrepareBlackMarket>) { entity(order.buyer); planet(order.planet); }
        else if constexpr (std::is_same_v<T, gc::BuyBlackMarket>) entity(order.buyer);
        else if constexpr (std::is_same_v<T, gc::PrepareGalacticAbility>) { entity(order.actor); planet(order.planet); }
        else if constexpr (std::is_same_v<T, gc::ExecutePreparedAbility>) {
            entity(order.prepared.actor); planet(order.prepared.planet); entity(order.prepared.target);
        }
        else if constexpr (std::is_same_v<T, gc::CancelGalacticAbility>) entity(order.actor);
        else if constexpr (std::is_same_v<T, gc::DeployGroundAbility>) { entity(order.actor); planet(order.planet); }
        else out.kind_allowed = false;
    }, payload);
    if (!out.kind_allowed) out.refusal.reset();
    else if (stayout_treasury_locked(conflict, issuer)) out.refusal = std::string(stayout_treasury_reason);
    return out;
}
} // namespace eawr::campaign
