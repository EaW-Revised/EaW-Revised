#include "eawr/campaign/tactical_return.hpp"
#include "eawr/sim/galactic/control.hpp"
#include "battle_return_internal.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <tuple>

namespace eawr::campaign {
namespace gc = sim::galactic;
namespace {
template<typename T> core::Result<T> fail(std::string message) {
    core::Diagnostic diagnostic; diagnostic.code = std::string(gc::diagnostic_codes::invalid_setup);
    diagnostic.message = std::move(message); return core::Result<T>::failure(std::move(diagnostic));
}
bool destroyed(const ForceResult& row) {
    return row.disposition == ForceDisposition::destroyed || row.disposition == ForceDisposition::destroy_after_tactical;
}
}
core::Result<gc::PlanetId> retreat_destination(const gc::GalacticSnapshot& snapshot, const gc::PlanetId source,
    const gc::PlayerId owner, const bool surface) {
    return gc::select_retreat_destination(snapshot.planets(), snapshot.control(), snapshot.fleets(), snapshot.movement(),
        snapshot.actor_records(), source, owner, surface);
}
namespace {
void put(std::vector<std::uint8_t>& bytes, std::uint64_t value, unsigned size = 8) {
    for (unsigned i = 0; i < size; ++i) { bytes.push_back(static_cast<std::uint8_t>(value)); value >>= 8U; }
}
}
bool tactical_force_alive(const ConflictForce& force, const std::span<const sim::tactical::UnitState> units) {
    if (force.role == ForceRole::retained) return true;
    const auto carried = [&](auto&& self, const auto& riders) -> bool {
        for (const auto& rider : riders) if (rider.entity_id == force.id || self(self, rider.members)) return true;
        return false;
    };
    for (const auto& unit : units) if (unit.entity_id == force.id || carried(carried, unit.contained)) return true;
    return false;
}
core::Result<std::vector<MidBattleObject>> collect_midbattle_objects(const ConflictRecord& conflict,
    const std::span<const sim::tactical::UnitState> units, const MidBattleReserveGather& reserves) {
    if (!reserves) return fail<std::vector<MidBattleObject>>("mid-battle solve needs current reserve identities (WAR-65)");
    std::vector<MidBattleObject> result; std::set<sim::EntityId> ids;
    const auto original = [&](const sim::EntityId id) {
        const auto at = std::find_if(conflict.forces.begin(), conflict.forces.end(), [&](const auto& row) { return row.id == id; });
        return at == conflict.forces.end() ? sim::galactic::TypeId{} : at->type;
    };
    const auto add = [&](const sim::tactical::UnitState& unit) -> bool {
        if (!unit.entity_id || !ids.insert(unit.entity_id).second) return false;
        result.push_back({unit, original(unit.entity_id), false}); return true;
    };
    for (const auto& unit : units) {
        if (!add(unit)) return fail<std::vector<MidBattleObject>>("duplicate live tactical identity");
        const auto add_carried = [&](auto&& self, const auto& children) -> bool {
            for (const auto& child : children) {
                sim::tactical::UnitState carried; carried.entity_id = child.entity_id; carried.type_id = child.type_id;
                carried.owner = unit.owner; carried.position = unit.position; carried.contained = child.members;
                if (!add(carried) || !self(self, child.members)) return false;
            }
            return true;
        };
        if (!add_carried(add_carried, unit.contained)) return fail<std::vector<MidBattleObject>>("duplicate carried tactical identity");
    }
    auto current = reserves(); if (!current) return core::Result<std::vector<MidBattleObject>>::failure(current.error());
    for (const auto& row : current.value()) {
        if (!row.id || !row.type || row.role != ForceRole::reinforcement || !ids.insert(row.id).second
            || (row.owner != conflict.invader && row.owner != conflict.defender))
            return fail<std::vector<MidBattleObject>>("invalid current reserve identity");
        sim::tactical::UnitState unit; unit.entity_id = row.id; unit.owner = row.owner;
        unit.type_id = row.tactical_type ? row.tactical_type : row.type; unit.purchase_type = row.purchase_type;
        result.push_back({std::move(unit), row.type, true});
    }
    return core::Result<std::vector<MidBattleObject>>::success(std::move(result));
}
core::Result<TacticalReturnPlan> plan_tactical_return(const ConflictRecord& conflict,
    BattleResult result, const gc::GalacticSnapshot& snapshot) {
    if (result.conflict != conflict.id || result.forces.size() != conflict.forces.size()
        || (result.winner != conflict.invader && result.winner != conflict.defender)
        || (result.retreat_player && *result.retreat_player != conflict.invader && *result.retreat_player != conflict.defender))
        return fail<TacticalReturnPlan>("tactical result does not match its conflict");
    std::map<sim::EntityId, gc::PlayerId> losses;
    for (std::size_t i = 0; i < conflict.forces.size(); ++i) {
        if (result.forces[i].id != conflict.forces[i].id) return fail<TacticalReturnPlan>("tactical return force order differs");
        if (destroyed(result.forces[i])) losses.emplace(result.forces[i].id, result.forces[i].final_blow_player);
    }
    // WGM-55..57/WAR-87: ordinary container death closes over persistent contents.
    // This bounded return commit is ordered; it is not a per-entity tick service.
    if (snapshot.movement()) {
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto& contents : snapshot.movement()->contents) if (losses.contains(contents.container))
                for (const auto& child : contents.children) {
                    const auto resolved = std::find_if(conflict.forces.begin(), conflict.forces.end(), [&](const auto& row) { return row.id == child.id; });
                    if (resolved != conflict.forces.end() && resolved->role == ForceRole::rider
                        && resolved->carrier != contents.container && !losses.contains(resolved->carrier)) continue;
                    changed |= losses.emplace(child.id, losses.at(contents.container)).second;
                }
        }
    }
    for (auto& row : result.forces) if (losses.contains(row.id) && row.disposition != ForceDisposition::destroy_after_tactical) {
        row.disposition = ForceDisposition::destroyed;
        const auto force = std::find_if(conflict.forces.begin(), conflict.forces.end(), [&](const auto& input) { return input.id == row.id; });
        row.hero_defeated = force != conflict.forces.end() && force->hero;
        if (!row.final_blow_player) row.final_blow_player = losses.at(row.id);
    }
    TacticalReturnPlan out; out.result = std::move(result);
    // WGT-115: copies share one parent. Source destruction is committed once;
    // temporary escorts only consume child IDs, never a permanent structure identity.
    std::set<sim::EntityId> parent_losses;
    for (const auto& [id, killer] : losses) {
        (void)killer;
        const auto at = std::find_if(conflict.forces.begin(), conflict.forces.end(), [id](const auto& f) { return f.id == id; });
        parent_losses.insert(at != conflict.forces.end() && at->role == ForceRole::orbital ? at->parent : id);
    }
    out.destroyed.assign(parent_losses.begin(), parent_losses.end());
    {
        // #8670: the same parent rule as the losses; a parent that is also destroyed stays a loss.
        std::set<sim::EntityId> parent_despawns;
        for (std::size_t i = 0; i < conflict.forces.size(); ++i) {
            if (out.result.forces[i].disposition != ForceDisposition::despawned) continue;
            const auto& force = conflict.forces[i];
            const auto parent = force.role == ForceRole::orbital ? force.parent : force.id;
            if (!parent_losses.contains(parent)) parent_despawns.insert(parent);
        }
        out.despawned.assign(parent_despawns.begin(), parent_despawns.end());
    }
    {
        // WGP-98: an orbital parent shares its destroyed child's final blow.
        std::map<sim::EntityId, gc::PlayerId> blows;
        for (const auto& [id, killer] : losses) {
            const auto at = std::find_if(conflict.forces.begin(), conflict.forces.end(), [id = id](const auto& f) { return f.id == id; });
            blows.emplace(at != conflict.forces.end() && at->role == ForceRole::orbital ? at->parent : id, killer);
        }
        for (const auto& [id, killer] : blows) out.killers.push_back({id, killer});
    }
    const bool losing_raid = conflict.layer == BattleLayer::land && conflict.raid && out.result.winner != conflict.invader;
    if (losing_raid) out.result.retreat_player = conflict.invader;
    // WGM-55 / WGT-77 (#8672): an ordinary space return retreats the nonwinner when no explicit retreat player exists (an escaped
    // tactical retreat names its own). WGM-61 (debug build EGM-28): the retreat moves every live owned fleet of that player at the
    // planet; retail names no other filter, so units that the win did not require (units that are not victory relevant, undeployed
    // reserves, fleets that never entered the battle, fleets of combat-skipping stealth units such as a spy hero or a probe droid)
    // leave with their fleets instead of staying parked in the winner's orbit (#10002). A loser with nothing departable left at the
    // planet is not designated, so a battle that destroyed everything of it reports no retreat. The one exclusion is a data fact of
    // the movement rules: a fleet with no hyperspace-eligible member has no departure speed (an orbital structure stand-in), so it
    // cannot take the retreat path at all and stays. Never decided by the skips-combat flag (#10002).
    const auto mobile_fleet = [&](const gc::Fleet& fleet) {
        return std::any_of(fleet.members.begin(), fleet.members.end(), [&](const gc::FleetMember& member) {
            if (losses.contains(member.id)) return false;
            if (!snapshot.movement()) return false; // no movement setup: no fleet can depart, so nobody is designated
            const auto& types = snapshot.movement()->types;
            const auto type = std::find_if(types.begin(), types.end(), [&](const auto& row) { return row.type == member.type; });
            return type != types.end() && type->hyperspace_eligible;
        });
    };
    bool nonwinner_retreat{};
    if (!out.result.retreat_player && conflict.layer == BattleLayer::space) {
        const auto loser = out.result.winner == conflict.invader ? conflict.defender : conflict.invader;
        const bool survivor = std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(), [&](const auto& fleet) {
            return fleet.owner == loser && fleet.orbit == conflict.planet && !fleet.motion.transit && mobile_fleet(fleet);
        });
        if (survivor) { nonwinner_retreat = true; out.result.retreat_player = loser; }
    }
    // WGM-201 / WAR-57: a surface loss leaves unrelated space fleets in orbit.
    const bool retained_raid = losing_raid && std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(),
        [&](const auto& fleet) { return fleet.owner == conflict.invader && fleet.raid_destination == conflict.planet; });
    if (out.result.retreat_player && (conflict.layer == BattleLayer::space || losing_raid))
        for (auto at = snapshot.fleets().rbegin(); at != snapshot.fleets().rend(); ++at)
        if (at->owner == *out.result.retreat_player && at->orbit == conflict.planet && !at->motion.transit
            && (!retained_raid || at->raid_destination == conflict.planet) && (!nonwinner_retreat || mobile_fleet(*at)))
            out.retreat_fleets.push_back(at->id);
    // The loser's survivors that leave with a retreating fleet are reported as retreated, as an escaped retreat does (GameSession::result).
    if (nonwinner_retreat) for (std::size_t i = 0; i < conflict.forces.size(); ++i)
        if (conflict.forces[i].owner == *out.result.retreat_player && out.result.forces[i].disposition == ForceDisposition::survived
            && std::find(out.retreat_fleets.begin(), out.retreat_fleets.end(), conflict.forces[i].parent) != out.retreat_fleets.end())
            out.result.forces[i].disposition = ForceDisposition::retreated;
    return core::Result<TacticalReturnPlan>::success(std::move(out));
}
core::Result<void> apply_tactical_return(gc::GalacticSession& galaxy, const ConflictRecord& conflict,
    const TacticalReturnPlan& plan, TacticalReturnState& state, const sim::PartitionExecutor& executor) {
    auto applied = galaxy.apply_battle_losses(plan.destroyed, plan.killers);
    if (!applied) return applied;
    {
        // #8670: the hero return may have added destroyed identities after the plan; those stay losses.
        std::vector<sim::EntityId> gone;
        for (const auto id : plan.despawned)
            if (!std::binary_search(plan.destroyed.begin(), plan.destroyed.end(), id)) gone.push_back(id);
        if (!gone.empty()) { applied = galaxy.apply_battle_despawns(gone); if (!applied) return applied; }
    }
    // TSW-10: the battle's planet fact reaches the galaxy exactly once, here, as the planet's ruins. The request refuses a
    // planet that is already destroyed, so a second return of the same planet cannot commit it twice.
    if (plan.result.planet_destroyed) {
        // WGT-102 / WGS-79: before the ruins, the obliteration's leader-kill test credits the super weapon's owner (the
        // owner of the conflict's superweapon force).
        const auto weapon = std::find_if(conflict.forces.begin(), conflict.forces.end(),
            [&](const auto& force) { return conflict.superweapon && force.id == conflict.superweapon; });
        if (weapon != conflict.forces.end() && weapon->owner) {
            auto leader = galaxy.apply_tactical_obliteration_victory(weapon->owner, conflict.planet);
            if (!leader) return core::Result<void>::failure(leader.error());
        }
        auto ruined = galaxy.request_planet_ruins(conflict.planet, true);
        if (!ruined) return core::Result<void>::failure(ruined.error());
    }
    std::vector<std::pair<gc::PlayerId, sim::math::Fixed>> credits;
    for (const auto& row : plan.result.credits) credits.emplace_back(row.player, row.credits);
    if (!credits.empty()) { applied = galaxy.apply_battle_credits(credits); if (!applied) return applied; }
    if (plan.result.retreat_player) {
        if (auto refreshed = galaxy.refresh_movement_access(executor); !refreshed) return refreshed;
        const auto snapshot = galaxy.snapshot();
        const bool orbital_raid = std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& fleet) {
            return fleet.raid_destination == conflict.planet
                && std::find(plan.retreat_fleets.begin(), plan.retreat_fleets.end(), fleet.id) != plan.retreat_fleets.end();
        });
        const bool surface = conflict.layer == BattleLayer::land && !orbital_raid;
        const auto selected = retreat_destination(*snapshot, conflict.planet, *plan.result.retreat_player, surface);
        if (!selected) return core::Result<void>::failure(selected.error());
        std::vector<gc::FleetId> live;
        for (const auto id : plan.retreat_fleets)
            if (std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& fleet) { return fleet.id == id; })) live.push_back(id);
        applied = galaxy.apply_retreat_return(*plan.result.retreat_player, conflict.planet, selected.value(), surface, live);
        if (!applied) return applied;
    }
    if (conflict.tactical.campaign) {
        std::erase_if(state.upgrades, [&](const auto& row) { return row.planet == conflict.planet; });
        for (const auto& upgrade : plan.result.upgrades)
            state.upgrades.push_back({conflict.planet, upgrade});
    }
    return core::Result<void>::success();
}
std::vector<InvasionOffer> tactical_invasion_offers(const ConflictRecord& conflict, const BattleResult& result,
    const gc::GalacticSnapshot& snapshot) {
    std::vector<InvasionOffer> out;
    if (conflict.layer != BattleLayer::space || !result.winner
        || !snapshot.control() || !snapshot.movement()) return out;
    const auto planet = std::find_if(snapshot.control()->planets.begin(), snapshot.control()->planets.end(),
        [&](const auto& row) { return row.planet == conflict.planet; });
    if (planet == snapshot.control()->planets.end() || !planet->surface_accessible || planet->destroyed) return out;
    const auto location = std::find_if(snapshot.planets().begin(), snapshot.planets().end(),
        [&](const auto& row) { return row.id == conflict.planet; });
    if (location == snapshot.planets().end() || !snapshot.fleet_control()) return out;
    for (const auto& fleet : snapshot.fleets()) {
        if (fleet.owner != result.winner || fleet.orbit != conflict.planet || fleet.motion.transit) continue;
        InvasionOffer offer{conflict.planet, fleet.id, fleet.owner, {}};
        for (const auto& member : fleet.members) {
            const auto& types = snapshot.fleet_control()->types;
            const auto transport = std::find_if(types.begin(), types.end(), [&](const auto& row) { return row.type == member.type; });
            const auto& contents = snapshot.movement()->contents;
            const auto cargo = std::find_if(contents.begin(), contents.end(), [&](const auto& row) { return row.container == member.id; });
            if (transport != types.end() && transport->transport && cargo != contents.end() && !cargo->children.empty())
                offer.transports.push_back(member.id);
        }
        if (!offer.transports.empty()) out.push_back(std::move(offer));
    }
    return out;
}
std::vector<std::uint8_t> encode_tactical_return_state(const TacticalReturnState& state) {
    std::vector<std::uint8_t> bytes; put(bytes, 1, 4);
    const auto heroes = gc::encode_hero_returns(state.heroes);
    put(bytes, heroes.size()); bytes.insert(bytes.end(), heroes.begin(), heroes.end());
    put(bytes, state.structure_markers.size());
    for (const auto& [id, marker] : state.structure_markers) { put(bytes, id); put(bytes, marker, 4); }
    put(bytes, state.upgrades.size());
    for (const auto& row : state.upgrades) {
        put(bytes, row.planet); put(bytes, row.upgrade.type); put(bytes, row.upgrade.holder); put(bytes, row.upgrade.owner, 4);
    }
    return bytes;
}
core::Result<TacticalReturnState> decode_tactical_return_state(const std::span<const std::uint8_t> bytes) {
    std::size_t cursor{};
    const auto read = [&](const unsigned size = 8) -> std::optional<std::uint64_t> {
        if (size > bytes.size() - cursor) return {};
        std::uint64_t value{};
        for (unsigned i = 0; i < size; ++i) value |= static_cast<std::uint64_t>(bytes[cursor++]) << (i * 8U);
        return value;
    };
    const auto version = read(4), hero_size = read();
    if (!version || *version != 1 || !hero_size || *hero_size > bytes.size() - cursor)
        return fail<TacticalReturnState>("malformed tactical return state");
    auto heroes = gc::decode_hero_returns(bytes.subspan(cursor, static_cast<std::size_t>(*hero_size)));
    if (!heroes) return core::Result<TacticalReturnState>::failure(heroes.error());
    cursor += static_cast<std::size_t>(*hero_size);
    TacticalReturnState state; state.heroes = std::move(heroes).value();
    const auto markers = read();
    if (!markers || *markers > gc::galactic_max_objects || *markers > (bytes.size() - cursor) / 12)
        return fail<TacticalReturnState>("invalid structure marker count");
    sim::EntityId previous{};
    for (std::uint64_t i = 0; i < *markers; ++i) {
        const auto id = read(), marker = read(4);
        if (!id || *id <= previous || !marker) return fail<TacticalReturnState>("invalid structure marker order");
        previous = *id; state.structure_markers.emplace_back(*id, static_cast<std::uint32_t>(*marker));
    }
    const auto upgrades = read();
    if (!upgrades || *upgrades > gc::galactic_max_objects || *upgrades > (bytes.size() - cursor) / 28)
        return fail<TacticalReturnState>("invalid planet upgrade count");
    std::set<std::tuple<gc::PlanetId, gc::PlayerId, sim::EntityId, sim::tactical::TypeId>> unique;
    for (std::uint64_t i = 0; i < *upgrades; ++i) {
        const auto planet = read(), type = read(), holder = read(), owner = read(4);
        if (!planet || !*planet || !type || !*type || !holder || !*holder || !owner || !*owner
            || !unique.emplace(*planet, static_cast<gc::PlayerId>(*owner), *holder, *type).second)
            return fail<TacticalReturnState>("invalid planet upgrade identity");
        state.upgrades.push_back({*planet, {*type, *holder, static_cast<gc::PlayerId>(*owner)}});
    }
    if (cursor != bytes.size()) return fail<TacticalReturnState>("trailing tactical return bytes");
    return core::Result<TacticalReturnState>::success(std::move(state));
}
} // namespace eawr::campaign
