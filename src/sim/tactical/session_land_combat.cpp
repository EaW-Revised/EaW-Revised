#include "../math/bounds.hpp"
#include "../math/wide.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/tactical/space.hpp"
#include "session_combat_phases.hpp"
#include "session_cmd.hpp"
#include "session_components.hpp"
#include "session_land_formation.hpp"
#include "session_land_garrison.hpp"
#include "session_land_chase.hpp"
#include "session_land_combat_internal.hpp"
#include "tactical_internal.hpp"
#include "combat_algorithms.hpp"
#include "eawr/core/tick_profile.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>

namespace eawr::sim::tactical::session_detail {
namespace {
using math::Fixed;

// LC-23: the victim supplies a world-aligned box. Bring that box into the moving body's local frame.
// The rigid inverse has the transposed axes and the negated projection of the origin on each axis.
struct Crusher {
    const detail::CombatUnit* unit{};
    math::Mat3x4 inverse{};
    detail::CullBox query{};
};

std::optional<Crusher> prepare_crusher(const detail::CombatUnit& source) {
    math::Mat3x4 inverse;
    for (std::size_t i = 0; i < 3; ++i) {
        auto& row = inverse.rows[i];
        for (std::size_t j = 0; j < 3; ++j) row[j] = source.transform.rows[j][i];
        const auto shift = math::dot(math::Vec3{row[0], row[1], row[2]}, source.position);
        if (!shift || !math::try_subtract(Fixed{}, shift.value(), row[3])) return std::nullopt;
    }
    // Bound every rotated volume with a single cube about the unit origin for the enemy collection query.
    Fixed reach;
    for (const auto& box : source.profile->crusher_boxes) {
        math::Vec3 corner;
        const auto magnitude = [](Fixed lo, Fixed hi, Fixed& out) {
            Fixed negative;
            if (!math::try_subtract(Fixed{}, lo, negative)) return false;
            out = std::max(negative, hi);
            return true;
        };
        if (!magnitude(box.min.x, box.max.x, corner.x) || !magnitude(box.min.y, box.max.y, corner.y)
            || !magnitude(box.min.z, box.max.z, corner.z)) return std::nullopt;
        const auto length = math::length(corner);
        if (!length) return std::nullopt;
        reach = std::max(reach, length.value());
    }
    const auto& at = source.position;
    detail::CullBox query;
    if (!math::try_subtract(at.x, reach, query.min.x) || !math::try_add(at.x, reach, query.max.x)
        || !math::try_subtract(at.y, reach, query.min.y) || !math::try_add(at.y, reach, query.max.y)
        || !math::try_subtract(at.z, reach, query.min.z) || !math::try_add(at.z, reach, query.max.z)) return std::nullopt;
    return Crusher{&source, inverse, query};
}

bool crush_overlap(const Crusher& crusher, const detail::CombatUnit& target) {
    const auto& shape = *target.profile->collision;
    const auto bounds = math::transform_bounds(target.transform, shape.min, shape.max);
    if (!bounds) return false;
    const auto local = math::transform_bounds(crusher.inverse, bounds.value().min, bounds.value().max);
    if (!local) return false;
    const auto& box = local.value();
    for (const auto& volume : crusher.unit->profile->crusher_boxes) {
        if (volume.min.x <= box.max.x && volume.max.x >= box.min.x
            && volume.min.y <= box.max.y && volume.max.y >= box.min.y
            && volume.min.z <= box.max.z && volume.max.z >= box.min.z) return true;
    }
    return false;
}

bool squash_permitted(const LiveUnit& unit, const AbilityTable& table) {
    const auto* profile = unit.abilities ? table.find(unit.state.type_id) : nullptr;
    if (!profile) return true;
    for (std::size_t i = 0; i < unit.abilities->slots.size() && i < profile->abilities.size(); ++i) {
        const auto flag = profile->abilities[i].modifiers.can_be_squashed;
        if (flag && !*flag && unit.abilities->slots[i].active && counts_for_mode(*profile, i)) return false;
    }
    return true;
}

// LC-27/LC-103: a limbo object (an occupant inside a garrison structure) is never a target.
bool target_alive(const detail::CombatWorld& world, const detail::CombatUnit& source,
    const detail::CombatUnit* target) {
    return target && target->profile && !target->in_duel && !target->in_limbo && target->durability && target->durability->hull > Fixed{}
        && target->profile->valid_target && target->profile->living_projectile_collision
        && world.hostile(source.owner, target->owner);
}

}

core::Result<void> Tick::land_victory_census(const std::vector<LiveUnit>& live) {
    if (impl_->victory.condition != VictoryCondition::all_enemy_units_destroyed) return core::Result<void>::success();
    std::array<std::array<std::uint64_t, max_players>, tick_partition_count> parts{};
    const auto counted = executor.execute_phase("land-victory-census", tick_partition_count, [&](std::size_t partition) {
        const auto range = partition_range(partition, live.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto& unit = live[i].state;
            if (!std::binary_search(impl_->victory.relevant_types.begin(), impl_->victory.relevant_types.end(), unit.type_id)) continue;
            const auto owner = std::lower_bound(impl_->setup.players.begin(), impl_->setup.players.end(), unit.owner,
                [](const Player& row, PlayerId id) { return row.player_id < id; });
            if (owner != impl_->setup.players.end() && owner->player_id == unit.owner)
                ++parts[partition][static_cast<std::size_t>(owner - impl_->setup.players.begin())];
        }
    });
    if (!counted) return counted;
    for (const auto& part : parts) for (std::size_t i = 0; i < impl_->setup.players.size(); ++i)
        victory_counts_[i] += part[i];
    // G-05: occupants kept off the live roster inside a host still belong to their player's force.
    for (const auto& entry : impl_->land->garrison_entries) {
        if (entry.second.phase != LandGarrisonPhase::inside && entry.second.phase != LandGarrisonPhase::waiting_exit) continue;
        for (const auto& hidden : entry.second.hidden) {
            const auto& unit = hidden.state;
            if (!std::binary_search(impl_->victory.relevant_types.begin(), impl_->victory.relevant_types.end(), unit.type_id)) continue;
            const auto owner = std::lower_bound(impl_->setup.players.begin(), impl_->setup.players.end(), unit.owner,
                [](const Player& row, PlayerId id) { return row.player_id < id; });
            if (owner != impl_->setup.players.end() && owner->player_id == unit.owner)
                ++victory_counts_[static_cast<std::size_t>(owner - impl_->setup.players.begin())];
        }
    }
    return core::Result<void>::success();
}

void Tick::land_track_owner_changes() {
    auto changes = std::move(impl_->land->owner_changes);
    impl_->land->owner_changes.clear();
    // The census already counted these objects for their new owners. Count them back first, then report each change in
    // commit order: a team's old owner reaches zero only with its last member.
    if (impl_->victory.condition == VictoryCondition::all_enemy_units_destroyed) {
        const auto& types = impl_->victory.relevant_types;
        const auto& players = impl_->setup.players;
        const auto relevant = [&](const UnitState& unit) { return std::binary_search(types.begin(), types.end(), unit.type_id); };
        const auto count_of = [&](const UnitState& unit) -> std::uint64_t* {
            const auto owner = std::lower_bound(players.begin(), players.end(), unit.owner,
                [](const Player& row, PlayerId id) { return row.player_id < id; });
            return owner != players.end() && owner->player_id == unit.owner
                ? &victory_counts_[static_cast<std::size_t>(owner - players.begin())] : nullptr;
        };
        for (const auto& change : changes) {
            auto* former = count_of(change.before);
            auto* present = count_of(change.after);
            // The report skips an object of someone outside the player list, so its census count has to stand.
            if (!former || !present) continue;
            if (relevant(change.after)) --*present;
            if (relevant(change.before)) ++*former;
        }
    }
    for (const auto& change : changes) track_victory_change(&change.before, &change.after, true);
}

core::Result<void> Tick::land_fire_flashes(const SensorField& sensing, const std::vector<CombatEvent>& combat_events,
    std::vector<FogFlash>& flashes) const {
    if (!targets_ || !targets_->world || !*targets_->world) return core::Result<void>::success();
    const auto& view = targets_->world->value();
    for (const auto& event : combat_events) {
        if (event.kind != CombatEventKind::weapon_fired) continue;
        const auto* shooter = view.find(event.shooter);
        const auto* target = view.find(event.target);
        if (shooter == nullptr || target == nullptr || !sensing.reveal_range(shooter->type_id)) continue;
        const auto* sensor = sensing.profile(shooter->type_id);
        const auto x = math::add(shooter->position.x, sensor->flash_offset.x);
        const auto y = math::add(shooter->position.y, sensor->flash_offset.y);
        if (!x || !y) return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
            "fire reveal centre exceeds the coordinate range"));
        flashes.push_back(FogFlash{target->owner, {x.value(), y.value(), shooter->position.z}, sensor->flash_radius});
    }
    return core::Result<void>::success();
}

void Tick::land_stage_quit(const PlayerQuit quit, const Player& enemy) {
    pending_quits_.push_back(quit); // LC-104 reads this before the landing service.
    // WBF-43: retain a matured winner. Otherwise the published departure tick ends the battle.
    if (pending_outcome_ && pending_outcome_->end_tick <= tick) return;
    pending_victory_event_.reset(); // A superseded same-frame countdown must not announce a competing winner.
    pending_outcome_ = BattleOutcome{VictoryCondition::intentional_quit, enemy.player_id, enemy.team_id,
        tick, invalid_entity_id, tick + 1U};
}

std::optional<PlayerId> service_domination(std::optional<LandDominationHold>& hold, const bool can_test) {
    if (!hold) return {};
    if (hold->remaining > std::numeric_limits<std::int64_t>::min()) --hold->remaining;
    if (hold->remaining > 0 || !can_test) return {};
    const auto player = hold->player;
    hold.reset();
    return player;
}

void Tick::note_domination_mark() {
    if (!pending_domination_) return;
    for (const auto seconds : domination_marks)
        if (pending_domination_->remaining == std::int64_t{seconds} * logical_frames_per_second)
            land_notices_.push_back({LandNotice::Kind::domination_mark, pending_domination_->player, {}, seconds});
}

void Tick::land_commit_victory(std::vector<Event>& events) {
    // LC-71, WFO-29: one service after income and the ordered handoffs. The shared delay starts only on registration.
    if (impl_->victory.condition == VictoryCondition::control_point_domination) {
        const auto player = service_domination(pending_domination_, !pending_outcome_);
        note_domination_mark();
        if (player && !pending_starbases_.empty()) {
            // The first surviving objective supplies a stable event/deferred-test reference, never the winner.
            const auto witness = pending_starbases_.front().unit;
            if (!hold_victory_test({TswDeferredKind::unit, *player, witness}))
                victory_unit_test(*player, witness);
            else {
                impl_->story_world = std::move(story_world_);
                impl_->tsw_world = std::move(tsw_world_);
            }
        }
        impl_->land->domination = pending_domination_;
    }
    // Publish the immutable loss history once, including G-09 losses from later pad sales.
    if (!pending_losses_.empty()) {
        auto losses = std::make_shared<std::vector<BattleLoss>>(*impl_->losses);
        losses->insert(losses->end(), pending_losses_.begin(), pending_losses_.end());
        impl_->losses = std::move(losses);
    }
    impl_->starbases = std::move(pending_starbases_);
    if (!pending_quits_.empty()) impl_->quits = std::move(pending_quits_);
    impl_->outcome = pending_outcome_;
    if (pending_victory_event_) events.push_back(*pending_victory_event_);
}

namespace {
using Judge = detail::combat_detail::UnitCombat;

struct LandScan {
    const detail::CombatUnit* found{};
    std::optional<Fixed> priority{};
};

bool turret_only(const CombatProfile& profile) {
    return profile.weapons.size() == 1 && profile.weapons.front().object_turret_required;
}

// LC-90 (R6/R7): the fog test of the target-suitability order, for the firing object's owner with the force flag
// (the AI is tested too). It reads the published mask of the previous tick, the same view the shared weapon gates
// read (visible_to_me), so a target no revealer of the owner covers is neither found nor kept nor fired at.
bool land_fogged(const detail::CombatUnit& source, const detail::CombatUnit& target) noexcept {
    return target.team != source.team && ((target.visible_to & (std::uint64_t{1} << source.player_index)) == 0U
        || (target.stealth_invisible && (!source.profile || !source.profile->target_stealth)));
}

// LC-27/29/90: autonomous acquisition and retention share the weapon test. The current pose must admit a shot,
// unless the body stands free to turn its limited turret to the target (LC-31). The priority set still supplies
// its own exclusions.
bool land_target_admitted(const detail::CombatWorld& world, const detail::CombatUnit& source,
    const detail::CombatUnit* target, Judge& judge, const bool body_turns) {
    return target_alive(world, source, target) && !land_fogged(source, *target) && judge.land_can_engage(*target, body_turns);
}

// LC-29/31: an explicit order does not compete with candidates on range or bearing.
// A modal holder still needs permission for this form and category.
bool land_order_admitted(const detail::CombatWorld& world, const detail::CombatUnit& source,
    const detail::CombatUnit* target) {
    if (!target_alive(world, source, target) || land_fogged(source, *target)) return false;
    if (!source.deployment) return true;
    if ((source.profile->attack_category_restrictions & target->profile->category_bits) != 0) return false;
    return std::any_of(source.profile->weapons.begin(), source.profile->weapons.end(), [&](const WeaponProfile& weapon) {
        return source.deployment_allows(weapon) && weapon.fires_in_mode(source.rocket_attack)
            && source.mode_allows(weapon) && (weapon.category_restrictions & target->profile->category_bits) == 0;
    });
}

// LC-102: occupants of a structure shoot farther by the data's multiplier, for the object weapon (the reach the shared fire
// gates read) and for hardpoint weapons (their fire range factor). Both are set once, before any scan reads them.
void arm_occupants(detail::CombatWorld& world, const LandOccupantFire& fire, const std::optional<Fixed>& multiplier) {
    for (const auto& shooter : fire.ids) {
        const auto unit = std::lower_bound(world.units.begin(), world.units.end(), shooter.id,
            [](const detail::CombatUnit& row, const EntityId id) { return row.id < id; });
        if (unit == world.units.end() || unit->id != shooter.id) continue;
        unit->in_limbo = true;
        unit->fires_from_garrison = true;
        if (!multiplier || multiplier->raw() == Fixed::scale) continue;
        Fixed grown;
        if (const auto base = unit->attack_distance(); base && math::try_multiply(*base, *multiplier, grown))
            unit->ability_attack_range = grown;
        if (math::try_multiply(unit->fire_range, *multiplier, grown)) unit->fire_range = grown;
    }
}

// LC-29/LC-30: the new-target scan over this step's candidate gatherer. Players are visited
// from one keyed random start; each hostile player's best candidate is chosen by the target comparison (Judge::better)
// against the best so far, stopping early on the held target at priority exactly 1.0. A later player's best
// overwrites an earlier one's, as in the shared space scan (combat_targeting.cpp).
LandScan land_scan(const detail::CombatWorld& world, const detail::CombatUnit& source, Judge& judge,
    const EntityId held, const Fixed radius, CombatRandom& random, const bool body_turns) {
    LandScan result;
    const auto authored = source.attack_distance(); // WRA-03/LC-102: active mode or occupant multiplier
    if (!authored || world.players.empty()) return result;
    const auto range = *authored;
    // Expand the broad phase by loaded target geometry; the narrow phase retains WWP-20's planar range.
    // LC-29: the squad's reach runs from its position to a target squad's, plus a margin; the index holds the soldiers.
    const auto origin = source.squad_position.value_or(source.position);
    Fixed reach;
    if (!math::try_add(range, radius, reach) || !math::try_add(reach, detail::land_squad_reach_margin, reach)
        || !math::try_add(reach, world.squad_spread, reach)) return result;
    const auto count = world.players.size();
    auto index = static_cast<std::size_t>(random.uniform(0, static_cast<std::uint32_t>(count - 1U)));
    const detail::CombatUnit* found = nullptr;
    std::optional<Fixed> carried;
    for (std::size_t visit = 0; visit < count; ++visit) {
        const auto& player = world.players[index];
        index = (index + 1U) % count;
        if (!world.hostile(source.owner, player.player_id)) continue;
        const detail::CombatUnit* best = nullptr;
        bool stop = false;
        // Candidates are judged in ascending ID, so an exact tie keeps the lowest ID (LC-29: equal distance keeps
        // the first); the cull-tree order of the original has no counterpart here.
        auto ids = world.index.range(origin, reach, RangeMetric::planar, player.player_id);
        std::sort(ids.begin(), ids.end());
        for (const auto id : ids) {
            const auto* candidate = world.find(id);
            if (!land_target_admitted(world, source, candidate, judge, body_turns) || candidate->opportunity_fire_prevented) continue; // POF-02
            // LC-28: a set exclusion leaves the candidate with no priority, so it is not a target.
            const auto priority = judge.priority(*candidate);
            if (!priority || !judge.better(*candidate, priority, best, carried)) continue;
            best = candidate;
            carried = priority;
            if (candidate->id == held && priority->raw() == Fixed::scale) { stop = true; break; }
        }
        if (best != nullptr) found = best;
        if (stop) break;
    }
    result.found = found;
    result.priority = carried;
    return result;
}
}

const detail::CombatUnit* land_order_target(const detail::CombatWorld& world,
    const detail::CombatUnit& leader, EntityId target) {
    const auto* physical = world.resolve_target(world.find(target), leader.position);
    return land_order_admitted(world, leader, physical) ? physical : nullptr;
}

std::optional<math::Vec3> land_squad_position(const LandSession& land, const LandMovingSquad& squad, const TypeId type) {
    if (!squad.has_formation || squad.generic_team) return std::nullopt;
    const auto flight = land.member_clearance.find(type);
    if (flight != land.member_clearance.end() && flight->second.flying) return std::nullopt;
    // On the ground there: a grenade's reach depends on the height it is thrown from (LC-29).
    return math::Vec3{squad.position.x, squad.position.y,
        land.occupancy.terrain().height_at(squad.position.x, squad.position.y).value_or(Fixed{})};
}

core::Result<void> land_squad_reach(detail::CombatWorld& world, const LandSession& land) {
    world.squad_reach = true;
    const auto squads = land.movement.squads();
    const auto unit_of = [&](const EntityId id) -> detail::CombatUnit* {
        const auto found = std::lower_bound(world.units.begin(), world.units.end(), id,
            [](const auto& row, const EntityId key) { return row.id < key; });
        return found != world.units.end() && found->id == id ? &*found : nullptr;
    };
    struct Box { Fixed low_x{}, low_y{}, high_x{}, high_y{}; bool used{}; }; // from the origin, the squad position
    std::vector<Box> boxes(squads.size());
    motion_detail::Calc calc;
    for (const auto& member : land.movement.members()) {
        auto* unit = unit_of(member.object);
        if (unit == nullptr) continue;
        unit->in_duel = land.duel(member.object) != nullptr;
        unit->fixed_gun_yaw = math::wrap_turn(calc.sub(member.facing, member.hull_facing()));
        unit->squad_position = land_squad_position(land, squads[member.squad], unit->type_id);
        if (!unit->squad_position) continue;
        // The sum of both axes bounds the distance.
        world.squad_spread = std::max(world.squad_spread, calc.add(calc.abs(calc.sub(unit->position.x, unit->squad_position->x)),
            calc.abs(calc.sub(unit->position.y, unit->squad_position->y))));
        auto& box = boxes[member.squad];
        box.used = true;
        box.low_x = std::min(box.low_x, calc.sub(member.slot.x, member.hard_x));
        box.high_x = std::max(box.high_x, calc.add(member.slot.x, member.hard_x));
        box.low_y = std::min(box.low_y, calc.sub(member.slot.y, member.hard_y));
        box.high_y = std::max(box.high_y, calc.add(member.slot.y, member.hard_y));
    }
    for (std::size_t i = 0; i < squads.size(); ++i) {
        auto* wrapper = boxes[i].used ? unit_of(squads[i].object) : nullptr;
        if (wrapper == nullptr) continue;
        const auto x = Fixed::from_raw(calc.sub(boxes[i].high_x, boxes[i].low_x).raw() / 2);
        const auto y = Fixed::from_raw(calc.sub(boxes[i].high_y, boxes[i].low_y).raw() / 2);
        wrapper->formation_footprint = TargetFootprint{wrapper->type_id, calc.length(x, y), x, y, std::nullopt, std::nullopt};
    }
    if (!calc.ok()) return core::Result<void>::failure(calc.error("land squad reach"));
    // LBS-05: the raised domes, from the state the shield service committed this tick.
    world.domes.clear();
    for (const auto& row : land.base_shields) {
        if (row.state != session_detail::land_shield_up) continue;
        const auto* unit = unit_of(row.object);
        if (unit == nullptr || unit->profile == nullptr || !unit->profile->dome) continue;
        world.domes.push_back({static_cast<std::uint32_t>(unit - world.units.data()), row.upgraded});
    }
    return core::Result<void>::success();
}

LandDeployAttack land_deploy_attack(const detail::CombatWorld& world, EntityId member, EntityId target,
    const std::uint32_t hardpoint) {
    const auto* source = world.find(member);
    if (!source || !source->profile || !source->combat || !source->deployment) return LandDeployAttack::refused;
    auto preview = *source;
    preview.fire_form = detail::CombatUnit::FireForm::deployed;
    const auto* physical = world.resolve_target(world.find(target), preview.position);
    // The order's own hardpoint decides its reach, as it will at the shot.
    auto ordered = *source->combat;
    ordered.attack_target = physical ? physical->id : invalid_entity_id;
    ordered.attack_hardpoint = hardpoint;
    ordered.direct = true;
    preview.combat = &ordered;
    Judge judge(world, preview);
    // A gun of either form can be the reason to go: Dark Trooper III's body gun fires packed, its mounts fire deployed.
    auto packed = preview;
    packed.fire_form = detail::CombatUnit::FireForm::mobile;
    const bool deployed = land_order_admitted(world, preview, physical);
    if ((!deployed && !land_order_admitted(world, packed, physical)) || !judge.visible_to_me(*physical)) return LandDeployAttack::refused;
    if (!judge.in_immobile_reach(*physical)) return LandDeployAttack::walk;
    return deployed && judge.land_can_engage(*physical) ? LandDeployAttack::engage : LandDeployAttack::refused;
}

core::Result<detail::ProjectileStep> land_projectile_contact(const LandTerrain& terrain, detail::ProjectileStep flight,
    std::vector<Fixed>* const crossings) {
    // Query only as far as the first object contact. An exact endpoint contact belongs to the object.
    const auto end = flight.hit ? flight.contact : flight.projectile.position;
    const auto ground = terrain.segment_intersection(flight.from, end, {}, crossings);
    if (ground.status == LandSegmentStatus::overflow)
        return core::Result<detail::ProjectileStep>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
            "land projectile terrain intersection overflow"));
    if (ground.status == LandSegmentStatus::hit && ground.point
        && (!flight.hit || (ground.fraction < Fixed::from_raw(Fixed::scale) && *ground.point != flight.contact))) {
        flight.hit.reset(); flight.dome = false; flight.expired = true;
        flight.contact = *ground.point; flight.projectile.position = *ground.point;
        flight.expiry_reason = ProjectileExpiryReason::ground_contact;
    }
    return core::Result<detail::ProjectileStep>::success(std::move(flight));
}

namespace {
// RCC-016: the console kills what the player selected or named. A squad's command root has no hull, so it stands for its bodies;
// a body named beside its squad is hit once. A root without bodies stays, and is refused as it is for a script's order.
std::vector<EntityId> land_console_targets(const LandSession& land, const std::vector<EntityId>& named) {
    const auto squads = land.movement.squads();
    std::vector<EntityId> targets;
    for (const auto id : named) {
        const auto squad = std::find_if(squads.begin(), squads.end(), [id](const auto& row) { return row.object == id; });
        const auto before = targets.size();
        if (squad != squads.end())
            for (const auto& member : land.movement.members())
                if (member.squad == static_cast<std::size_t>(squad - squads.begin())) targets.push_back(member.object);
        if (targets.size() == before) targets.push_back(id);
    }
    std::sort(targets.begin(), targets.end());
    targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
    return targets;
}
} // namespace

core::Result<void> Tick::land_object_commands(const std::vector<LandObjectCommand>& object_commands) {
    auto& land = *impl_->land;
    tracked_->rebuilt.emplace();
    tracked_->tracking.emplace();
    staging_->arrived_squadrons.emplace();
    PlanLanes lanes(*this);
    auto& targets = *tracked_->staged;
    for (const auto& hit : land.attack_hits) {
        const auto target = targets.find(hit.target);
        if (target == targets.end() || !target->second.durability) continue;
        const auto* health = impl_->health_profile(target->second);
        // DG-40, TL-03: an ability's damage is ordinary damage. Protection blocks it whole.
        if (!health || target->second.script_invulnerable || health->scenario_invulnerable) continue;
        if (hit.flame && land.content.burning.contains(target->second.state.type_id)) {
            // LR11-38: the igniting hit deals nothing and restores full health. A burning unit takes no more flame.
            if (land.burning(hit.target, target->second.state.type_id, land.ongoing_effects)) continue;
            target->second.durability->hull = health->max_hull;
            CombatRandom random(impl_->setup.seed, tick, hit.target, land_burning_slot);
            const auto burn = random.uniform(0, land_burn_interval - 1), run = random.uniform(0, land_burn_interval - 1);
            land.ongoing_effects.emplace_back(LandBurning{hit.target, tick + burn, tick + run, false});
            continue;
        }
        const DamagePayload damage{hit.amount};
        const PlayerCommand source{{tick, hit.owner, 0}, {hit.target}, damage};
        auto projectile = hit.projectile;
        if (projectile) {
            projectile->defense = math::Fixed::from_raw(impl_->concentrate_defense(target->second, targets, *staging_->ledgers).raw()
                + (target->second.arrival_vulnerable_until ? impl_->economy.vulnerability.raw() : 0)); // LR5-22
            const auto shooter = targets.find(projectile->source);
            const auto mode = shooter == targets.end() ? math::Fixed::from_raw(math::Fixed::scale)
                                                       : shooter->second.cause_damage_mode;
            const auto caused = impl_->caused_damage(mode, hit.owner);
            if (!caused) return core::Result<void>::failure(caused.error());
            projectile->cause_damage_multiplier = caused.value();
        }
        if (auto applied = lanes.scripted_damage(source, &damage, hit.target, health,
                projectile ? &*projectile : nullptr, hit.kind); !applied) return applied;
    }
    land.attack_hits.clear();
    for (const auto& entry : object_commands) {
        if (const auto* death = std::get_if<LandPayloadDeath>(&entry)) {
            // WLAB-62/63, LR11-09: consume the body exactly once, even under damage
            // protection. A projectile or earlier blast may already have removed it.
            const auto victim = targets.find(death->target);
            if (victim == targets.end()) continue;
            const auto& state = victim->second.state;
            impacts_->events->push_back(destruction_event(tick, EventKind::unit_destroyed, state, 0, death->owner));
            impacts_->killed->push_back(state);
            impl_->adjust_owned(state, false);
            targets.erase(victim);
            continue;
        }
        const auto& command = std::get<PlayerCommand>(entry);
        if (const auto* protection = std::get_if<ScriptInvulnerablePayload>(&command.payload)) {
            // TL-03: idempotent, no expiry. A squad passes the flag to each live member.
            const auto apply = [&](EntityId id) {
                const auto found = targets.find(id);
                if (found != targets.end()) found->second.script_invulnerable = protection->enabled;
            };
            const auto squads = land.movement.squads();
            for (const auto id : command.units) {
                apply(id);
                for (const auto& member : land.movement.members())
                    if (squads[member.squad].object == id) apply(member.object);
            }
            continue;
        }
        const auto console = command.debug ? land_console_targets(land, command.units) : std::vector<EntityId>{};
        if (battle_heal(command.payload)) {
            bool healed = false;
            for (const auto id : console)
                if (const auto found = targets.find(id); found != targets.end()) healed = heal_fully(found->second) || healed;
            if (!healed) impacts_->events->push_back(Event{tick, EventKind::order_rejected, command.key.player_id, command.key.sequence,
                command.units.front(), OrderKind::battle_cheat, RejectReason::unit_not_live});
            continue;
        }
        for (const auto id : command.debug ? console : command.units) {
            const auto found = targets.find(id);
            if (const auto* damage = std::get_if<DamagePayload>(&command.payload)) {
                const auto* health = found != targets.end() && found->second.durability
                    ? impl_->health_profile(found->second) : nullptr;
                // WLAB-34: explicit damage bypasses projectile collision. A contained
                // passenger has no separate damage target until the host releases it.
                const bool passenger = std::any_of(land.ongoing_effects.begin(), land.ongoing_effects.end(), [&](const auto& effect) {
                    const auto* theft = std::get_if<LandVehicleTheft>(&effect);
                    return theft && theft->thief == id;
                });
                const auto reason = found == targets.end() ? RejectReason::unit_not_live
                    : !health || passenger ? RejectReason::not_damageable
                    : !damage_target_valid(*health, damage->hardpoint) ? RejectReason::hardpoint_invalid : RejectReason::none;
                impacts_->events->push_back(Event{tick, reason == RejectReason::none ? EventKind::order_accepted
                    : EventKind::order_rejected, command.key.player_id, command.key.sequence, id, OrderKind::damage, reason});
                if (reason == RejectReason::none) {
                    if (auto applied = lanes.scripted_damage(command, damage, id, health); !applied) return applied;
                }
                continue;
            }
            if (found == targets.end()) continue;
            auto& unit = found->second;
            if (const auto* change = std::get_if<ScriptChangeOwnerPayload>(&command.payload)) {
                // Only capturable static roots have mutable ownership in land checkpoints.
                const auto root = land.static_roots.find(id);
                if (root == land.static_roots.end() || !impl_->economy.pads.point(unit.state.type_id)) continue;
                if (auto changed = lanes.scripted_change_owner(*change, {id}); !changed) return changed;
                root->second.owner = unit.state.owner;
                land.bindings.at(id).second = unit.state.owner;
            } else if (const auto* capture = std::get_if<ScriptCaptureDisablePayload>(&command.payload)) {
                auto view = unit.script_view.value_or(ScriptViewState{});
                if (capture->disable) {
                    if (view.capture_disable_count != std::numeric_limits<std::uint32_t>::max()) ++view.capture_disable_count;
                } else if (view.capture_disable_count != 0) {
                    --view.capture_disable_count;
                }
                unit.script_view = view.any() ? std::optional(view) : std::nullopt;
            } else if (const auto* behavior = std::get_if<ScriptEnableBehaviorPayload>(&command.payload)) {
                if (impl_->has_reveal_service(unit.state.type_id)) switch_reveal_service(unit, behavior->enabled, false);
            } else if (const auto* spawn = std::get_if<ScriptGarrisonSpawnPayload>(&command.payload)) {
                const bool enable = spawn->enabled && !unit.state.garrison_enabled;
                unit.state.garrison_enabled = spawn->enabled;
                if (!enable || !impl_->economy.player(unit.state.owner)) continue;
                for (const auto& row : land.content.starting_garrisons) {
                    if (row.type != unit.state.type_id) continue;
                    if (row.count > max_units - land_rewards_.size())
                        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::resource_limit,
                            "land script garrison exceeds unit budget"));
                    // WLEN-57: materialize through the company creation service this tick. These
                    // entries never wait for transport, occupy the purchase pool or cross a save.
                    for (std::uint32_t n = 0; n < row.count; ++n)
                        land_rewards_.push_back({unit.state.owner, row.company, unit.state.position});
                }
            }
        }
    }
    return core::Result<void>::success();
}

// WLAB-83: every frame a unit a conversion blast turned loses its maximum hull over its die time, the share varied by up
// to a tenth either way with one keyed draw. The loss goes straight to the hull (no shield, armor, mode or protection
// stage) and has no source, so its death credits no player. Set_Cannot_Be_Killed keeps the unit at max(1, hull before).
void Tick::land_converted_attrition() {
    auto& land = *impl_->land;
    if (land.content.conversion_blasts.empty() || damage_blocked()) return;
    auto& targets = *tracked_->staged;
    for (const auto id : land_blast_marks(land.ongoing_effects)) {
        const auto unit = targets.find(id);
        if (unit == targets.end() || !unit->second.durability || land.garrison_hiding(id)) continue;
        auto& hull = unit->second.durability->hull;
        const auto* health = impl_->health_profile(unit->second);
        if (!health || hull.raw() <= 0) continue;
        const auto authored = land.content.converted_die_seconds.find(unit->second.state.type_id);
        const auto seconds = authored != land.content.converted_die_seconds.end() ? authored->second
                                                                                  : Fixed::from_raw(land_converted_die_seconds_default * Fixed::scale);
        Fixed per_second;
        if (seconds.raw() <= 0 || !math::try_divide(health->max_hull, seconds, per_second)) continue;
        const auto share = per_second.raw() / static_cast<std::int64_t>(logical_frames_per_second);
        if (share <= 0) continue;
        CombatRandom roll(impl_->setup.seed, tick, id, land_converted_decay_slot);
        const auto amount = share + roll.symmetric_raw(share / 10);
        if (amount <= 0) continue;
        const auto before = hull;
        hull = Fixed::from_raw(std::max<std::int64_t>(hull.raw() - amount, 0));
        if (hull.raw() > 0) continue;
        if (unit->second.script_view && unit->second.script_view->cannot_be_killed) { // SCK-01
            hull = std::max(before, Fixed::from_raw(Fixed::scale));
            continue;
        }
        const auto& state = unit->second.state;
        impacts_->events->push_back(destruction_event(tick, EventKind::unit_destroyed, state));
        impacts_->killed->push_back(state);
        impl_->adjust_owned(state, false);
        targets.erase(unit);
    }
}

// Advance once per logical service, independent of how many weapons or targets are tried.
LandWeaponClock advance_weapon_clock(const CombatProfile& profile, const LandMovingMember* member,
    const LandWeaponClock* previous, std::uint64_t tick, std::uint64_t seed, EntityId id, bool tracking) {
    using Rig = LandWeaponAnimation;
    const auto& rig = *profile.land_rig.data;
    const auto one = Fixed::from_raw(Fixed::scale);
    auto clock = previous ? *previous : LandWeaponClock{};
    const bool fresh = clock.last_shot && tick == clock.last_shot;
    const auto old_variant = clock.variant;
    if (fresh && !rig.further_attacks.empty())
        clock.variant = static_cast<std::uint8_t>(CombatRandom(seed, tick - 1, id, land_attack_variant_slot)
            .uniform(0, static_cast<std::uint32_t>(rig.further_attacks.size())));
    const auto product = [](Fixed a, Fixed b) {
        Fixed result;
        return math::try_multiply(a, b, result) ? result : Fixed{};
    };
    Fixed turn_fraction{};
    const auto rate = [&](std::uint8_t kind, std::uint8_t variant) {
        auto step = Fixed::from_raw(rig.sequence(kind, variant).fps.raw() / logical_frames_per_second);
        if (member && (kind == Rig::move || kind == Rig::walk || kind == Rig::start)) {
            const auto speed = kind == Rig::start ? member->profile.maximum_speed
                : std::max(member->speed, product(turn_fraction, member->profile.maximum_speed));
            const auto authored = kind == Rig::walk ? rig.walk_speed : rig.movement_speed;
            const auto limit = authored > Fixed{} ? product(authored, profile.land_speed_factor)
                : Fixed::from_raw(member->profile.maximum_speed.raw() / logical_frames_per_second);
            if (limit > Fixed{}) {
                if (const auto ratio = math::divide(Fixed::from_raw(speed.raw() / logical_frames_per_second), limit))
                    step = product(step, ratio.value());
            }
        }
        // The clip player advances in 1/1024-frame steps.
        constexpr auto quantum = Fixed::scale / 1024;
        const auto units = step.raw() / quantum;
        const auto up = units < std::numeric_limits<std::int64_t>::max() / quantum && step.raw() % quantum >= quantum / 2;
        return Fixed::from_raw((units + up) * quantum);
    };
    const auto advance = [&](std::uint8_t kind, std::uint8_t variant, Fixed at, Fixed step) {
        const auto period = static_cast<std::int64_t>(rig.sequence(kind, variant).frames) * Fixed::scale;
        if (!period) return Fixed{};
        const auto next_frame = at.raw() + step.raw() % period;
        if (kind == Rig::attack || kind == Rig::start || (kind >= Rig::stop1 && kind <= Rig::stop4))
            return Fixed::from_raw(std::min(next_frame, period - Fixed::scale));
        return Fixed::from_raw(next_frame % period);
    };
    bool stance_ended = false;
    if (previous) {
        clock.cursor = advance(clock.clip, old_variant, clock.cursor, clock.step);
        if (clock.clip == Rig::attack_idle && rig.clips[Rig::attack_idle].frames) {
            const auto period = static_cast<std::int64_t>(rig.clips[Rig::attack_idle].frames) * Fixed::scale;
            stance_ended = clock.step.raw() >= period || clock.cursor < previous->cursor
                || clock.cursor.raw() >= period - Fixed::scale;
        }
        if (clock.blend > Fixed{} && clock.blend_ticks > Fixed{}) {
            clock.prior = advance(clock.outgoing, clock.prior_variant, clock.prior, clock.prior_step);
            const auto decrement = math::divide(one, std::max(one, clock.blend_ticks)).value();
            clock.blend = Fixed::from_raw(std::max<std::int64_t>(0, clock.blend.raw() - decrement.raw()));
        }
    }
    std::uint8_t next = Rig::idle;
    if (member) {
        auto delta = member->facing.raw() - (previous ? previous->facing.raw() : member->facing.raw());
        if (delta > Fixed::scale / 2) delta -= Fixed::scale;
        if (delta < -Fixed::scale / 2) delta += Fixed::scale;
        clock.facing = member->facing;
        const auto turn = member->profile.turn_rate.raw() / logical_frames_per_second;
        if (turn > 0) turn_fraction = Fixed::from_ratio(std::min(std::abs(delta), turn), turn).value();
        if (member->flying()) {
            // LR6-22. Use the same signed turn fraction and return to level even without a clip.
            const auto limit = std::max(Fixed{}, rig.bank_limit);
            const auto amount = std::max(Fixed{}, product(rig.roll_rate, profile.land_speed_factor));
            const auto fraction = turn > 0 && std::abs(delta) * 36000 > Fixed::scale
                ? Fixed::from_ratio(std::clamp(delta, -turn, turn), turn).value() : Fixed{};
            const auto change = fraction == Fixed{} ? std::clamp(clock.roll.raw(), -amount.raw(), amount.raw())
                : math::multiply(fraction, amount).value().raw();
            Fixed rolled;
            if (math::try_subtract(clock.roll, Fixed::from_raw(change), rolled))
                clock.roll = Fixed::from_raw(std::clamp(rolled.raw(), -limit.raw(), limit.raw()));
        }
        switch (member->state) {
        case LandWalkState::starting: next = Rig::start; break;
        case LandWalkState::moving: next = Rig::move; break;
        case LandWalkState::stopping:
            if (member->walker.variant && member->walker.variant <= 4)
                next = static_cast<std::uint8_t>(Rig::stop1 + member->walker.variant - 1);
            else if (member->speed > Fixed{}) next = Rig::move;
            break;
        case LandWalkState::turning:
            if (member->walker.pivot.clip && member->walker.pivot.clip <= 10)
                next = static_cast<std::uint8_t>(Rig::left_begin + member->walker.pivot.clip - 1);
            else next = delta > 0 ? Rig::left : Rig::right;
            break;
        default: break;
        }
    }
    if (member && member->speed > Fixed{} && next >= Rig::left_begin && next <= Rig::right_end) next = Rig::move;
    const auto stride = [](std::uint8_t kind) { return kind == Rig::move || kind == Rig::walk; };
    if (member && next == Rig::move && !member->profile.walk_transition && rig.clips[Rig::walk].frames) {
        // WLAN-03: a blend in progress keeps its destination gait.
        if (stride(clock.clip) && clock.blend > Fixed{}) next = clock.clip;
        else if (member->speed < product(member->profile.maximum_speed, profile.land_walk_cutoff)) next = Rig::walk;
    }
    // UA-04, WLAN-16/18. The first draw in the animation stream belongs
    // to the shot variant. Stance draws never perturb weapon or scan draws.
    CombatRandom animation(seed, tick, id, land_attack_variant_slot);
    const bool stance = !rig.overlay && next == Rig::idle && rig.clips[Rig::attack_idle].frames;
    if (stance) {
        static_cast<void>(animation.uniform(0, 1));
        if (tracking) clock.relax_frames = 90U + animation.uniform(0, logical_frames_per_second);
        else if (clock.relax_frames) --clock.relax_frames;
    }
    if (!rig.overlay && next == Rig::idle) {
        const auto& attack = rig.sequence(Rig::attack, clock.variant);
        if (attack.frames && (fresh || (clock.clip == Rig::attack &&
                clock.cursor.raw() < static_cast<std::int64_t>(attack.frames - 1U) * Fixed::scale)))
            next = Rig::attack;
        else if (stance) {
            const bool holding = clock.clip == Rig::attack_idle;
            if ((tracking && (holding || clock.clip == Rig::attack || clock.blend == Fixed{}))
                || (holding && (!stance_ended || clock.relax_frames))
                || (clock.clip == Rig::attack && clock.relax_frames)) next = Rig::attack_idle;
        }
    }
    if (!rig.clips[next].frames) next = Rig::idle;
    if (clock.clip != next || (next == Rig::attack && fresh)) {
        clock.prior_variant = old_variant;
        clock.outgoing = clock.clip;
        clock.prior = clock.cursor;
        clock.prior_step = clock.step;
        clock.cursor = {};
        if (stride(next) && stride(clock.outgoing) && rig.clips[clock.outgoing].frames) {
            // Transfer the active fraction to a whole frame of the incoming clip.
            std::uint64_t high{}, low{}, remainder{};
            math::detail::multiply_64(static_cast<std::uint64_t>(clock.prior.raw()), rig.clips[next].frames, high, low);
            const auto period = static_cast<std::uint64_t>(rig.clips[clock.outgoing].frames) * Fixed::scale;
            const auto frame = math::detail::divide_128(high, low, period, remainder);
            clock.cursor = Fixed::from_integer(static_cast<std::int64_t>(frame)).value();
        } else if (stride(next) && member && !member->profile.walk_transition && rig.clips[next].frames) {
            const auto span = static_cast<std::uint64_t>(rig.clips[next].frames) * 1024;
            const auto start = (id * 2654435761ULL) % span;
            clock.cursor = Fixed::from_raw(static_cast<std::int64_t>(start) * (Fixed::scale / 1024));
        }
        clock.clip = next;
        // UA-04: a settled attack stance blends into a new shot in 0.1 s, otherwise 0.4 s.
        clock.blend_ticks = next == Rig::attack
            ? Fixed::from_integer(clock.outgoing == Rig::attack_idle && clock.blend == Fixed{} ? 3 : 12).value()
            : profile.land_blend_ticks;
        if (next == Rig::start || (next >= Rig::stop1 && next <= Rig::stop4))
            clock.blend_ticks = Fixed::from_integer(6).value();
        else if (member && member->profile.walk_transition && next == Rig::move) clock.blend_ticks = {};
        else if (stride(next) && stride(clock.outgoing)) clock.blend_ticks = profile.land_move_blend_ticks;
        else if (next == Rig::attack_idle) {
            // While still tracking, a completed attack returns directly to stance.
            clock.blend_ticks = tracking && clock.outgoing == Rig::attack ? Fixed{}
                : Fixed::from_raw(animation.uniform(6 * Fixed::scale, 45 * Fixed::scale / 2));
        } else if (next == Rig::idle && (clock.outgoing == Rig::attack_idle || clock.outgoing == Rig::attack))
            clock.blend_ticks = Fixed::from_integer(12).value();
        // WLAN-06: the player clears the outgoing blend for any nonpositive duration.
        clock.blend_ticks = std::max(Fixed{}, clock.blend_ticks);
        clock.blend = previous && clock.blend_ticks > Fixed{} && rig.clips[clock.outgoing].frames ? one : Fixed{};
    }
    clock.step = rate(next, clock.variant);
    if (member && next == Rig::start) {
        const auto elapsed = std::max<std::int64_t>(0, member->transition_frame.raw()
            - (member->walker.steps[0] > Fixed{} ? Fixed::scale : 0));
        clock.cursor = product(Fixed::from_raw(elapsed), clock.step);
    }
    if (member && next >= Rig::left_begin && next <= Rig::right_end && member->walker.pivot.clip) {
        const auto& pivot = member->walker.pivot;
        const auto speed = rig.pivot_speed > Fixed{} ? rig.pivot_speed : one;
        clock.cursor = product(product(Fixed::from_integer(pivot.elapsed).value(), clock.step), speed);
    }
    if (member && ((next == Rig::move && member->walker.steps[0] > Fixed{}) ||
            (next >= Rig::stop1 && next <= Rig::stop4))) clock.cursor = member->walker.cursor;
    return clock;
}
// LC-26/27/30, LC-33/34: authored Tactical_Health, Armor_Type, Shield_Armor_Type,
// Shield_Points, Damage_Type, Projectile_Types, Projectile_Damage,
// Projectile_Fire_Recharge_Seconds, Projectile_Fire_Pulse_Count,
// Projectile_Fire_Pulse_Delay_Seconds, Targeting_Max_Attack_Distance,
// Targeting_Min_Attack_Distance, Ranged_Target_Z_Adjust, Targeting_Fire_Inaccuracy,
// Collidable_By_Projectile_Living, Is_Valid_Target, Attack_Category_Restrictions,
// CategoryMask flow through the copied combat world, shared weapon and shared damage driver.
core::Result<void> Tick::land_combat(std::vector<LiveUnit>& live,
    const std::vector<std::pair<EntityId, math::Vec3>>& starts,
    const std::vector<LandObjectCommand>& object_commands, std::vector<EntityId>& unloaded,
    std::vector<Event>& events, std::vector<CombatEvent>& combat_events, std::span<const EntityId> flares) {
    if (object_commands.empty() && impl_->land->attack_hits.empty() && impl_->combat.profiles.empty() && impl_->projectiles.empty()) return core::Result<void>::success();
    auto& land = *impl_->land;
    gather_.emplace(); gather_->tick_work.emplace();
    auto& moving = gather_->moving.emplace(std::move(live));
    // LC-101: the occupants of structures stay armed; they join the combat world as limbo shooters at their host.
    const auto occupants = land_garrison_splice_occupants(land, moving);
    targets_.emplace();
    auto& built = targets_->world.emplace(impl_->combat_world(moving, starts, tick, executor, cease_fire_));
    if (!built) return core::Result<void>::failure(built.error());
    auto& world = built.value();
    if (auto marked = land_squad_reach(world, land); !marked) return marked;
    if (const auto weather = land_weather_in_force(land.environment.weather)) {
        const auto& accuracy = land.content.weather_effects.accuracy;
        std::array<Fixed, shot_category_count> scatter{};
        bool changed = false;
        for (std::size_t i = 0; i < scatter.size(); ++i) {
            // base + base x (1 - m). A radius counts by its size: a modifier above two would only turn its sign.
            const auto factor = 2 * Fixed::scale - accuracy[i][static_cast<std::size_t>(*weather)].raw();
            scatter[i] = Fixed::from_raw(factor < 0 ? -factor : factor);
            changed = changed || factor != Fixed::scale;
        }
        if (changed) {
            world.weather_scatter = scatter;
            world.weather_immune = impl_->weatherproof_players(moving);
        }
    }
    // WLAB-34: a thief in a vehicle neither shoots nor intercepts projectiles.
    for (const auto& effect : land.ongoing_effects) {
        const auto* theft = std::get_if<LandVehicleTheft>(&effect);
        if (!theft) continue;
        const auto unit = std::lower_bound(world.units.begin(), world.units.end(), theft->thief,
            [](const auto& row, EntityId id) { return row.id < id; });
        if (unit != world.units.end() && unit->id == theft->thief) {
            unit->in_limbo = true;
            unit->hold_fire = true;
        }
    }
    arm_occupants(world, occupants, land.content.garrisoned_range_multiplier);
    // DG-30: projectile flight reads the persistent per-player collection, committed serially in ascending
    // ID from boxes the workers fill into their own slots. Land target scans use the spatial index
    // directly, so only the projectile collection (and its checkpointed history) is kept.
    struct CrushContact { EntityId source, victim; Fixed facing; };
    std::array<std::vector<CrushContact>, tick_partition_count> crush_contacts;
    auto& projectile_collection = targets_->projectile_collection.emplace(impl_->projectile_collection);
    if (impl_->durability.damage && !world.units.empty()) {
        std::vector<std::optional<detail::CollectionTrees::Member>> boxes(moving.size());
        std::vector<std::optional<core::Diagnostic>> box_errors(moving.size());
        core::tick_profile::Scope phase("land-collection-boxes");
        const auto boxed = executor.execute_phase("land-collection-boxes", tick_partition_count, [&](std::size_t partition) {
            const auto range = partition_range(partition, moving.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto* profile = world.units[i].profile;
                if (profile == nullptr || world.units[i].in_limbo || !profile->living_projectile_collision
                    || !profile->collision) continue;
                auto member = impl_->collection_member(moving[i], true);
                if (!member) {
                    box_errors[i] = detail::diagnostic(diagnostic_codes::worker_failure,
                        "tick " + std::to_string(tick) + " unit " + std::to_string(moving[i].state.entity_id) + ": "
                            + member.error().message);
                    continue;
                }
                boxes[i] = member.value();
            }
        });
        if (!boxed) return boxed;
        for (auto& error : box_errors) if (error) return core::Result<void>::failure(std::move(*error));
        std::vector<detail::CollectionTrees::Member> collidables;
        collidables.reserve(moving.size());
        for (const auto& box : boxes) if (box) collidables.push_back(*box);
        projectile_collection.update(collidables, tick);
        // LC-23..25. Partition by mover, then commit in member and player order. Even overlapping
        // boxes on the same crusher give a victim only one hit in a service.
        const auto movers = land.movement.members();
        const auto found = executor.execute_phase("land-crush", tick_partition_count, [&](std::size_t partition) {
            const auto range = partition_range(partition, movers.size());
            for (auto m = range.begin; m < range.end; ++m) {
                const auto& member = movers[m];
                const auto& squad = land.movement.squads()[member.squad];
                if (squad.order != LandMoveOrder::following && squad.order != LandMoveOrder::recovering) continue;
                const auto* source = world.find(member.object);
                if (!source || source->in_limbo || !source->profile || source->profile->crusher_boxes.empty()) continue;
                const auto crusher = prepare_crusher(*source);
                if (!crusher) continue;
                for (const auto& player : world.players) {
                    if (!world.hostile(source->owner, player.player_id)) continue;
                    for (const auto id : projectile_collection.collect(player.player_id, crusher->query)) {
                        const auto* target = world.find(id);
                        if (!target || !target->durability || !target->profile || !target->profile->collision
                            || !source->profile->can_crush(*target->profile)) continue;
                        const auto i = static_cast<std::size_t>(target - world.units.data());
                        if ((!source->profile->supercrusher && !squash_permitted(moving[i], impl_->abilities))
                            || !crush_overlap(*crusher, *target)) continue;
                        Fixed dx, dy;
                        if (!math::try_subtract(source->position.x, target->position.x, dx)
                            || !math::try_subtract(source->position.y, target->position.y, dy)) continue;
                        const auto bearing = math::atan2_turn(dy, dx);
                        crush_contacts[partition].push_back({source->id, id, bearing ? bearing.value() : Fixed{}});
                    }
                }
            }
        });
        if (!found) return found;
    }
    world.projectile_collection = &projectile_collection;
    const auto squads = land.movement.squads();
    const auto members = land.movement.members();
    // WDP-09: the scan and the shot see one immutable pose, even for multiple mounts.
    auto pose_member = members.begin();
    for (auto& unit : world.units) {
        if (!unit.combat || !unit.profile || !unit.profile->land_rig.data || unit.profile->weapons.empty()
            || unit.fires_from_garrison) continue;
        while (pose_member != members.end() && pose_member->object < unit.id) ++pose_member;
        const auto* member = pose_member != members.end() && pose_member->object == unit.id ? &*pose_member : nullptr;
        const auto [it, inserted] = land.combat_state.weapon_clocks.try_emplace(unit.id);
        const auto* held = unit.combat->attack_target != invalid_entity_id
                && unit.profile->land_rig.data->clips[LandWeaponAnimation::attack_idle].frames
            ? world.resolve_target(world.find(unit.combat->attack_target), unit.position) : nullptr;
        const bool tracking = target_alive(world, unit, held) && !land_fogged(unit, *held);
        it->second = advance_weapon_clock(*unit.profile, member, inserted ? nullptr : &it->second, tick, world.seed, unit.id, tracking);
        unit.weapon_clock = &it->second;
    }
    // Q1: one shared target from the first living member; a target squad resolves through its live roster.
    // LC-101: the contained squads scan after the squads in movement, with the same rules; they are not teams anybody can target.
    const auto groups = squads.size() + occupants.squads.size();
    std::vector<std::vector<EntityId>> rosters(groups);
    for (const auto& member : members) rosters[member.squad].push_back(member.object);
    // LR11-41: a burner left behind neither leads the squad's targeting nor stands for it, while anyone else is left.
    if (const auto burners = land.standing_burners(); !burners.empty())
        for (std::size_t i = 0; i < squads.size(); ++i) {
            const auto left = [&](EntityId id) { return std::binary_search(burners.begin(), burners.end(), id); };
            if (!std::all_of(rosters[i].begin(), rosters[i].end(), left)) std::erase_if(rosters[i], left);
        }
    for (std::size_t i = 0; i < occupants.squads.size(); ++i) rosters[squads.size() + i] = occupants.squads[i].roster;
    for (std::size_t i = 0; i < squads.size(); ++i) world.teams.emplace_back(squads[i].object, rosters[i]);
    std::sort(world.teams.begin(), world.teams.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::pair<EntityId, std::uint64_t>> selected(groups);
    {
        core::tick_profile::Scope phase("land-targets");
        const auto scanned = executor.execute_phase("land-targets", tick_partition_count, [&](std::size_t partition) {
            const auto range = partition_range(partition, groups);
            for (auto i = range.begin; i < range.end; ++i) {
                const bool contained = i >= squads.size();
                const auto* leader = rosters[i].empty() ? nullptr : world.find(rosters[i].front());
                // A contained squad has no root object in the roster and no order: only its members are armed.
                const auto* root = contained ? nullptr : live_unit(moving, squads[i].object);
                auto held = contained ? land.garrison_entries.at(occupants.squads[i - squads.size()].entrant).target
                                      : land.combat_state.targets.at(squads[i].object);
                if (leader && leader->in_duel) { selected[i] = {invalid_entity_id, held.second}; continue; }
                if (!leader || !leader->profile || (!root && !contained)) { selected[i] = held; continue; }
                if (leader->unpowered) { selected[i] = {invalid_entity_id, held.second}; continue; } // BP-01
                // LBS-08: a leader on the edge of a hostile dome has its targeting suspended: the squad keeps what it holds.
                if (land.crossing_shield(leader->id)) { selected[i] = held; continue; }
                // LC-31: the launcher can track before its gun opens. Only targeting
                // previews the stationary permission. The fire pass reads the real form.
                std::optional<detail::CombatUnit> preview;
                if (root && leader->deployment && rosters[i].size() == 1
                    && (leader->deployment->automatic
                        || land.order_artillery(squads[i], leader->type_id, impl_->combat))) {
                    preview.emplace(*leader);
                    preview->fire_form = detail::CombatUnit::FireForm::deployed;
                    leader = &*preview;
                }
                if (root && root->state.order.kind == OrderKind::attack) {
                    // LC-90: an ordered target that is fogged for the owner is dropped like a held one (the retail
                    // service clears the held target on the fog test whether it was ordered or found); the order
                    // itself stays, so the squad scans as for a squad with no target.
                    if (const auto* ordered = land_order_target(world, *leader, root->state.order.target)) {
                        selected[i] = {ordered->id, held.second}; continue;
                    }
                }
                // WST-10: keep the scan deadline frozen while the leader is cloaked.
                if (leader->stealth_on) { selected[i] = {invalid_entity_id, held.second}; continue; }
                // A leader without combat state still scans from its profile (retail scans from the type alone): the
                // comparator reads no weapon state, so an empty one stands in.
                std::optional<CombatState> no_state;
                std::optional<detail::CombatUnit> stateless;
                const detail::CombatUnit* scanner = leader;
                if (leader->combat == nullptr) {
                    no_state.emplace();
                    stateless.emplace(*leader);
                    stateless->combat = &*no_state;
                    scanner = &*stateless;
                }
                // LC-29: the shared target comparison chain, built once per leader and only when it is read.
                std::optional<Judge> judge;
                const auto judged = [&]() -> Judge& {
                    if (!judge) { judge.emplace(world, *scanner); judge->land_release_direct(); }
                    return *judge;
                };
                const auto body = std::lower_bound(members.begin(), members.end(), scanner->id,
                    [](const auto& row, EntityId id) { return row.object < id; });
                const bool body_turns = !contained && body != members.end() && body->object == scanner->id
                    && ((turret_only(*scanner->profile) && land_body_turns(land, i, *body, scanner->type_id, root->state.order))
                        || land_body_aims(land, i, *body, scanner->type_id, scanner->profile));
                const auto* current = world.find(held.first);
                std::optional<Fixed> current_priority;
                // Deviation from retail, until a chase of unordered targets is hosted: a held target outside planar attack reach is
                // unsuitable (retail keeps it and walks to it). A held target that is fogged for the owner is
                // dropped by land_target_admitted (LC-90).
                if (current && land_target_admitted(world, *scanner, current, judged(), body_turns))
                    current_priority = detail::target_priority(world, *scanner->profile, *current, scanner->priority_override);
                // An absent, dead, excluded or otherwise unsuitable held target is dropped; the scan below
                // then runs as for a squad with no target (LC-29: a valid candidate beats an unsuitable one).
                if (!current_priority) { held.first = invalid_entity_id; current = nullptr; }
                const bool due = tick >= held.second;
                // LC-29/WCC-14: a suitable target at priority exactly 1.0, or one that is sticky (WCC-15, read
                // only when a scan is due), is kept without a scan.
                const bool keep = current != nullptr
                    && (current_priority->raw() == Fixed::scale || (due && judged().sticky(*current)));
                // POF-02: a marked squad with no target picks none of its own.
                if (due && !keep && (current != nullptr || !scanner->opportunity_fire_prevented)) {
                    CombatRandom random(world.seed, tick,
                        contained ? occupants.squads[i - squads.size()].entrant : squads[i].object, ship_slot);
                    held.second = tick + land_opportunity_scan_frames + random.uniform(0, land_opportunity_scan_jitter);
                    // LC-31/WLAB-35: after an early Stop the scan can pick a tank behind
                    // the walker. It cannot turn the hull or retain that tank outside the arc.
                    bool scan_behind = body_turns;
                    if (root && root->state.order.kind == OrderKind::stop && body != members.end()
                        && body->object == scanner->id && turret_only(*scanner->profile)) {
                        const auto* gun = land_live_unit(moving, scanner->id);
                        const auto* profile = gun && gun->abilities ? impl_->abilities.find(scanner->type_id) : nullptr;
                        const auto area = profile ? ability_slot(*profile, AbilityKind::barrage) : std::nullopt;
                        if (area && land_barrage_released(land, *body, root->state.order, gun->abilities->slots[*area]))
                            scan_behind = true;
                    }
                    const auto scan = land_scan(world, *scanner, judged(), held.first, land.target_query_margin, random, scan_behind);
                    if (current == nullptr) held.first = scan.found ? scan.found->id : invalid_entity_id;
                    else if (scan.found != nullptr && scan.found->id != current->id
                        && judged().better(*scan.found, scan.priority, current, current_priority))
                        held.first = scan.found->id;
                }
                selected[i] = held;
            }
        });
        if (!scanned) return scanned;
    }
    for (std::size_t i = 0; i < squads.size(); ++i) land.combat_state.targets[squads[i].object] = selected[i];
    for (std::size_t i = 0; i < occupants.squads.size(); ++i)
        land.garrison_entries.at(occupants.squads[i].entrant).target = selected[squads.size() + i];
    std::vector<std::optional<detail::CombatStep>> shots(moving.size());
    std::vector<std::optional<core::Diagnostic>> errors(moving.size());
    {
        core::tick_profile::Scope phase("land-fire");
        const auto fired = executor.execute_phase("land-fire", tick_partition_count, [&](std::size_t partition) {
            const auto range = partition_range(partition, moving.size());
            for (auto i = range.begin; i < range.end; ++i) {
                // WLAB-13/14, AB-20: stage each holder's own modes after expiry, including
                // unarmed victims and LC-101 shooter copies. Shared hits scale once at delivery.
                auto& source = moving[i];
                if (source.abilities) impl_->refresh_damage_modes(source);
                if (!source.combat || world.units.empty() || land.held_by_attack(source.state.entity_id)
                    || std::binary_search(land.throw_holds.begin(), land.throw_holds.end(), source.state.entity_id)) continue;
                // LR11-42: ignition switched this unit's targeting off.
                if (const auto* fire = land.burning(source.state.entity_id, source.state.type_id, land.ongoing_effects);
                    fire && !fire->targeting) continue;
                // LBS-08: a unit on the edge of a hostile dome has its weapon and turret suspended.
                if (land.crossing_shield(source.state.entity_id)) continue;
                auto unit = world.units[i];
                if (unit.in_duel) continue;
                auto input = *source.combat;
                const auto member = std::lower_bound(members.begin(), members.end(), unit.id,
                    [](const auto& row, EntityId id) { return row.object < id; });
                const auto contained = std::lower_bound(occupants.ids.begin(), occupants.ids.end(), unit.id,
                    [](const auto& row, EntityId id) { return row.id < id; });
                const bool shares = member != members.end() && member->object == unit.id;
                const bool shares_inside = contained != occupants.ids.end() && contained->id == unit.id;
                if ((shares || shares_inside) && land_share_leader_target) {
                    const auto choice = selected[shares ? member->squad : squads.size() + contained->squad];
                    input.attack_target = choice.first; input.next_scan_frame = choice.second;
                    const auto* ordered = source.state.order.kind == OrderKind::attack
                        ? world.resolve_target(world.find(source.state.order.target), unit.position) : nullptr;
                    input.direct = target_alive(world, unit, ordered) && !land_fogged(unit, *ordered)
                        && (!unit.deployment || ordered->id == choice.first);
                    if (unit.deployment) unit.order_target = invalid_entity_id; // OR-12 cannot re-adopt a rejected order
                    // A scan replacement must never inherit the old host's slot. Shared combat
                    // drops a destroyed selector and resumes its normal aim-point search.
                    input.attack_hardpoint = input.direct && source.state.order.target == choice.first
                        ? source.state.order.hardpoint : no_hardpoint;
                    unit.target_prepared = true;
                } else if (!shares && !shares_inside && unit.profile && turret_only(*unit.profile)) {
                    // Standalone turrets scan here. Apply the shared immobile reach test before
                    // priority/stickiness can pin a building to a target inside its minimum range.
                    unit.immobile = true;
                }
                // LC-31 (debug build): a gun without a turret fires once the standing body faces the target. A type with an
                // ATTACK clip does not fire on the move.
                if (shares && unit.profile && land_fixed_gun(unit.profile) && land.movement.single_body(member->squad)) {
                    const auto& squad = squads[member->squad];
                    const auto aim = std::lower_bound(land.body_aims.begin(), land.body_aims.end(), unit.id,
                        [](const auto& row, EntityId id) { return row.body < id; });
                    if (aim != land.body_aims.end() && aim->body == unit.id)
                        unit.body_holds_fire = !aim->ready || aim->target == invalid_entity_id
                            || (!input.direct && aim->target != input.attack_target);
                    else if (!squad.generic_team && !squad.has_formation && (member->speed > Fixed{} || squad.speed > Fixed{}
                            || squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering))
                        unit.body_holds_fire = std::any_of(unit.profile->weapons.begin(), unit.profile->weapons.end(),
                            [](const auto& weapon) { return weapon.fixed_to_body() && weapon.holds_fire_moving; });
                }
                std::optional<detail::CombatUnit> point;
                std::optional<CombatProfile> point_profile;
                if (source.abilities) {
                    const auto* profile = impl_->abilities.find(source.state.type_id);
                    const auto area = profile ? ability_slot(*profile, AbilityKind::barrage) : std::nullopt;
                    if (area && source.abilities->slots[*area].position
                        && !(shares && land_barrage_released(land, *member, source.state.order, source.abilities->slots[*area]))) {
                        // A planted walker can sweep its turret across the point
                        // before the legs finish. A moving stride still blocks fire.
                        unit.barrage_turning = shares && (squads[member->squad].turning || member->walker.pivot.clip
                            || member->walker.variant || member->speed > Fixed{});
                        unit.barrage_pivot = shares && member->walker.pivot.clip && !member->walker.variant
                            && member->speed == Fixed{};
                        // The muzzle can cross into range before the body, even
                        // during a turn at the beginning of a point approach.
                        if (!source.abilities->slots[*area].active) {
                            const auto reach = impl_->targeting_range(source);
                            if (reach && !within_range(source.state.position, *source.abilities->slots[*area].position,
                                    *reach, RangeMetric::planar)) {
                                unit.barrage_turning = true;
                                unit.barrage_pivot = false;
                            }
                        }
                        // WLAB-35: the slot owns the point. This stationary aim reference has no entity or collision.
                        const auto& row = profile->abilities[*area];
                        auto& marker = point.emplace();
                        auto& shape = point_profile.emplace();
                        if (const auto* type = impl_->combat.find(row.barrage_target_type))
                            shape.category_bits = type->category_bits;
                        marker.profile = &shape;
                        marker.type_id = row.barrage_target_type;
                        marker.position = *source.abilities->slots[*area].position;
                        if (!math::try_add(marker.position.z, row.target_z_offset, marker.position.z)) {
                            errors[i] = detail::diagnostic(diagnostic_codes::worker_failure, "barrage point height overflow");
                            continue;
                        }
                        for (std::size_t axis = 0; axis < 3; ++axis)
                            marker.transform.rows[axis][axis] = Fixed::from_raw(Fixed::scale);
                        marker.previous_position = marker.position;
                        unit.barrage_point = &marker;
                        unit.body_holds_fire = false; // a marked point is fired at as it lies
                        unit.fixed_inaccuracy = row.fixed_inaccuracy;
                        if (!source.abilities->slots[*area].active)
                            unit.object_fire_rate = ability_multiplier(*profile, *source.abilities, AbilityModifier::fire_rate, area);
                    }
                    const auto index = profile ? ability_slot(*profile, AbilityKind::maximum_firepower) : std::nullopt;
                    if (index && source.abilities->slots[*index].active) {
                        const auto* aim = world.resolve_target(world.find(source.abilities->slots[*index].target), unit.position);
                        if (land_order_admitted(world, unit, aim)) {
                            input.attack_target = aim->id;
                            input.attack_hardpoint = no_hardpoint;
                            input.direct = true;
                            unit.target_prepared = true;
                            unit.order_target = aim->id;
                            unit.maximum_firepower_target = aim->id;
                        }
                    }
                }
                unit.combat = &input;
                auto step = detail::step_combat(world, unit, BattleDomain::land);
                if (!step) errors[i] = step.error();
                else shots[i] = std::move(step).value();
            }
        });
        if (!fired) return fired;
    }
    auto& fired_events = targets_->combat_events.emplace();
    auto& offsets = targets_->aim_offsets.emplace();
    for (std::size_t i = 0; i < moving.size(); ++i) {
        if (errors[i]) return core::Result<void>::failure(*errors[i]);
        if (!shots[i]) continue;
        if (world.units[i].weapon_clock && std::any_of(shots[i]->events.begin(), shots[i]->events.end(),
                [](const auto& event) { return event.kind == CombatEventKind::weapon_fired; }))
            land.combat_state.weapon_clocks.at(world.units[i].id).last_shot = tick + 1;
        moving[i].combat = std::move(shots[i]->state);
        // The first successful launch at the point, including a delayed
        // turret shot, owns frame zero of the ability countdown.
        if (moving[i].abilities && std::any_of(shots[i]->events.begin(), shots[i]->events.end(), [](const auto& event) {
                return event.kind == CombatEventKind::weapon_fired && (event.outcome & fired_barrage_shot) != 0U;
            })) {
            const auto* profile = impl_->abilities.find(moving[i].state.type_id);
            const auto area = profile ? ability_slot(*profile, AbilityKind::barrage) : std::nullopt;
            if (area) {
                auto& slot = moving[i].abilities->slots[*area];
                const auto& row = profile->abilities[*area];
                if (!slot.active && slot.position) {
                    const auto switched = activate_ability(row, slot, AbilityGate{}, tick);
                    if (switched.changed && row.recharge_at_activation)
                        slot.ready_tick = tick + impl_->land_recharge(moving, moving[i], row);
                }
            }
        }
        // WST-05: the first shot ends the cloak with the 0.3 s fade.
        if (moving[i].abilities && moving[i].abilities->stealth_on
            && std::any_of(shots[i]->events.begin(), shots[i]->events.end(),
                [](const auto& event) { return event.kind == CombatEventKind::weapon_fired; })) {
            impl_->clear_stealth(moving[i]);
            impl_->land->quick_reveals.insert(moving[i].state.entity_id);
        }
        fired_events.insert(fired_events.end(), shots[i]->events.begin(), shots[i]->events.end());
        offsets.insert(offsets.end(), shots[i]->aim_offsets.begin(), shots[i]->aim_offsets.end());
        if (moving[i].durability && shots[i]->energy_spent > Fixed{})
            moving[i].durability->energy = Fixed::from_raw(moving[i].durability->energy.raw() - shots[i]->energy_spent.raw());
    }
    if (const auto& rules = impl_->durability.damage) {
        // EN-02/03, DG-13: the pool, then the shield, recharge on the unit's own frames, after its gun has paid for this tick's shot.
        core::tick_profile::Scope phase("land-recharge");
        const auto converted = land_blast_marks(land.ongoing_effects);
        std::vector<std::optional<core::Diagnostic>> refused(moving.size());
        const auto refilled = executor.execute_phase("land-recharge", tick_partition_count, [&](std::size_t partition) {
            const auto range = partition_range(partition, moving.size());
            for (auto i = range.begin; i < range.end; ++i) {
                auto& unit = moving[i];
                if (!unit.durability || unit.durability->hull.raw() <= 0) continue;
                auto& state = *unit.durability;
                const bool energy_due = tick >= state.next_energy_frame, shield_due = tick >= state.next_shield_frame;
                if (!energy_due && !shield_due) continue;
                const auto* health = impl_->health_profile(unit);
                if (health == nullptr) continue;
                const auto factor = [&](const AbilityModifier modifier) { return impl_->ability_factor(unit, modifier); };
                if (energy_due && has_energy_pool(*health, *rules)) {
                    state.next_energy_frame = tick + scaled_interval(rules->energy_recharge_frames, factor(AbilityModifier::energy_regen_interval));
                    if (world.units[i].unpowered) state.energy = {}; // EN-02: without base power the pool is emptied instead
                    else if (const auto filled = recharge_energy(*health, *rules, state, factor(AbilityModifier::energy_regen)); !filled) {
                        refused[i] = filled.error();
                        continue;
                    }
                }
                if (!shield_due || health->max_shields.raw() <= 0) continue;
                state.next_shield_frame = tick + scaled_interval(rules->shield_recharge_frames, factor(AbilityModifier::shield_regen_interval));
                // WLAB-83: a unit a conversion blast turned keeps its shield schedule but never recharges.
                if (std::binary_search(converted.begin(), converted.end(), unit.state.entity_id)) continue;
                if (ion_stunned(unit.ion_stun, tick)) continue; // IS-11: this turn is lost, the next one stays on schedule
                if (const auto raised = recharge_shields(*health, *rules, state, tick, factor(AbilityModifier::shield_regen)); !raised)
                    refused[i] = raised.error();
                else impl_->end_depleted_defend(unit, tick); // AB-17: a draining mode can empty the shield
            }
        });
        if (!refilled) return refilled;
        for (const auto& error : refused) if (error) return core::Result<void>::failure(*error);
    }
    CombatPhases driver(*this);
    {
        core::tick_profile::Scope phase("land-projectiles");
        if (auto flown = projectile_inputs(); !flown) return flown;
        if (auto launched = driver.launch_shots(); !launched) return launched;
    }
    staging_.emplace(); staging_->arrivals.emplace(); staging_->unloaded.emplace(); staging_->ledgers.emplace(impl_->ledgers);
    moved_.emplace(); moved_->craft_defense.emplace();
    craft_prep_.emplace(); craft_prep_->craft_squadron.emplace(); craft_prep_->minds.emplace(impl_->minds);
    tracked_.emplace(); tracked_->replans.emplace();
    tracked_->staged.emplace(std::move(moving));
    {
        core::tick_profile::Scope phase("land-impacts");
        if (auto hit = driver.impacts(); !hit) return hit;
    }
    for (const auto& part : crush_contacts) for (const auto& contact : part) {
        auto& recipients = *tracked_->staged;
        const auto victim = recipients.find(contact.victim);
        const auto* source = world.find(contact.source);
        if (!source || victim == recipients.end() || recipients.find(contact.source) == recipients.end()) continue;
        Fixed degrees;
        if (math::try_multiply(contact.facing, Fixed::from_raw(360 * Fixed::scale), degrees)) {
            const auto rotation = yaw_rotation(degrees);
            if (rotation) {
                land.movement.face_crusher(contact.victim, contact.facing);
                victim->second.state.rotation = rotation.value();
            }
        }
        Hit hit;
        hit.kind = HitKind::crush;
        hit.source = contact.source;
        hit.amount = Fixed::from_raw(1000000LL * Fixed::scale);
        hit.damage_type = source->profile->squash_damage_type;
        hit.damage_kind = source->profile->squash_damage_kind;
        if (auto applied = deliver_redirected_impact(contact.victim, hit, source->owner, contact.source, recipients,
                *staging_->arrivals, *moved_->craft_defense, flights_->damage_rules.value(), *impacts_->events,
                *impacts_->killed); !applied) return applied;
    }
    // WLAB-11, Shield Flare: sample the remaining shield fraction at discharge, then empty it. A shield that was emptied
    // during the charge is set to zero again, so its depletion effect restarts if it had ended; it deals no damage.
    // Only a due charge visits the world. The damage journal consumes recipients in entity order.
    for (const auto id : flares) {
        auto& recipients = *tracked_->staged;
        const auto holder = recipients.find(id);
        const auto* rules = flights_->damage_rules.value();
        if (holder == recipients.end() || !holder->second.durability || !rules) continue;
        auto& source = holder->second;
        const auto* health = impl_->health_profile(source);
        const auto* abilities = impl_->abilities.find(source.state.type_id);
        const auto index = abilities ? ability_slot(*abilities, AbilityKind::shield_flare) : std::nullopt;
        if (!health || !index || !abilities->abilities[*index].shield_flare || health->max_shields.raw() <= 0) continue;
        const auto& flare = *abilities->abilities[*index].shield_flare;
        Fixed fraction, amount;
        if (!math::try_divide(source.durability->shields, health->max_shields, fraction)
            || !math::try_multiply(flare.max_damage, std::min(fraction, Fixed::from_raw(Fixed::scale)), amount))
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure, "invalid flare shield fraction"));
        empty_shields(*health, *rules, *source.durability, tick); // DG-08: the depletion effect starts here too
        impl_->end_depleted_defend(source, tick); // AB-17
        if (amount.raw() <= 0) continue;
        std::vector<EntityId> targets(world.units.size());
        const auto found = executor.execute_phase("land-shield-flare", tick_partition_count, [&](std::size_t partition) {
            const auto range = partition_range(partition, world.units.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto& victim = world.units[i];
                if (victim.in_limbo || !victim.durability || !world.hostile(source.state.owner, victim.owner)) continue;
                Fixed x, y, distance;
                if (math::try_subtract(source.state.position.x, victim.position.x, x)
                    && math::try_subtract(source.state.position.y, victim.position.y, y)
                    && math::try_length(math::Vec2{x, y}, distance) && distance <= flare.radius)
                    targets[i] = victim.id;
            }
        });
        if (!found) return found;
        for (const auto target : targets) {
            if (target == invalid_entity_id) continue;
            Hit hit;
            hit.amount = amount;
            hit.ability_damage = true;
            hit.source = id;
            if (auto applied = deliver_redirected_impact(target, hit, source.state.owner, id, recipients,
                    *staging_->arrivals, *moved_->craft_defense, rules, *impacts_->events, *impacts_->killed); !applied)
                return applied;
        }
    }
    // WLAB-73: the negative automatic Heal_Amount pass shares the space delivery route; its deaths join the journal
    // land consumes below.
    if (auto pulsed = passive_damage(); !pulsed) return pulsed;
    // HD-30: append to the ordinary impact journal before land consumes its deaths.
    if (!object_commands.empty() || !land.attack_hits.empty()) {
        if (auto applied = land_object_commands(object_commands); !applied) return applied;
    }
    land_converted_attrition();
    // WLAB-70: a mine that was shot or stepped on leaves its blast, which flies from the next tick on.
    if (auto launched = launch_death_projectiles(*impacts_->killed); !launched) return launched;
    // G-09: a dead host leaves movement below, and its height with it. Keep what the destruction journal read.
    std::vector<EntityId> aloft;
    if (!impacts_->killed->empty())
        for (const auto& [entrant, entry] : land.garrison_entries)
            if (land.garrison_dies_with_host(entry)) aloft.push_back(entrant);
    // The shared journal already removed killed children. Land additionally owns their physical roster.
    bool removed = false;
    for (const auto& killed : *impacts_->killed) {
        const auto member = std::lower_bound(land.movement.members().begin(), land.movement.members().end(), killed.entity_id,
            [](const auto& row, EntityId id) { return row.object < id; });
        if (member != land.movement.members().end() && member->object == killed.entity_id) {
            if (!land.movement.remove_member(killed.entity_id)) return core::Result<void>::failure(
                detail::diagnostic(diagnostic_codes::worker_failure, "land death roster removal failed"));
            // A debug company has no transport or production work to wake an idle ledger.
            // Release the body's share on death, before any further admission or publication.
            if (impl_->setup.debug_permitted) {
                const auto handle = impl_->handles.find(killed.entity_id);
                const auto* view = handle == impl_->handles.end() ? nullptr : impl_->registry.try_get<ScriptView>(handle->second);
                if (view && is_land_console_spawn(view->value.identity)) {
                    impl_->shares.erase(killed.entity_id);
                    land.retire_production_exclusion(killed.entity_id, impl_->completed_tick);
                    land.bindings.erase(killed.entity_id);
                }
            }
            removed = true;
        }
        if (land.static_roots.erase(killed.entity_id)) {
            const auto binding = land.bindings.find(killed.entity_id);
            if (binding != land.bindings.end() && binding->second.direct_slot != LandObjectBinding::no_slot) {
                land.retire_production_exclusion(killed.entity_id, impl_->completed_tick);
                land.bindings.erase(binding);
            }
            removed = true;
        }
        // LC-55: a killed built child (site or turret) is no longer an economy-created object.
        std::erase(land.dynamic_children, killed.entity_id);
    }
    auto& staged = *tracked_->staged;
    if (removed) for (auto request = land.requests.begin(); request != land.requests.end();) {
        if (std::any_of(land.movement.squads().begin(), land.movement.squads().end(),
            [&](const auto& row) { return row.object == request->first; })) { ++request; continue; }
        const auto root = staged.find(request->first);
        if (root != staged.end()) {
            track_victory_change(&root->second.state, nullptr, true);
            impacts_->events->push_back(Event{tick, EventKind::unit_destroyed, root->second.state.owner, 0, root->first});
            impl_->adjust_owned(root->second.state, false);
            land.retire_production_exclusion(root->first, impl_->completed_tick);
            if (root->second.script_view && is_land_console_spawn(root->second.script_view->identity))
                land.bindings.erase(root->first);
            staged.erase(root);
        }
        release_land_formation_member(land, request->first); // LMF-01: a dead squad leaves its pending formation order
        land.searches.erase(request->first); land.combat_state.targets.erase(request->first);
        request = land.requests.erase(request);
    }
    // LR5-17: detach casualties, including a squad wrapper removed with its last member. Keep the successful
    // group cursor even when no object survives, so a later failure cannot refund an already deployed group.
    if (removed) for (auto& landing : land.landings)
        std::erase_if(landing.deployed, [&](EntityId id) {
            return staged.find(id) == staged.end() && !land.garrison_hiding(id);
        });
    if (removed && land_free_occupancy_at_death) {
        std::vector<LandOccupation> occupations;
        for (const auto& occupation : land.occupancy.occupations())
            if (staged.find(occupation.object) != staged.end()) occupations.push_back(occupation);
        if (auto committed = land.occupancy.commit(occupations, executor); !committed) return committed;
    }
    // Land has no capture/system instance stage; the shared driver commits its damage journal directly.
    if (auto committed = driver.commit_survivors(); !committed) return committed;
    mark("survivors", false);
    live = std::move(*surviving_->survivors);
    land_garrison_restore_occupants(land, live, occupants);
    // G-09: a destroyed host releases or loses its occupants in the same death phase.
    if (auto released = land_garrison_deaths(live, unloaded, aloft); !released) return released;
    // WLEN-48: a death explosion scares the surviving indigenous units around it.
    impl_->land_explosion_flight(live, *impacts_->killed);
    impl_->projectiles = std::move(*impacts_->projectiles);
    impl_->next_projectile = *flights_->next_projectile;
    impl_->pending_blast_damage = std::move(*impacts_->pending_blast_damage);
    impl_->projectile_collection = std::move(projectile_collection);
    // The land command journal precedes combat. Keep its ordered notifications (including WBF-48)
    // outside the impact driver's unit-sorted journal.
    if (events.empty()) events = std::move(*impacts_->events);
    else events.insert(events.end(), impacts_->events->begin(), impacts_->events->end());
    combat_events = std::move(fired_events);
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical::session_detail
