#pragma once

#include "combat_algorithms.hpp"
#include "combat_internal.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/tactical/space.hpp"
#include "orders_internal.hpp"
#include "session_land_combat_internal.hpp"
#include "session_land_hunt.hpp"
#include "session_services.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace eawr::sim::tactical::session_detail {

// One squad's decision for the frame, for a squad whose attack order names a target it may not yet fire on.
struct LandChaseAction {
    enum class Kind : std::uint8_t { stop, walk, approach, deploy, turn, leave, crush, plant, clip, restart, aim, lay };
    std::size_t squad{};
    Kind kind{Kind::stop};
    math::Vec2 goal{}; // walk: the slot to path to; turn: the point to face; leave: the target to get away from
    math::Fixed minimum{}, distance{}; // leave: first and last ring. clip: distance trimmed from the path end
    math::Fixed turret_yaw{}; // plant: the stationary gun's arc
    LandSession::BodyAim body_aim{}; // aim: what the body itself turns to
    EntityId holder{}; // lay: the unit whose slot keeps the point of its mine order
};

// WLAB-70: the slot that keeps the point of a mine order while the squad walks into range.
inline AbilitySlot* land_mine_order(const AbilityTable& abilities, LiveUnit& unit) {
    const auto* profile = unit.abilities ? abilities.find(unit.state.type_id) : nullptr;
    const auto index = profile ? ability_slot(*profile, AbilityKind::proximity_mines) : std::nullopt;
    if (!index || !profile->abilities[*index].land_payload || !unit.abilities->slots[*index].position) return nullptr;
    return &unit.abilities->slots[*index];
}

// WLAB-69: the slot that keeps the target of a bribe its owner could not pay yet.
inline AbilitySlot* land_bribe_order(const AbilityTable& abilities, LiveUnit& unit) {
    const auto* profile = unit.abilities ? abilities.find(unit.state.type_id) : nullptr;
    const auto index = profile ? ability_slot(*profile, AbilityKind::tactical_bribe) : std::nullopt;
    if (!index || unit.abilities->slots[*index].target == invalid_entity_id) return nullptr;
    return &unit.abilities->slots[*index];
}

inline void land_forget_bribe(const AbilityTable& abilities, LiveUnit& unit) {
    if (auto* slot = land_bribe_order(abilities, unit)) slot->target = invalid_entity_id;
}

// Another order takes the place of a mine order that still waits for its range, and of a bribe that waits for its credits.
inline void land_forget_waiting(const AbilityTable& abilities, LiveUnit& unit) {
    if (auto* slot = land_mine_order(abilities, unit)) slot->position.reset();
    land_forget_bribe(abilities, unit);
}

// LC-31: a turret with a limited arc that cannot be brought to bear from where the body faces: the body has to turn. A target
// whose type says no (Should_Cause_Limited_Turrets_To_Turn) never makes it turn, and a turret that can point needs no turn.
inline core::Result<bool> land_turret_blocked(const CombatProfile* profile, const LiveUnit& body, const detail::CombatUnit& target) {
    using Result = core::Result<bool>;
    if (profile == nullptr || target.profile == nullptr || !target.profile->turns_limited_turrets) return Result::success(false);
    bool blocked = false;
    std::optional<math::Mat3x4> transform;
    for (const auto& weapon : profile->weapons) {
        if (!weapon.object_turret) continue;
        if (!transform) {
            const auto placed = unit_transform(body);
            if (!placed) return Result::failure(placed.error());
            transform = placed.value();
        }
        const auto pose = detail::object_turret_pose(*weapon.object_turret, *transform, target);
        if (!pose) return Result::failure(pose.error());
        if (pose.value().yaw_admitted) return Result::success(false);
        blocked = true;
    }
    return Result::success(blocked);
}

// The squad walks its order, or waits for the path of one.
inline bool land_squad_under_way(const LandSession& land, const LandMovingSquad& squad) {
    return squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering
        || squad.order == LandMoveOrder::yielded || land.searches.contains(squad.object);
}

// LC-31: the squad's route is the heading marker of a turn towards a target: its request ends where the squad stands.
inline bool land_turning_on_spot(const LandSession& land, const std::size_t index) {
    if (!land.movement.turning_on_spot(index)) return false;
    const auto& squad = land.movement.squads()[index];
    const auto request = land.requests.find(squad.object);
    return request != land.requests.end() && request->second.end == squad.position && !land.searches.contains(squad.object);
}

// WLAB-35: only a lone vehicle can approach a point or pivot to it on its own.
inline bool land_point_gun(const LandSession& land, const LandMovingMember& member) {
    const auto& squad = land.movement.squads()[member.squad];
    return member.source.kind == units::LandObjectKind::vehicle && !squad.generic_team && !squad.has_formation
        && land.movement.single_body(member.squad);
}

// The slot keeps the mark for the ability display. A Stop either carries the committed
// mark as its destination or stops at the current position and releases the gun.
inline bool land_barrage_released(const LandSession& land, const LandMovingMember& member,
    const Order& order, const AbilitySlot& slot) {
    return order.kind == OrderKind::stop && !slot.active && slot.position && order.destination != *slot.position
        && land_point_gun(land, member);
}

// A Stop can arrive during the approach, before the standing pivot has even opened.
inline std::optional<math::Vec3> land_pending_mark(const auto& session, const LandSession& land,
    const std::vector<LiveUnit>& live, const std::size_t index) {
    if (!land.movement.single_body(index)) return std::nullopt;
    const auto members = land.movement.members();
    const auto member = std::ranges::find(members, index, &LandMovingMember::squad);
    if (member == members.end() || !land_point_gun(land, *member)) return std::nullopt;
    const auto* body = land_live_unit(live, member->object);
    const auto* profile = body && body->abilities ? session.abilities.find(body->state.type_id) : nullptr;
    const auto barrage = profile ? ability_slot(*profile, AbilityKind::barrage) : std::nullopt;
    if (!barrage) return std::nullopt;
    const auto& slot = body->abilities->slots[*barrage];
    return slot.active ? std::nullopt : slot.position;
}

// LC-31: Stop supersedes the facing order even if the gun still has a volley to fire.
inline bool land_turn_order(const Order& order, const LandMovingSquad& squad, const LandMovingMember& body) {
    if (order.kind == OrderKind::attack || order.kind == OrderKind::move || order.kind == OrderKind::face) return true;
    return order.kind != OrderKind::stop && (body.progress != 0 || squad.progress != 0);
}

// A lone body without speed that can turn. LR6-18: a flying craft brings its guns to bear with its flight.
inline bool land_body_free(const LandSession& land, const std::size_t index, const LandMovingMember& body, const TypeId type) {
    const auto& squad = land.movement.squads()[index];
    if (!land.movement.single_body(index) || squad.generic_team || squad.has_formation || squad.speed_limit() <= math::Fixed{}
        || body.profile.turn_rate <= math::Fixed{}
        || squad.speed != math::Fixed{} || body.speed != math::Fixed{}) return false;
    const auto flight = land.member_clearance.find(type);
    return flight == land.member_clearance.end() || !flight->second.flying;
}

// It does not walk, wait for a path or stand held by a clip, a host or a duel.
inline bool land_body_rests(const LandSession& land, const std::size_t index, const LandMovingMember& body) {
    const auto& squad = land.movement.squads()[index];
    // LC-83: the final stop signal can be absent after braking.
    const bool at_rest = body.state == LandWalkState::stopped || body.state == LandWalkState::turning || body.state == LandWalkState::deployed
        || (body.profile.walk_transition && body.state == LandWalkState::stopping && !body.gates.stop_point && !body.gates.stop_almost_finished);
    return at_rest && squad.order != LandMoveOrder::following && squad.order != LandMoveOrder::recovering
        && squad.order != LandMoveOrder::yielded && !body.gates.animation_prevents_movement
        && !land.movement.builder_locked(index) && !land.searches.contains(squad.object)
        && !land.formations.contains(squad.formation) && !land.garrison_entries.contains(squad.object)
        && !land.duel(squad.object) && !land_squad_jumping(land, index);
}

// LC-31: the scan and the chase use the same permission for a target the body found itself.
inline bool land_body_turns(const LandSession& land, const std::size_t index, const LandMovingMember& body, const TypeId type,
    const Order& order) {
    return land_body_free(land, index, body, type)
        && land_turn_order(order, land.movement.squads()[index], body)
        && (land_turning_on_spot(land, index) || land_body_rests(land, index, body));
}

inline bool land_fixed_gun(const CombatProfile* const profile) {
    return profile != nullptr && std::any_of(profile->weapons.begin(), profile->weapons.end(),
        [](const WeaponProfile& weapon) { return weapon.fixed_to_body(); });
}

// LC-31 (debug build): a standing body whose gun has no turret turns itself to any target it holds. That needs no order, not
// even a first move, and a Stop does not end it. Should_Cause_Limited_Turrets_To_Turn is only read for a turret.
inline bool land_body_aims(const LandSession& land, const std::size_t index, const LandMovingMember& body, const TypeId type,
    const CombatProfile* const profile) {
    return land_fixed_gun(profile) && land_body_free(land, index, body, type) && land_body_rests(land, index, body)
        && !land.held_by_attack(body.object);
}

// The turn is at most one frame's step at Max_Rate_Of_Turn. The gun may fire once at most half a step is left of it. The step is
// then finished, so the body faces the target exactly. With UseSecondaryFacing the visible hull follows at its own rate (WLPA-102):
// the gun neither turns with it nor waits for it.
inline LandSession::BodyAim land_body_aim(const LandMovingMember& body, const math::Vec3& at, const EntityId target, const math::Vec3& point) {
    using math::Fixed;
    LandSession::BodyAim aim{body.object, target, body.facing, true};
    Fixed dx, dy, error, step, reach;
    if (!math::try_subtract(point.x, at.x, dx) || !math::try_subtract(point.y, at.y, dy)
        || (dx == Fixed{} && dy == Fixed{})) return aim;
    const auto heading = math::atan2_turn(dy, dx);
    if (!heading || !math::try_subtract(heading.value(), body.facing, error)
        || !math::try_divide(body.profile.turn_rate, Fixed::from_raw(logical_frames_per_second * Fixed::scale), step)) return aim;
    if (!math::try_add(step, Fixed::from_raw(step.raw() / 2), reach)) return aim;
    aim.heading = heading.value();
    aim.ready = std::llabs(math::wrap_turn(error).raw()) <= reach.raw();
    return aim;
}

// How often a standing squad re-reads its target (and a walking one re-plans), counted from the order: one second.
inline constexpr std::uint64_t land_chase_cadence_frames = 30;

// LC-29/LC-31: an ordered target beyond the weapons' reach is walked to until the guns reach it, then the squad holds
// and fires. Reach is the unit's targeting range (the range its fire gate reads). A squad already in reach does not
// move, unless its turret cannot point at the target (it turns on the spot) or it stands inside its minimum range (it
// walks out). Only the collision query's scratch changes here. The session applies the plan in squad order.
inline core::Result<std::vector<LandChaseAction>> land_chase_plan(const auto& session, LandSession& land,
    const std::vector<LiveUnit>& live, std::map<EntityId, LandAttackApproach>& approaches) {
    using math::Fixed;
    using Result = core::Result<std::vector<LandChaseAction>>;
    std::vector<LandChaseAction> actions;
    // LC-29: the rear rank can span several physical rows. A front vehicle that can
    // already fire keeps its route until the other members of its rank can fire too.
    struct RearRank {
        std::pair<bool, Fixed> priority{};
        bool ready{true};
        std::vector<std::size_t> members;
    };
    std::map<EntityId, RearRank> ranks;
    LandAttackPlaces retry_places;
    const auto tick = session.completed_tick;
    const auto squads = land.movement.squads();
    const auto members = land.movement.members();
    std::vector<const LandMovingMember*> leaders(squads.size());
    // LR11-41: a burner left behind neither leads its squad nor stands for it, while anyone else is left.
    const auto burners = land.standing_burners();
    const auto left = [&](EntityId id) { return !burners.empty() && std::binary_search(burners.begin(), burners.end(), id); };
    for (const auto& member : members) {
        auto& leader = leaders[member.squad];
        if (!leader || (left(leader->object) && !left(member.object))) leader = &member;
    }
    const auto instances = session.current_snapshot->instances();
    const auto& players = session.setup.players;
    // WLAB-70: a mine order beyond its reach. The squad walks towards the point and lays on the first frame in reach, tested
    // every frame (FC-51). A team's order lies with its container, any other with the member that holds the ability.
    const auto mine_order = [&](const std::size_t i, const LandMovingMember& leader, const LiveUnit& root) {
        const auto pending = [&](const LiveUnit* unit) -> const AbilityProfile* {
            const auto* profile = unit && unit->abilities ? session.abilities.find(unit->state.type_id) : nullptr;
            const auto index = profile ? ability_slot(*profile, AbilityKind::proximity_mines) : std::nullopt;
            return index && profile->abilities[*index].land_payload && unit->abilities->slots[*index].position
                ? &profile->abilities[*index] : nullptr;
        };
        const LiveUnit* holder = &root;
        const auto* ability = pending(holder);
        for (auto member = members.begin(); !ability && member != members.end(); ++member) {
            if (member->squad != i) continue;
            holder = land_live_unit(live, member->object);
            ability = pending(holder);
        }
        if (!ability) return false;
        const auto& squad = squads[i];
        const auto& data = *ability->land_payload;
        const auto index = static_cast<std::size_t>(ability - session.abilities.find(holder->state.type_id)->abilities.data());
        const auto& point = *holder->abilities->slots[index].position;
        Fixed dx, dy, distance;
        if (!math::try_subtract(point.x, holder->state.position.x, dx) || !math::try_subtract(point.y, holder->state.position.y, dy)
            || !math::try_length(math::Vec2{dx, dy}, distance)) return true;
        if (land_ability_range({data.min_range, data.max_range}, true, distance, Fixed{}, land_mark_reach(data, dx, distance))
            != AbilityRange::too_far) {
            LandChaseAction lay{i, LandChaseAction::Kind::lay, {point.x, point.y}};
            lay.holder = holder->state.entity_id;
            actions.push_back(lay);
            return true;
        }
        const bool walking = squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering
            || squad.order == LandMoveOrder::yielded || land.searches.contains(squad.object);
        const auto issued = root.state.order.issued_tick;
        const auto* body = land_live_unit(live, leader.object);
        const auto* profile = body && body->abilities ? session.abilities.find(body->state.type_id) : nullptr;
        if (!walking && tick >= issued && (tick - issued) % land_chase_cadence_frames == 0 && squad.speed_limit() > Fixed{}
            && !land.duel(squad.object) && !land.garrison_entries.contains(squad.object) && !land_squad_jumping(land, i)
            && !land.movement.builder_locked(i) && !leader.gates.animation_prevents_movement
            && !(profile && ability_movement_disabled(*profile, *body->abilities)))
            actions.push_back({i, LandChaseAction::Kind::walk, {point.x, point.y}});
        return true;
    };
    // LC-31: a target the body found itself, without an order or with one whose target is gone or fogged. The scan holds one
    // outside the turret's arc only while the body can turn to it. Asked every frame, as in the original; the walk and the
    // retreat stay with an order.
    const auto found_turn = [&](const std::size_t i, const LandMovingMember& leader, const LiveUnit* body, const Order& order) {
        using Turned = core::Result<void>;
        const auto& squad = squads[i];
        const bool turning = land_turning_on_spot(land, i);
        if (body == nullptr || (!turning && !land_body_turns(land, i, leader, body->state.type_id, order)))
            return Turned::success();
        const auto* guns = session.combat.find(body->state.type_id);
        if (!turning && (guns == nullptr || std::none_of(guns->weapons.begin(), guns->weapons.end(),
                [](const auto& weapon) { return weapon.object_turret.has_value(); }))) return Turned::success();
        // The point of a Barrage owns the body until it expires (WLAB-35).
        const auto* abilities = session.abilities.find(body->state.type_id);
        const auto barrage = abilities ? ability_slot(*abilities, AbilityKind::barrage) : std::nullopt;
        if (!turning && abilities && body->abilities && (ability_movement_disabled(*abilities, *body->abilities)
                || (barrage && body->abilities->slots[*barrage].position))) return Turned::success();
        const auto held = land.combat_state.targets.find(squad.object);
        const auto* found = held == land.combat_state.targets.end() ? nullptr : land_live_unit(live, held->second.first);
        bool away = false;
        if (found != nullptr) {
            detail::CombatUnit shape;
            shape.id = found->state.entity_id;
            shape.position = found->state.position;
            shape.profile = session.combat.find_target_type(found->state.type_id);
            const auto blocked = land_turret_blocked(guns, *body, shape);
            if (!blocked) return Turned::failure(blocked.error());
            away = blocked.value();
        }
        // The turn runs to its heading, and follows a target that walks on while the turret cannot point at it.
        if (turning && !squad.turning) actions.push_back({i, LandChaseAction::Kind::stop, {}});
        else if (away) actions.push_back({i, LandChaseAction::Kind::turn, {found->state.position.x, found->state.position.y}});
        return Turned::success();
    };
    for (std::size_t i = 0; i < squads.size(); ++i) {
        const auto& squad = squads[i];
        const auto* leader = leaders[i];
        const auto* root = leader ? land_live_unit(live, squad.object) : nullptr;
        if (root == nullptr) continue;
        if (root->state.order.kind == OrderKind::stop && mine_order(i, *leader, *root)) continue;
        const auto* body = land_live_unit(live, leader->object);
        const bool attacks = root->state.order.kind == OrderKind::attack;
        // Asked every frame, as in the original. A row without a target holds the gun until there is one to turn to.
        const auto* body_abilities = body ? session.abilities.find(body->state.type_id) : nullptr;
        const bool aims = body && land_body_aims(land, i, *leader, body->state.type_id, session.combat.find(body->state.type_id))
            && !(body_abilities && body->abilities && ability_movement_disabled(*body_abilities, *body->abilities));
        const auto aim_row = actions.size();
        if (aims) actions.push_back({i, LandChaseAction::Kind::aim, {}, {}, {}, {}, {leader->object, {}, leader->facing, false}});
        const auto aim_at = [&](const EntityId target, const math::Vec3& point) {
            if (aims) actions[aim_row].body_aim = land_body_aim(*leader, body->state.position, target, point);
        };
        const auto aim_held = [&] { // the scan holds only a target in reach
            const auto held = land.combat_state.targets.find(squad.object);
            const auto* found = held == land.combat_state.targets.end() ? nullptr : land_live_unit(live, held->second.first);
            if (found != nullptr) aim_at(found->state.entity_id, found->state.position);
        };
        const bool point_order = root->state.order.kind == OrderKind::face && body && body->abilities
            && land_point_gun(land, *leader);
        const bool walking = (attacks || point_order) && land_squad_under_way(land, squad);
        const bool due = tick >= root->state.order.issued_tick
            && (tick - root->state.order.issued_tick) % land_chase_cadence_frames == 0;
        // WLAB-35. The point replaces the directed attack, so it has no
        // target entity. Use the same path planner and the physical body's
        // reach. The path may lead farther in, but the first sample in
        // range ends the approach without moving the mark.
        // A standing walker's first travel is two samples after the mark.
        // The first admits the approach and the second opens the start clip.
        const bool point_due = point_order && leader->walker.pivot_ticks[0] && leader->state == LandWalkState::stopped
            ? tick > root->state.order.issued_tick && (tick - root->state.order.issued_tick == 1 || due) : due;
        if (point_order && (walking || point_due) && squad.speed_limit() > Fixed{}) {
            const auto* profile = session.abilities.find(body->state.type_id);
            const auto area = profile ? ability_slot(*profile, AbilityKind::barrage) : std::nullopt;
            if (area && !body->abilities->slots[*area].active && body->abilities->slots[*area].position) {
                const auto& point = *body->abilities->slots[*area].position;
                const auto reach = session.targeting_range(*body);
                if (!reach || *reach <= Fixed{}) continue;
                if (within_range(body->state.position, point, *reach, RangeMetric::planar)) {
                    if (walking) {
                        const auto* guns = session.combat.find(body->state.type_id);
                        if (guns) actions.push_back({i, LandChaseAction::Kind::plant, {point.x, point.y}, {}, {},
                            land_barrage_yaw(*guns)});
                    }
                } else if (walking && squad.order == LandMoveOrder::following && !squad.has_formation && !squad.turning
                    && !squad.generic_team && !squad.temporary_first && !squad.awaiting_splice && !land.searches.contains(squad.object)
                    && squad.path.nodes.size() == 2 && squad.next_node == 1 && !leader->walker.pivot.clip
                    && leader->walker.frames[1] && leader->profile.start_clock && leader->profile.deceleration > Fixed{}) {
                    // FC-44, WLAB-35. End-move forces an immediate path
                    // check for the marker, even though it has not moved.
                    if (leader->state == LandWalkState::stopping && !leader->terrain_blocked
                        && (leader->transition_frame > Fixed{} || (!leader->walker.variant && leader->speed > Fixed{}))) {
                        const auto slot = detail::approach_slot(body->state.position, point, *reach);
                        if (!slot) return Result::failure(slot.error());
                        actions.push_back({i, LandChaseAction::Kind::restart, {slot.value().x, slot.value().y}});
                    } else {
                        // WLAB-35: work backwards in ten-unit samples from
                        // the accepted slot while still in weapon range.
                        const auto dx = math::subtract(point.x, squad.path.nodes.back().x);
                        const auto dy = math::subtract(point.y, squad.path.nodes.back().y);
                        if (!dx || !dy) return Result::failure(!dx ? dx.error() : dy.error());
                        const auto radius = math::length(math::Vec2{dx.value(), dy.value()});
                        if (!radius) return Result::failure(radius.error());
                        constexpr auto step = 10 * Fixed::scale;
                        const auto samples = (reach->raw() - radius.value().raw()) / step;
                        if (samples > 0)
                            actions.push_back({i, LandChaseAction::Kind::clip, {}, {}, Fixed::from_raw(samples * step)});
                    }
                } else if (!walking && !land.duel(squad.object) && !land.garrison_entries.contains(squad.object)
                    && !land_squad_jumping(land, i) && !land.movement.builder_locked(i)
                    && !leader->gates.animation_prevents_movement && !ability_movement_disabled(*profile, *body->abilities)) {
                    const auto slot = detail::approach_slot(body->state.position, point, *reach);
                    if (!slot) return Result::failure(slot.error());
                    actions.push_back({i, LandChaseAction::Kind::walk, {slot.value().x, slot.value().y}});
                }
                continue;
            }
        }
        if (!attacks || land_live_unit(live, root->state.order.target) == nullptr) {
            aim_held();
            if (const auto turned = found_turn(i, *leader, body, root->state.order); !turned) return Result::failure(turned.error());
            continue;
        }
        const auto* target = land_live_unit(live, root->state.order.target);
        if (body == nullptr || target == nullptr || squad.speed_limit() <= Fixed{}) continue;
        // LR6-18: a strafing craft flies at its target from any distance by itself; its squad's anchor stays put.
        const auto flight = land.member_clearance.find(body->state.type_id);
        if (!squad.generic_team && flight != land.member_clearance.end() && flight->second.flying) continue;
        const auto reach = session.targeting_range(*body);
        if (!reach || reach->raw() <= 0) continue;
        // A fogged target is neither walked to nor fired at (LC-90): the order stays, a standing squad stays put and one
        // already under way finishes the walk it has.
        if (session.fog) {
            const auto player = std::find_if(players.begin(), players.end(),
                [owner = root->state.owner](const auto& value) { return value.player_id == owner; });
            if (player == players.end()) continue;
            const auto seat = static_cast<std::size_t>(player - players.begin());
            const auto published = std::lower_bound(instances.begin(), instances.end(), target->state.entity_id,
                [](const auto& row, const EntityId key) { return row.entity_id < key; });
            if (published == instances.end() || published->entity_id != target->state.entity_id
                || !(published->visible_to & (std::uint64_t{1} << seat))) {
                aim_held();
                if (const auto turned = found_turn(i, *leader, body, root->state.order); !turned) return Result::failure(turned.error());
                continue;
            }
        }
        if (!walking && !due && !aims) continue;
        // WLAB-55: a caster stands where its drain started. That can be farther out than its guns reach.
        if (land.movement.single_body(i) && std::any_of(land.ongoing_effects.begin(), land.ongoing_effects.end(), [leader](const auto& effect) {
                const auto* drain = std::get_if<LandDrain>(&effect);
                return drain && drain->charged && drain->ready == 0 && drain->victims.caster == leader->object;
            })) continue;
        const auto planar = [](const math::Vec3& at) { return math::Vec3{at.x, at.y, Fixed{}}; };
        // A formation attacks from its squad position. A lone vehicle's body trails its path anchor while it drives: the
        // body fires and deploys, so the body counts.
        const auto here = land_squad_position(land, squad, body->state.type_id).value_or(body->state.position);
        const auto wrapper = std::find_if(squads.begin(), squads.end(),
            [target](const auto& row) { return row.object == target->state.entity_id; });
        std::optional<math::Vec3> team;
        if (wrapper != squads.end()) {
            // Its nearest living member stands for its type; a squad without one is no target.
            const auto roster = static_cast<std::size_t>(wrapper - squads.begin());
            const LiveUnit* nearest = nullptr;
            for (const auto& member : members) {
                if (member.squad != roster || (left(member.object) && leaders[roster] && !left(leaders[roster]->object))) continue;
                const auto* candidate = land_live_unit(live, member.object);
                if (candidate == nullptr || (candidate->durability && candidate->durability->hull.raw() <= 0)) continue;
                if (nearest == nullptr || detail::combat_detail::UnitCombat::closer(planar(here), planar(candidate->state.position),
                        planar(nearest->state.position))) nearest = candidate;
            }
            if (nearest == nullptr) continue;
            target = nearest;
            team = land_squad_position(land, *wrapper, target->state.type_id);
        }
        // One answer for the whole squad, the same that lets its guns fire and a launcher deploy.
        detail::CombatUnit shape;
        shape.id = target->state.entity_id;
        shape.type_id = target->state.type_id;
        shape.position = target->state.position;
        shape.profile = session.combat.find_target_type(target->state.type_id);
        shape.footprint = session.combat.footprint(target->state.type_id);
        shape.deployed_extents = session.deployed_extents(target->state.entity_id, shape.footprint);
        shape.durability = target->durability ? &*target->durability : nullptr;
        shape.durability_profile = session.health_profile(*target);
        shape.squad_position = team;
        const auto transform = unit_transform(*target);
        if (!transform) return Result::failure(transform.error());
        shape.transform = transform.value();
        const auto* guns = session.combat.find(body->state.type_id);
        const auto gun = detail::body_weapon(guns, land.alternate_projectile(body->state.entity_id));
        const auto within = [&](const math::Vec3 from, const Fixed distance) {
            return detail::land_in_reach(&session.combat, &session.motion, guns, shape, from,
                distance, root->state.order.hardpoint, body->script_view ? body->script_view->targeting_set : std::nullopt, gun);
        };
        const auto reached = within(here, *reach);
        if (!reached) return Result::failure(reached.error());
        const bool holds = reached.value();
        const auto aim = planar(shape.squad_position.value_or(shape.position));
        const auto minimum = guns != nullptr ? guns->min_attack_distance : Fixed{};
        // Too close (debug build): within the minimum plus the target's half size (target_minimum_reach). A type that
        // blocks the ground (LAND_OBSTACLE) counts from its centre, by the minimum alone, also when it was built in the battle.
        auto closest = minimum;
        // A walk out aims at least a fifth of the way from the minimum to the attack distance (debug build).
        auto standoff = Fixed::from_raw(minimum.raw() + std::max<std::int64_t>(reach->raw() - minimum.raw(), 0) / 5);
        auto opening = minimum; // what the first ring makes up for
        const auto& obstacles = land.content.obstacle_types;
        const bool obstacle = std::binary_search(obstacles.begin(), obstacles.end(), shape.type_id);
        if (holds && minimum > Fixed{} && !obstacle) {
            const auto sized = detail::target_minimum_reach(&session.motion, shape, here, minimum);
            if (!sized) return Result::failure(sized.error());
            closest = sized.value().closest;
            // Ours: never short of the minimum plus the larger half size, or a squad at its goal could still be too close for
            // good. The stock AT-AT's 49 is less than the fifth of an AT-AT (62), an SPMA-T (56) and an MPTL (60).
            const auto clear = math::add(sized.value().widest, Fixed::from_raw(Fixed::scale));
            if (!clear) return Result::failure(clear.error());
            // The first ring widens with the goal, or a small squad could run out of rings before it.
            if (clear.value() > standoff) {
                opening = Fixed::from_raw(minimum.raw() + clear.value().raw() - standoff.raw());
                standoff = clear.value();
            }
        }
        const bool close = holds && minimum > Fixed{} && within_range(planar(here), aim, closest, RangeMetric::planar);
        if (holds && !close) aim_at(shape.id, shape.position);
        // LC-23, LC-31: a single crusher aims at the victim itself. Permission belongs to the later damage test.
        const bool crush = close && !squad.has_formation && guns && shape.profile && guns->can_crush(*shape.profile);
        // A turn on the spot walks a route that ends where the squad stands.
        const auto route = land.requests.find(squad.object);
        // The shared path can remap a slot at departure, or narrow it at a corner.
        const auto route_end = [&] {
            const auto end = squad.formation && !squad.path.nodes.empty() ? squad.path.nodes.back() : route->second.end;
            return math::Vec3{end.x, end.y, Fixed{}};
        };
        const bool pivoting = squad.order == LandMoveOrder::following && !land.searches.contains(squad.object)
            && route != land.requests.end() && route->second.end == squad.position;
        // It goes on while the target is too close, and stops as soon as it is not (below), short of the route's end.
        const bool leaving = close && route != land.requests.end()
            && detail::combat_detail::UnitCombat::closer(aim, planar(here), {route->second.end.x, route->second.end.y, Fixed{}});
        bool blocked = false;
        if (due && holds && !close && (!walking || pivoting)) {
            const auto turret = land_turret_blocked(guns, *body, shape);
            if (!turret) return Result::failure(turret.error());
            blocked = turret.value();
        }
        if (pivoting && holds && !close) {
            // The turn runs to its heading, which follows the target while the turret still cannot point at it.
            if (!squad.turning) actions.push_back({i, LandChaseAction::Kind::stop, {}});
            else if (blocked) actions.push_back({i, LandChaseAction::Kind::turn, {shape.position.x, shape.position.y}});
            continue;
        }
        if (walking && crush && route != land.requests.end()
            && route->second.end == math::Vec2{shape.position.x, shape.position.y}) continue;
        // A crusher keeps driving when its victim walks on: it takes the new position on the next cadence frame below.
        if (walking && holds && leaving && !crush) continue;
        if (walking && !pivoting && squad.formation) {
            const auto group = land.walking_formations.find(squad.formation);
            if (group != land.walking_formations.end() && group->second.slots.size() > 1) {
                // LMF-06: heroes lead, then shorter ranges. Only the last rank
                // still on the shared route is considered for an early stop.
                const bool hero = leader->source.named_hero || leader->source.generic_hero;
                const auto priority = std::pair{!hero, hero ? Fixed{} : *reach};
                auto& rear = ranks[squad.formation];
                if (priority > rear.priority) {
                    rear.priority = priority;
                    rear.ready = true;
                    rear.members.clear();
                }
                if (priority == rear.priority) {
                    rear.members.push_back(i);
                    rear.ready &= holds && !close;
                    if (rear.ready && !land.base_shields.empty()) {
                        const auto margin = land.movement.hard_radius(i);
                        rear.ready = margin && !land_attack_shield_between(land, live, session.snapshot_players,
                            body->state.owner, guns, *margin, here, shape.squad_position.value_or(shape.position));
                    }
                }
                if (holds && !close) continue;
            }
        }
        if (walking && holds && !crush) {
            // LC-29: a walk goes on to the margin inside the edge of the reach: the plain attack distance from a target squad,
            // the wall distance less 10 from a building. At the edge itself a hardpoint gun, which tests its own range,
            // could not fire. It stops earlier when it brings the squad no nearer.
            const bool nearer = route != land.requests.end() && detail::combat_detail::UnitCombat::closer(aim, route_end(), planar(here));
            const auto inside = within(here, std::max(Fixed::from_raw(reach->raw() - detail::land_squad_reach_margin.raw()), Fixed{}));
            if (!inside) return Result::failure(inside.error());
            if (!nearer || inside.value())
                actions.push_back({i, LandChaseAction::Kind::stop, {}});
            continue;
        }
        if (holds && !close && !blocked) {
            // A packed artillery piece that reached its range deploys to fire (WLAB-17). The session asks the order's own
            // deploy test first; a refusal retries on the cadence.
            if (!walking && due && leader->state == LandWalkState::stopped && !land.movement.builder_locked(i)
                && land.order_artillery(squad, body->state.type_id, session.combat))
                actions.push_back({i, LandChaseAction::Kind::deploy, {}});
            continue;
        }
        if (!due || land.duel(squad.object) || land.garrison_entries.contains(squad.object) || land_squad_jumping(land, i)
            || land.movement.builder_locked(i) || leader->gates.animation_prevents_movement) continue;
        // A newly accepted group Attack has already dropped each old route. Its
        // members can still be in motion and must take part in this tick's plan.
        const auto entry = approaches.find(squad.object);
        if (!walking && (entry == approaches.end() || holds)) {
            // Starting from rest needs the stop to have finished (LC-83: the final stop signal can be absent after braking).
            const bool at_rest = leader->profile.walk_transition && leader->state == LandWalkState::stopping
                && leader->speed == Fixed{} && !leader->gates.stop_point && !leader->gates.stop_almost_finished;
            if (leader->state != LandWalkState::stopped && leader->state != LandWalkState::deployed && !at_rest) continue;
        }
        const auto* profile = session.abilities.find(body->state.type_id);
        if (profile && body->abilities && ability_movement_disabled(*profile, *body->abilities)) continue;
        if (blocked) {
            actions.push_back({i, LandChaseAction::Kind::turn, {shape.position.x, shape.position.y}});
            continue;
        }
        if (crush) {
            actions.push_back({i, LandChaseAction::Kind::crush, {shape.position.x, shape.position.y}});
            continue;
        }
        if (close) {
            actions.push_back({i, LandChaseAction::Kind::leave, {aim.x, aim.y}, opening, standoff});
            continue;
        }
        // A grenade gun's arc can be shorter than its authored range: the walk is planned to where one reaches.
        const auto distance = detail::land_approach_distance(&session.combat, &session.motion, guns, shape, here, *reach,
            root->state.order.hardpoint, body->script_view ? body->script_view->targeting_set : std::nullopt, gun);
        if (!distance) return Result::failure(distance.error());
        const auto slot = detail::approach_slot(planar(here), aim, distance.value());
        if (!slot) return Result::failure(slot.error());
        const math::Vec2 goal{slot.value().x, slot.value().y};
        // The entire formation waits for one path. Once walking, a lateral slot that still
        // reaches the target must not be replaced by a radial path through its neighbours.
        if (squad.formation && land.formations.contains(squad.formation)) continue;
        // LC-29: the original also maps a single remaining formation around the target.
        // An immobile body can be outside reach even though its old path ends inside it.
        // Leave live turns, contact detours and searches to their own services.
        const bool retry = tick > root->state.order.issued_tick && land.content.formation.attack_authored
            && land_body_free(land, i, *leader, body->state.type_id) && !squad.turning
            && !land.movement.held_by_contact(i) && !land.searches.contains(squad.object)
            && (leader->state == LandWalkState::stopped || leader->state == LandWalkState::deployed);
        if (walking && !pivoting && !retry) {
            // The walk already heads for this slot's neighbourhood: a quarter of the reach keeps a moving target from
            // restarting the path every second.
            Fixed tolerance;
            if (route != land.requests.end() && math::try_divide(*reach, Fixed::from_raw(4 * Fixed::scale), tolerance)) {
                const auto planned = route_end();
                // A lone retry can also be lateral. Its route outlives the command's
                // formation, so check the destination before replacing it on a later tick.
                if (squad.formation || (land.content.formation.attack_authored && !squad.has_formation
                        && !squad.generic_team && land.movement.single_body(i))) {
                    const auto reaches = within({planned.x, planned.y, here.z}, *reach);
                    if (!reaches) return Result::failure(reaches.error());
                    if (reaches.value()) continue;
                }
                if (within_range(planned, {goal.x, goal.y, Fixed{}}, tolerance, RangeMetric::planar)) continue;
            }
        }
        if (entry != approaches.end() || retry) {
            const auto [front, side] = detail::hard_half_sizes(&session.motion, shape);
            const auto extension = root->state.order.hardpoint == attack_hull
                ? std::min(front, side) : detail::target_soft_radius(&session.motion, shape);
            const math::Vec2 centre{aim.x, aim.y};
            Fixed radius, range;
            if (math::try_length({front, side}, radius) && math::try_add(distance.value(), extension, range)) {
                if (entry != approaches.end()) {
                    entry->second.target = centre;
                    entry->second.target_id = shape.id;
                    entry->second.radius = radius;
                    entry->second.distance = range;
                } else {
                    const std::array single{squad.object};
                    const auto plans = plan_land_group_move(land, single, centre, {{squad.object, range}}, 0,
                        LandAttackLayout{radius, shape.id, &retry_places});
                    if (plans && !plans->empty()) {
                        const auto end = plans->front().destination;
                        const auto reaches = within({end.x, end.y, here.z}, *reach);
                        if (!reaches) return Result::failure(reaches.error());
                        if (reaches.value()) {
                            retry_places.emplace(squad.object, LandAttackPlace{end, plans->front().heading});
                            actions.push_back({i, LandChaseAction::Kind::approach, end});
                            continue;
                        }
                    }
                }
            }
        }
        actions.push_back({i, LandChaseAction::Kind::walk, goal});
    }
    const auto individual = actions.size();
    for (const auto& [lead, rear] : ranks) {
        if (!rear.ready) continue;
        for (const auto i : rear.members) {
            if (land.movement.body_overlapped(i, {})) continue;
            actions.push_back({i, LandChaseAction::Kind::stop, {}});
        }
    }
    if (actions.size() != individual)
        std::stable_sort(actions.begin(), actions.end(), [](const auto& a, const auto& b) { return a.squad < b.squad; });
    return Result::success(std::move(actions));
}

} // namespace eawr::sim::tactical::session_detail
