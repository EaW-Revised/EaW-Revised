#include "eawr/campaign/tactical_return.hpp"
#include "eawr/sim/galactic/control.hpp"
#include "eawr/sim/galactic/movement.hpp"
#include "battle_return_internal.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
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
template<class Transfer>
void refill(const std::span<SquadronStrength> squadrons, const sim::math::Fixed threshold, Transfer transfer) {
    for (std::size_t i = 0; i < squadrons.size(); ++i) {
        auto& row = squadrons[i];
        if (row.live == 0 || row.live >= row.total) continue;
        for (std::size_t j = i + 1; j < squadrons.size() && row.live < row.total; ++j) {
            auto& donor = squadrons[j];
            if (donor.group != row.group || donor.live == 0 || donor.live >= donor.total) continue;
            const auto moved = std::min(row.total - row.live, donor.live);
            transfer(i, j, moved);
            row.live += moved; donor.live -= moved;
        }
        if (row.live >= row.total) continue;
        // Exact in integers: live / total >= threshold.
        const bool refilled = static_cast<std::int64_t>(row.live) * sim::math::Fixed::scale
            >= threshold.raw() * static_cast<std::int64_t>(row.total);
        row.live = refilled ? row.total : 0;
    }
}
void regroup(TacticalReturnPlan& plan, const std::span<const LandCompanyStrength> companies,
    const sim::math::Fixed threshold, const std::vector<sim::EntityId>& gone) {
    std::vector<SquadronStrength> rows;
    std::vector<std::vector<gc::FleetMember>> cargo;
    std::vector<const LandCompanyStrength*> sources;
    std::map<std::pair<gc::PlayerId, gc::TypeId>, std::uint64_t> groups;
    const auto removed = [&](auto id) { return std::binary_search(gone.begin(), gone.end(), id); };
    const auto gather = [&](const LandCompanyStrength& company) {
        if (company.members.empty() || removed(company.transport)) return;
        auto living = company.living;
        std::erase_if(living, [&](const auto& unit) { return removed(unit.id); });
        if (living.empty()) return; // the loss commit removes a wiped transport
        auto capacity = company.members.size();
        if (company.support) {
            capacity -= std::count(company.members.begin(), company.members.end(), company.support);
            std::erase_if(living, [&](const auto& unit) {
                if (unit.type != company.support) return false;
                plan.regroup_losses.push_back(unit.id);
                return true;
            });
        } else if (living.size() >= capacity) return;
        const auto group = groups.emplace(std::pair{company.owner, company.company}, groups.size()).first->second;
        rows.push_back({company.transport, group, static_cast<std::uint32_t>(living.size()),
            static_cast<std::uint32_t>(capacity)});
        cargo.push_back(std::move(living));
        sources.push_back(&company);
    };
    for (const auto& company : companies) if (!company.support) gather(company);
    for (auto it = companies.rbegin(); it != companies.rend(); ++it) if (it->support) gather(*it);
    // Take passengers in cargo order and preserve their identities.
    // A value above one rejects every partial company. Bound the fixed-point product for extreme mod values.
    const auto limit = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
    refill(rows, std::clamp(threshold, sim::math::Fixed{}, limit), [&](std::size_t to, std::size_t from, std::uint32_t count) {
        auto& donor = cargo[from];
        for (std::size_t i = 0; i < count; ++i) {
            plan.arrivals.push_back({rows[to].id, donor[i].id, donor[i].type});
            cargo[to].push_back(donor[i]);
        }
        donor.erase(donor.begin(), donor.begin() + count);
    });
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const auto& company = *sources[i];
        if (row.live && cargo[i].size() < row.live) {
            // Keep every survivor, including surplus types. Fill missing slots in authored order up to capacity.
            std::map<gc::TypeId, std::size_t> aboard;
            for (const auto& unit : cargo[i]) ++aboard[unit.type];
            auto needed = row.live - cargo[i].size();
            for (const auto type : company.members) {
                if (type == company.support) continue;
                if (auto& count = aboard[type]; count) { --count; continue; }
                plan.arrivals.push_back({row.id, 0, type});
                if (--needed == 0) break;
            }
        }
        if (company.support) for (std::uint32_t n = 0; n < row.live; ++n)
            plan.arrivals.push_back({row.id, 0, company.support});
        if (!row.live) {
            plan.regroup_losses.push_back(row.id);
            for (const auto& unit : cargo[i]) plan.regroup_losses.push_back(unit.id);
        }
    }
    std::sort(plan.regroup_losses.begin(), plan.regroup_losses.end());
}
core::Result<void> commit_regroup(gc::GalacticSession& galaxy, const TacticalReturnPlan& plan) {
    if (auto moved = galaxy.regroup_companies(plan.arrivals); !moved) return moved;
    if (!plan.regroup_losses.empty()) return galaxy.apply_battle_despawns(plan.regroup_losses);
    return core::Result<void>::success();
}
} // namespace
core::Result<void> regroup_after_auto_resolve(gc::GalacticSession& galaxy, gc::PlanetId planet,
    const sim::tactical::CompanyReturnRules& rules) {
    ConflictRecord surface;
    surface.layer = BattleLayer::land;
    surface.planet = planet;
    const auto companies = land_company_strengths(surface, *galaxy.snapshot(), {}, {}, rules);
    TacticalReturnPlan plan;
    regroup(plan, companies, rules.threshold, {});
    return commit_regroup(galaxy, plan);
}
void refill_squadrons(const std::span<SquadronStrength> squadrons, const sim::math::Fixed threshold) {
    refill(squadrons, threshold, [](auto, auto, auto) {});
}
core::Result<gc::PlanetId> retreat_destination(const gc::GalacticSnapshot& snapshot, const gc::PlanetId source,
    const gc::PlayerId owner, const bool surface, const std::optional<gc::PlayerId> source_orbit,
    const bool base_first) {
    return gc::select_retreat_destination(snapshot.planets(), snapshot.control(), snapshot.fleets(), snapshot.movement(),
        snapshot.actor_records(), source, owner, surface, source_orbit, base_first);
}
core::Result<gc::PlayerId> surface_retreat_orbit(const gc::GalacticSnapshot& snapshot, const gc::PlanetId planet,
    const gc::PlayerId owner, const std::span<const sim::EntityId> gone, const std::optional<gc::PlayerId> station_lost_by) {
    const auto lost = [&](const gc::FleetMember& member) { return std::binary_search(gone.begin(), gone.end(), member.id); };
    std::optional<gc::PoliticalControlSetup> control;
    if (snapshot.control()) {
        control = *snapshot.control();
        for (auto& row : control->planets) if (row.planet == planet) {
            if (station_lost_by && row.starbase.owner == *station_lost_by) row.starbase = {};
            std::erase_if(row.landed, [&](const auto& force) { return std::binary_search(gone.begin(), gone.end(), force.id); });
        }
    }
    std::optional<gc::MovementSetup> movement;
    if (snapshot.movement()) {
        movement = *snapshot.movement();
        for (auto& contents : movement->contents) std::erase_if(contents.children, lost);
    }
    std::vector<gc::Fleet> orbit;
    for (const auto& fleet : snapshot.fleets()) if (fleet.orbit == planet) {
        orbit.push_back(fleet); std::erase_if(orbit.back().members, lost);
    }
    return gc::surface_retreat_orbit_holder(control ? &*control : nullptr, planet, owner, orbit, movement ? &*movement : nullptr, snapshot.actor_records());
}
core::Result<gc::PlanetId> surface_retreat_destination(const gc::GalacticSnapshot& snapshot, const gc::PlanetId source,
    const gc::PlayerId owner, const std::span<const sim::EntityId> destroyed) {
    const auto orbit = surface_retreat_orbit(snapshot, source, owner, gone_after_return(snapshot, destroyed, {}), std::nullopt);
    if (!orbit) return core::Result<gc::PlanetId>::failure(orbit.error());
    std::optional<gc::PoliticalControlSetup> control;
    if (snapshot.control()) control = *snapshot.control();
    if (control && snapshot.production()) for (const auto& planet : snapshot.production()->planets) {
        if (planet.planet != source) continue;
        std::size_t lost{}, standing{};
        for (const auto& object : planet.objects)
            if (object.domain == gc::ProductionDomain::ground && object.kind == gc::ProductionKind::structure)
                ++(std::binary_search(destroyed.begin(), destroyed.end(), object.id) ? lost : standing);
        if (lost && !standing) for (auto& row : control->planets) if (row.planet == source) row.ground_base = {};
    }
    return gc::select_retreat_destination(snapshot.planets(), control ? &*control : nullptr, snapshot.fleets(), snapshot.movement(),
        snapshot.actor_records(), source, owner, true, orbit.value());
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
std::vector<LandCompanyStrength> land_company_strengths(const ConflictRecord& conflict,
    const gc::GalacticSnapshot& snapshot, const std::span<const sim::tactical::UnitState> survivors,
    const std::map<sim::EntityId, sim::tactical::PlayerId>& killers, const sim::tactical::CompanyReturnRules& rules) {
    std::vector<LandCompanyStrength> rows;
    if (conflict.layer != BattleLayer::land || !snapshot.control() || !snapshot.movement()
        || !snapshot.production() || !snapshot.production()->nested_creation) return rows;
    const auto& types = snapshot.production()->nested_creation->types;
    const auto actors = snapshot.actor_records();
    const auto& cargo = snapshot.movement()->contents;
    const auto& excluded = rules.excluded;
    const auto skip = [&](auto type) { return std::find(excluded.begin(), excluded.end(), type) != excluded.end(); };
    std::set<sim::EntityId> heroes;
    for (const auto& force : conflict.forces) if (force.hero) heroes.insert(force.id);
    for (const auto& planet : snapshot.control()->planets) {
        if (planet.planet != conflict.planet) continue;
        // The galaxy still holds attacking transports in orbit until the control return.
        // Include the first landing, raid fleet and called reserves, never unused reserves.
        auto surface = planet.landed;
        std::set<sim::EntityId> present;
        for (const auto& force : surface) present.insert(force.id);
        std::set<sim::EntityId> deployed;
        for (const auto& force : conflict.forces)
            if (force.role == ForceRole::deployed) deployed.insert(force.id);
        const auto entered = [&](sim::EntityId id) {
            ConflictForce unit;
            unit.id = id;
            return deployed.contains(id) || killers.contains(id) || tactical_force_alive(unit, survivors)
                || tactical_force_alive(unit, conflict.tactical.units);
        };
        for (const auto& fleet : snapshot.fleets()) {
            if (fleet.orbit != conflict.planet || fleet.motion.transit || fleet.owner != conflict.invader) continue;
            const bool raid = conflict.raid && fleet.raid_destination == conflict.planet;
            for (const auto& ship : fleet.members) {
                if (present.contains(ship.id)) continue;
                const auto aboard = std::lower_bound(cargo.begin(), cargo.end(), ship.id,
                    [](const auto& row, auto id) { return row.container < id; });
                if (aboard == cargo.end() || aboard->container != ship.id) continue;
                if (raid || entered(ship.id) || std::any_of(aboard->children.begin(), aboard->children.end(),
                        [&](const auto& child) { return entered(child.id); }))
                    surface.push_back({ship.id, ship.type, fleet.owner});
            }
        }
        for (const auto& force : surface) {
            const auto actor = std::lower_bound(actors.begin(), actors.end(), force.id,
                [](const auto& row, auto id) { return row.id < id; });
            if (actor == actors.end() || actor->id != force.id || actor->combat_role != gc::ActorCombatRole::transport) continue;
            const auto type = std::lower_bound(types.begin(), types.end(), actor->original_type,
                [](const auto& row, auto id) { return row.type < id; });
            if (type == types.end() || type->type != actor->original_type || type->role != gc::NestedCreationRole::company
                || type->members.empty()) continue;
            const auto aboard = std::lower_bound(cargo.begin(), cargo.end(), force.id,
                [](const auto& row, auto id) { return row.container < id; });
            if (aboard == cargo.end() || aboard->container != force.id || aboard->children.empty()) continue;
            LandCompanyStrength row;
            row.transport = force.id;
            row.owner = force.owner;
            row.company = type->type;
            if (const auto found = rules.support_types.find(row.company); found != rules.support_types.end())
                row.support = found->second;
            if (!skip(row.company) && !heroes.contains(force.id)) row.members = type->members;
            for (const auto& child : aboard->children) {
                if (skip(child.type) || heroes.contains(child.id)) row.members.clear();
                // A passenger never deployed has no battle loss. Search contained passengers too.
                ConflictForce unit;
                unit.id = child.id;
                const auto killer = killers.find(child.id);
                if (killer != killers.end() && killer->second == sim::tactical::despawned_marker) {
                    row.members.clear();
                    continue;
                }
                const bool lost = killer != killers.end() ? killer->second != sim::tactical::unlinked_marker
                    : tactical_force_alive(unit, conflict.tactical.units) && !tactical_force_alive(unit, survivors);
                if (!lost) row.living.push_back(child);
                else row.fallen.push_back({child.id, killer != killers.end() && !sim::tactical::is_leave_marker(killer->second)
                    ? killer->second : gc::PlayerId{}});
            }
            rows.push_back(std::move(row));
        }
    }
    return rows;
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
namespace {
bool human_player(const gc::GalacticSnapshot& snapshot, const gc::PlayerId player) {
    return std::any_of(snapshot.seats().begin(), snapshot.seats().end(), [&](const auto& seat) {
        return seat.active && seat.kind == gc::SeatKind::human && seat.player == player;
    });
}
// The movement inputs once the lost objects are gone; none without a movement setup (which cannot exist without a fleet control one).
template<typename Lost> std::optional<gc::MovementSetup> departure_inputs(const gc::GalacticSnapshot& snapshot, const Lost& lost) {
    if (!snapshot.movement()) return std::nullopt;
    auto inputs = *snapshot.movement();
    for (auto& contents : inputs.contents) std::erase_if(contents.children, [&](const gc::FleetMember& child) { return lost(child.id); });
    return inputs;
}
// WGM-55: a fleet that the departure itself would refuse has no departure speed and stays. Asking that rule reads a squadron by
// its living craft, as the movement does (WGM-26/118), not by the flag of the squadron's own type.
template<typename Lost> bool departs(const std::optional<gc::MovementSetup>& inputs, gc::Fleet fleet, const Lost& lost) {
    if (!inputs) return false;
    std::erase_if(fleet.members, [&](const gc::FleetMember& member) { return lost(member.id); });
    return static_cast<bool>(gc::prepare_fleet_departure(fleet, *inputs));
}
} // namespace
LinkedResolution linked_resolution(const ConflictRecord& conflict, const gc::PlayerId winner, const gc::GalacticSnapshot& snapshot) {
    constexpr std::size_t slot = 5; // LINK_TACTICAL parameter 12
    if (conflict.linked_mission_options.size() <= slot || conflict.layer != BattleLayer::space || !human_player(snapshot, winner))
        return LinkedResolution::none;
    const auto value = conflict.linked_mission_options[slot];
    return value == 1 ? LinkedResolution::retreat_player : value == 2 ? LinkedResolution::retreat_ai : LinkedResolution::destroy_ai;
}
core::Result<TacticalReturnPlan> plan_tactical_return(const ConflictRecord& conflict,
    BattleResult result, const gc::GalacticSnapshot& snapshot, const bool story_victory,
    const std::span<const LandCompanyStrength> companies, const sim::math::Fixed threshold) {
    const auto side = [&](const gc::PlayerId player) { return player == conflict.invader || player == conflict.defender; };
    // WST-120 / WGM-55: a story battle also holds campaign players of neither side, and one of them can win or withdraw.
    const auto takes_part = [&](const gc::PlayerId player) {
        return side(player) || (!conflict.story_plot.empty() && !conflict.corruption_mission
            && std::any_of(conflict.tactical.players.begin(), conflict.tactical.players.end(),
                [&](const auto& row) { return row.player_id == player; }));
    };
    if (result.conflict != conflict.id || result.forces.size() != conflict.forces.size() || !takes_part(result.winner)
        || (result.retreat_player && !takes_part(*result.retreat_player)))
        return fail<TacticalReturnPlan>("tactical result does not match its conflict");
    std::map<sim::EntityId, gc::PlayerId> losses;
    for (std::size_t i = 0; i < conflict.forces.size(); ++i) {
        if (result.forces[i].id != conflict.forces[i].id) return fail<TacticalReturnPlan>("tactical return force order differs");
        if (destroyed(result.forces[i])) losses.emplace(result.forces[i].id, result.forces[i].final_blow_player);
    }
    if (conflict.layer == BattleLayer::land) for (const auto& company : companies)
        for (const auto& soldier : company.fallen)
            if (auto& killer = losses[soldier.id]; !killer) killer = soldier.killer;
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
        // #8766: a removed container takes its contents with it, as the original's removal of a flagship destroys what it
        // holds, and as the galaxy's own script despawn does. They are not casualties; a force that the battle resolved as
        // destroyed, or a rider of another carrier, keeps its own result.
        if (snapshot.movement()) {
            bool changed = true;
            while (changed) {
                changed = false;
                for (const auto& contents : snapshot.movement()->contents) if (parent_despawns.contains(contents.container))
                    for (const auto& child : contents.children) {
                        if (losses.contains(child.id) || parent_losses.contains(child.id)) continue;
                        const auto at = std::find_if(conflict.forces.begin(), conflict.forces.end(), [&](const auto& row) { return row.id == child.id; });
                        if (at != conflict.forces.end()) {
                            if (at->role == ForceRole::rider && at->carrier != contents.container && !parent_despawns.contains(at->carrier)) continue;
                            out.result.forces[static_cast<std::size_t>(at - conflict.forces.begin())].disposition = ForceDisposition::despawned;
                        }
                        changed |= parent_despawns.insert(child.id).second;
                    }
            }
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
    auto gone = gone_after_return(snapshot, out.destroyed, out.despawned);
    if (conflict.layer == BattleLayer::land && !companies.empty()) {
        regroup(out, companies, threshold, gone);
        gone.insert(gone.end(), out.regroup_losses.begin(), out.regroup_losses.end());
        std::sort(gone.begin(), gone.end());
        // WGP-104: regrouping removes a force without a kill or a casualty notice.
        for (auto& row : out.result.forces)
            if (std::binary_search(out.regroup_losses.begin(), out.regroup_losses.end(), row.id))
                row.disposition = ForceDisposition::despawned;
    }
    const auto lost = [&](const sim::EntityId id) {
        return losses.contains(id) || std::binary_search(gone.begin(), gone.end(), id);
    };
    const auto inputs = departure_inputs(snapshot, lost);
    const auto mobile_fleet = [&](const gc::Fleet& fleet) { return departs(inputs, fleet, lost); };
    bool nonwinner_retreat{};
    const auto loser = beaten_side(conflict, out.result.winner);
    // WGM-55: neither side won. Without a retreating player both sides' fleets leave; a story VICTORY counts the defender as the
    // retreating one, so the invader stays.
    const bool both_leave = !side(out.result.winner) && !out.result.retreat_player && !story_victory
        && conflict.layer == BattleLayer::space;
    // WST-134: a linked mission's resolution decides about the losing defender instead; a losing attacker still retreats.
    const bool resolved = loser == conflict.defender && linked_resolution(conflict, out.result.winner, snapshot) != LinkedResolution::none;
    if (resolved && out.result.retreat_player == loser) out.result.retreat_player.reset();
    if (!out.result.retreat_player && !resolved && conflict.layer == BattleLayer::space) {
        const bool survivor = std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(), [&](const auto& fleet) {
            return fleet.owner == loser && fleet.orbit == conflict.planet && !fleet.motion.transit && mobile_fleet(fleet);
        });
        if (survivor) { nonwinner_retreat = true; out.result.retreat_player = loser; }
    }
    // WGM-201 / WAR-57: a surface loss leaves unrelated space fleets in orbit.
    const bool retained_raid = losing_raid && std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(),
        [&](const auto& fleet) {
            // #7295: only a raid fleet in this orbit; one that aims here from elsewhere is no part of this battle.
            return fleet.owner == conflict.invader && fleet.raid_destination == conflict.planet
                && fleet.orbit == conflict.planet && !fleet.motion.transit;
        });
    if (out.result.retreat_player && side(*out.result.retreat_player) && (conflict.layer == BattleLayer::space || losing_raid))
        for (auto at = snapshot.fleets().rbegin(); at != snapshot.fleets().rend(); ++at)
        if (at->owner == *out.result.retreat_player && at->orbit == conflict.planet && !at->motion.transit
            && (!retained_raid || at->raid_destination == conflict.planet) && (!nonwinner_retreat || mobile_fleet(*at)))
            out.retreat_fleets.push_back(at->id);
    // The loser's survivors that leave with a retreating fleet are reported as retreated, as an escaped retreat does (GameSession::result).
    // WGM-99: also when no other planet exists; the departure is cancelled and the fleet stays, but the retreat is told all the same.
    if (nonwinner_retreat) for (std::size_t i = 0; i < conflict.forces.size(); ++i)
        if (conflict.forces[i].owner == *out.result.retreat_player && out.result.forces[i].disposition == ForceDisposition::survived
            && std::find(out.retreat_fleets.begin(), out.retreat_fleets.end(), conflict.forces[i].parent) != out.retreat_fleets.end())
            out.result.forces[i].disposition = ForceDisposition::retreated;
    if (conflict.layer == BattleLayer::land && !losing_raid && out.result.retreat_player) {
        // The conquest that comes first takes the beaten defender's station away.
        const auto orbit = surface_retreat_orbit(snapshot, conflict.planet, *out.result.retreat_player, gone,
            out.result.winner == conflict.invader ? std::optional(conflict.defender) : std::nullopt);
        if (!orbit) return core::Result<TacticalReturnPlan>::failure(orbit.error());
        out.surface_orbit = orbit.value();
        out.surface_base_first = !conflict.linked_mission_options.empty() && !conflict.corruption_mission;
    }
    if (both_leave) {
        for (auto at = snapshot.fleets().rbegin(); at != snapshot.fleets().rend(); ++at)
            if (at->owner == conflict.invader && at->orbit == conflict.planet && !at->motion.transit && mobile_fleet(*at))
                out.invader_retreat_fleets.push_back(at->id);
        for (std::size_t i = 0; i < conflict.forces.size(); ++i)
            if (conflict.forces[i].owner == conflict.invader && out.result.forces[i].disposition == ForceDisposition::survived
                && std::find(out.invader_retreat_fleets.begin(), out.invader_retreat_fleets.end(), conflict.forces[i].parent)
                    != out.invader_retreat_fleets.end())
                out.result.forces[i].disposition = ForceDisposition::retreated;
    }
    return core::Result<TacticalReturnPlan>::success(std::move(out));
}
core::Result<void> apply_tactical_return(gc::GalacticSession& galaxy, const ConflictRecord& conflict,
    const TacticalReturnPlan& plan, TacticalReturnState& state, const sim::PartitionExecutor& executor) {
    // #8670: the hero return may have added destroyed identities after the plan; those stay losses.
    std::vector<sim::EntityId> gone;
    for (const auto id : plan.despawned)
        if (!std::binary_search(plan.destroyed.begin(), plan.destroyed.end(), id)) gone.push_back(id);
    // WGCH-69: a script removal ends the scoring of the unit's company, so the losses must not tell a company that lost a unit this way.
    auto applied = galaxy.apply_battle_return_losses(plan.destroyed, plan.killers, gone);
    if (!applied) return applied;
    if (!gone.empty()) { applied = galaxy.apply_battle_despawns(gone); if (!applied) return applied; }
    if (auto grouped = commit_regroup(galaxy, plan); !grouped) return grouped;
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
        std::vector<gc::FleetId> live;
        for (const auto id : plan.retreat_fleets)
            if (std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& fleet) { return fleet.id == id; })) live.push_back(id);
        // #10517: a side that forfeits (nothing at the planet that can leave, a station given up) has no departure to make.
        if (surface || !live.empty()) {
            // WGM-201 / WAR-57: a losing raid leaves the orbit as well, with what it lifts, so this planet is no choice for it.
            const auto selected = retreat_destination(*snapshot, conflict.planet, *plan.result.retreat_player, surface && live.empty(),
                plan.surface_orbit, plan.surface_base_first);
            if (!selected) return core::Result<void>::failure(selected.error());
            applied = galaxy.apply_retreat_return(*plan.result.retreat_player, conflict.planet, selected.value(), surface, live);
            if (!applied) return applied;
        }
    }
    if (!plan.invader_retreat_fleets.empty()) {
        if (auto refreshed = galaxy.refresh_movement_access(executor); !refreshed) return refreshed;
        const auto snapshot = galaxy.snapshot();
        std::vector<gc::FleetId> live;
        for (const auto id : plan.invader_retreat_fleets)
            if (std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& fleet) { return fleet.id == id; }))
                live.push_back(id);
        if (!live.empty()) {
            const auto selected = retreat_destination(*snapshot, conflict.planet, conflict.invader, false);
            if (!selected) return core::Result<void>::failure(selected.error());
            applied = galaxy.apply_retreat_return(conflict.invader, conflict.planet, selected.value(), false, live);
            if (!applied) return applied;
        }
    }
    if (conflict.tactical.campaign) {
        std::erase_if(state.upgrades, [&](const auto& row) { return row.planet == conflict.planet; });
        for (const auto& upgrade : plan.result.upgrades)
            state.upgrades.push_back({conflict.planet, upgrade});
    }
    return core::Result<void>::success();
}
core::Result<void> apply_linked_resolution(gc::GalacticSession& galaxy, const ConflictRecord& conflict, const gc::PlayerId winner,
    const LinkedHeroLoss& hero_loss, const sim::PartitionExecutor& executor) {
    const auto resolution = linked_resolution(conflict, winner, *galaxy.snapshot());
    if (resolution == LinkedResolution::none) return core::Result<void>::success();
    if (resolution != LinkedResolution::destroy_ai) {
        for (const auto player : {conflict.invader, conflict.defender}) {
            if (human_player(*galaxy.snapshot(), player) != (resolution == LinkedResolution::retreat_player)) continue;
            if (auto refreshed = galaxy.refresh_movement_access(executor); !refreshed) return refreshed;
            const auto snapshot = galaxy.snapshot();
            const auto none_lost = [](sim::EntityId) { return false; };
            const auto inputs = departure_inputs(*snapshot, none_lost);
            std::vector<gc::FleetId> leaving;
            for (auto at = snapshot->fleets().rbegin(); at != snapshot->fleets().rend(); ++at)
                if (at->owner == player && at->orbit == conflict.planet && !at->motion.transit
                    && departs(inputs, *at, none_lost))
                    leaving.push_back(at->id);
            if (leaving.empty()) continue;
            const auto destination = retreat_destination(*snapshot, conflict.planet, player, false);
            if (!destination) return core::Result<void>::failure(destination.error());
            if (auto left = galaxy.apply_retreat_return(player, conflict.planet, destination.value(), false, leaving); !left) return left;
        }
        return core::Result<void>::success();
    }
    // DESTROY_AI: every fleet in orbit no human owns goes with all it holds. Its ships and transports are refunded at their
    // authored cost; a hero carried by a transport or an inner fleet returns later, a hero ship of the fleet itself does not.
    const auto snapshot = galaxy.snapshot();
    const auto* movement = snapshot->movement();
    const auto movement_type = [&](const gc::TypeId id) -> const gc::MovementType* {
        if (!movement) return nullptr;
        const auto at = std::find_if(movement->types.begin(), movement->types.end(), [&](const auto& row) { return row.type == id; });
        return at == movement->types.end() ? nullptr : &*at;
    };
    const auto records = snapshot->actor_records();
    const auto prices = snapshot->sale_types();
    const auto build_cost = [&](const gc::FleetMember& member) -> std::int64_t {
        const auto record = std::find_if(records.begin(), records.end(), [&](const auto& row) { return row.id == member.id; });
        const auto type = record == records.end() ? member.type : record->original_type;
        const auto price = std::find_if(prices.begin(), prices.end(), [&](const auto& row) { return row.type == type; });
        return price == prices.end() ? 0 : price->authored_price.trunc_to_integer();
    };
    std::set<sim::EntityId> removed;
    std::vector<ConflictForce> passengers;
    std::map<gc::PlayerId, std::int64_t> refunds;
    for (const auto& fleet : snapshot->fleets()) {
        if (fleet.orbit != conflict.planet || fleet.motion.transit || human_player(*snapshot, fleet.owner)) continue;
        for (const auto& member : fleet.members) {
            if (const auto cost = build_cost(member); cost > 0) refunds[fleet.owner] += cost;
            std::vector<gc::FleetMember> pending{member};
            while (!pending.empty()) {
                const auto holder = pending.back(); pending.pop_back();
                if (!removed.insert(holder.id).second || !movement) continue;
                const auto held = std::find_if(movement->contents.begin(), movement->contents.end(),
                    [&](const auto& row) { return row.container == holder.id; });
                if (held == movement->contents.end()) continue;
                const auto* type = movement_type(holder.type);
                for (const auto& child : held->children) {
                    if (type && (type->transport || type->fleet_container)) {
                        ConflictForce force{child.id, child.type, fleet.owner, holder.id}; force.hero = true;
                        passengers.push_back(std::move(force));
                    }
                    pending.push_back(child);
                }
            }
        }
    }
    const std::vector<sim::EntityId> leaving(removed.begin(), removed.end());
    std::sort(passengers.begin(), passengers.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    if (hero_loss) for (const auto& passenger : passengers) {
        auto companions = hero_loss(passenger, leaving);
        if (!companions) return core::Result<void>::failure(companions.error());
        removed.insert(companions.value().begin(), companions.value().end());
    }
    for (const auto& [player, cost] : refunds) {
        const auto amount = sim::math::Fixed::from_integer(cost);
        if (!amount) return core::Result<void>::failure(amount.error());
        if (auto paid = galaxy.add_credits(player, amount.value(), galaxy.credit_multiplier(player)); !paid) return core::Result<void>::failure(paid.error());
    }
    return galaxy.apply_battle_despawns(std::vector<sim::EntityId>(removed.begin(), removed.end()));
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
