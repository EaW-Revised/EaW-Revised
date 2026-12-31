#include "session_impl.hpp"
#include "motion_internal.hpp"
#include "pathfind_internal.hpp"
#include "session_tick.hpp"
#include "session_cmd.hpp"
#include "session_land_combat_internal.hpp" // include-guard: keep
#include "session_land_formation.hpp"
#include "session_land_garrison.hpp"
#include "session_land_control.hpp"
#include "session_land_hunt.hpp"
#include "session_land_duel.hpp"
#include "session_land_chase.hpp"
#include "session_land_direct.hpp"
#include "session_land_sites.hpp"
#include "land_phase_internal.hpp"
#include "tactical_internal.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/core/object_type_crc.hpp"
#include "eawr/core/text.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/tactical/fighters.hpp"
#include "eawr/sim/tactical/land_path.hpp"
#include "eawr/sim/replay.hpp"

#include <algorithm>
#include <iterator>
#include <array>
#include <limits>
#include <map>
#include <set>

namespace eawr::sim::tactical {
namespace {
using math::Fixed;
using math::Vec2;
core::Result<void> invalid(const char* message) {
    return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, message));
}

// LR13-12. Sample each side independently. Shorten a blocked arm to the admitted portion
// of the line, with no body radius. A zero reach contributes the centre sample.
struct GroundSample { Fixed reach, height; };
GroundSample ground_sample(const LandOccupancy& grid, const LandMovingMember& member, Vec2 axis,
    Fixed reach, Fixed centre, bool from_water) {
    const auto& terrain = grid.terrain();
    GroundSample result{Fixed{}, centre};
    const auto sample = [&](Fixed distance) {
        Fixed dx, dy;
        Vec2 at;
        if (!math::try_multiply(axis.x, distance, dx) || !math::try_multiply(axis.y, distance, dy)
            || !math::try_add(member.position.x, dx, at.x) || !math::try_add(member.position.y, dy, at.y)) return false;
        const auto z = terrain.height_at(at.x, at.y);
        if (!z || !land_segment_admitted(grid, member.position, at, Fixed{}, member.mask)) return false;
        result = {distance, from_water ? std::max(*z, terrain.water()->height) : *z};
        return true;
    };
    if (!sample(reach)) {
        while (reach.raw() - result.reach.raw() > 1) {
            const auto mid = Fixed::from_raw(result.reach.raw() + (reach.raw() - result.reach.raw()) / 2);
            if (!sample(mid)) reach = mid;
        }
    }
    return result;
}

// LR6-15. The previous hull rotation carries pitch through orders and checkpoints.
// Idle recovery can cross multiple waypoints. A move can carry past its last node.
bool climb_land_member(const LandTerrain& terrain, UnitState& state, const LandMovingMember& member,
                       Fixed floor, Fixed hover, Fixed lift, const math::Vec3& origin,
                       const math::Quat& orientation, const math::Vec3& goal, std::span<const Vec2> prediction,
                       bool fly_through, std::span<const session_detail::LandSession::FlightRoof> roofs) {
    using motion_detail::whole;
    motion_detail::Calc calc;
    const auto matrix = math::to_matrix(orientation, {});
    if (!matrix) return false;
    const auto& axes = matrix.value().rows;
    const auto previous = calc.atan2_deg(calc.neg(axes[2][0]), calc.length(axes[0][0], axes[1][0]));
    auto& pos = state.position;
    auto dx = calc.sub(pos.x, origin.x), dy = calc.sub(pos.y, origin.y);
    const auto speed = member.strafe_leg == LandStrafeLeg::inbound && (dx != Fixed{} || dy != Fixed{})
        ? calc.div(member.speed, whole(logical_frames_per_second)) : calc.length(dx, dy);
    const auto range = calc.length(calc.sub(goal.x, pos.x), calc.sub(goal.y, pos.y));
    auto limit = whole(30);
    if (goal.z < origin.z && range > Fixed{})
        limit = std::min(limit, calc.atan2_deg(calc.sub(origin.z, goal.z), range));
    auto height = goal.z;
    auto x = pos.x, y = pos.y;
    const auto& water = terrain.water();
    const auto budget = calc.div(member.profile.turn_rate, whole(logical_frames_per_second));
    auto yaw = member.facing;
    bool past_goal = false;
    for (int frame = 0; frame < 60; ++frame) {
        const auto sample = terrain.height_at(x, y);
        if (!sample) break;
        auto requested = calc.add(*sample, hover);
        if (water && water->mode) requested = std::max(requested, water->height);
        if (requested > height)
            height = calc.add(height, calc.mul(calc.sub(requested, height), calc.div(whole(60 - frame), whole(60))));
        if (frame == 59 || speed == Fixed{}) break;
        if (!prediction.empty()) {
            x = prediction[static_cast<std::size_t>(frame)].x;
            y = prediction[static_cast<std::size_t>(frame)].y;
            continue;
        }
        // A flyer continues along the incoming tangent while acquiring its
        // recovery path. Include terrain beyond the destination in the climb.
        if (!past_goal) {
            const auto ahead_x = calc.sub(goal.x, x), ahead_y = calc.sub(goal.y, y);
            if (calc.length(ahead_x, ahead_y) <= speed) {
                if (!fly_through) break;
                past_goal = true;
            } else {
                const auto bearing = math::atan2_turn(ahead_y, ahead_x);
                if (!bearing) return false;
                const auto turn = math::wrap_turn(calc.sub(bearing.value(), yaw));
                yaw = math::wrap_turn(calc.add(yaw, std::clamp(turn, calc.neg(budget), budget)));
            }
        }
        const auto axis = math::sin_cos_turn(yaw);
        x = calc.add(x, calc.mul(axis.cosine, speed));
        y = calc.add(y, calc.mul(axis.sine, speed));
    }
    // LR6-16. The same-frame tracking query spans the chord to the last
    // forecast point. The two directional reaches change along the chord.
    if (!roofs.empty()) {
        LinearQuery query;
        query.start = {pos.x, pos.y};
        query.end = {x, y};
        query.facing = pathfind_detail::unit(calc, pathfind_detail::minus(calc, query.end, query.start));
        query.x_extent = member.hard_x;
        query.y_extent = member.hard_y;
        for (const auto& roof : roofs) {
            if (roof.top <= height) continue;
            const auto& box = roof.footprint;
            TrackedLeaf leaf;
            leaf.start = leaf.end = box.centre;
            leaf.facing = {box.cosine, box.sine};
            leaf.x_extent = box.half_x;
            leaf.y_extent = box.half_y;
            if (pathfind_detail::linear_intersection(calc, query, leaf, query.start, query.end, leaf.start,
                    leaf.end, pathfind_detail::facing_of(query))) height = roof.top;
        }
    }
    const auto gap = std::clamp(calc.sub(height, origin.z), whole(-100), whole(100));
    if (gap > Fixed{}) limit = whole(30);
    const auto desired = calc.div(calc.mul(calc.neg(limit), gap), whole(100));
    lift = std::max(lift, Fixed{});
    const auto pitch = std::clamp(desired, calc.sub(previous, lift), calc.add(previous, lift));
    const auto tangent = calc.div(calc.sin_deg(pitch), calc.cos_deg(pitch));
    pos.z = std::max(floor, calc.sub(origin.z, calc.mul(speed, tangent)));
    const auto rotation = craft_rotation(CraftState{{}, pitch, calc.mul(member.hull_facing(), whole(360)), {}, false});
    if (!rotation || !calc.ok()) return false;
    state.rotation = rotation.value();
    return true;
}
}

// Rebuild from the planar pose, never from a previously lifted or tilted body.
bool session_detail::LandSession::pose_deployment(UnitState& state, const LandMovingMember& member) const {
    Fixed degrees;
    if (!math::try_multiply(member.hull_facing(), Fixed::from_raw(360 * Fixed::scale), degrees)) return false;
    const auto rotation = yaw_rotation(degrees);
    if (!rotation) return false;
    state.rotation = rotation.value();
    state.position.z = occupancy.terrain().height_at(member.position.x, member.position.y).value_or(Fixed{});
    return pose_member(state, member, false);
}

bool session_detail::LandSession::pose_member(UnitState& state, const LandMovingMember& member, bool grounded,
    const math::Vec3* flight_origin, const math::Quat* orientation, const math::Vec3* destination) const {
    const auto found = member_clearance.find(state.type_id);
    if (found == member_clearance.end()) return true;
    const auto& pose = found->second;
    const auto& water = occupancy.terrain().water();
    const bool floor = water && water->mode && pose.from_water;
    auto& z = state.position.z;
    if (floor) z = std::max(z, water->height);
    if (!pose.flying && (pose.length > Fixed{} || pose.width > Fixed{})) {
        const auto centre = z;
        const auto direction = math::sin_cos_turn(member.hull_facing());
        const auto neg = [](Fixed value) { return Fixed::from_raw(-value.raw()); };
        constexpr auto degrees = Fixed::from_raw(360 * Fixed::scale);
        CraftState facing;
        // Local +X is forward. Positive pitch drops the nose, positive roll lifts local +Y.
        const auto slope = [&](Fixed span, Vec2 axis, Fixed& angle, bool longitudinal) {
            if (span.raw() <= 0) return true;
            const auto half = Fixed::from_raw(span.raw() / 2);
            const auto a = ground_sample(occupancy, member, axis, half, centre, floor);
            const auto b = ground_sample(occupancy, member, {neg(axis.x), neg(axis.y)}, half, centre, floor);
            Fixed rise, run;
            if (!math::try_subtract(a.height, b.height, rise) || !math::try_add(a.reach, b.reach, run)) return false;
            if (rise == Fixed{}) return true;
            const auto turns = math::atan2_turn(rise, run);
            if (!turns || !math::try_multiply(turns.value(), degrees, angle)) return false;
            if (!longitudinal) return true;
            // LR13-13: the lift depends on the longitudinal samples alone.
            const auto lift = rise.raw() / 5;
            return math::try_add(z, Fixed::from_raw(lift < 0 ? -lift : lift), z);
        };
        if (!slope(pose.length, {neg(direction.cosine), neg(direction.sine)}, facing.pitch, true)
            || !slope(pose.width, {neg(direction.sine), direction.cosine}, facing.roll, false)) return false;
        if (facing.pitch != Fixed{} || facing.roll != Fixed{}) {
            if (!math::try_multiply(member.hull_facing(), degrees, facing.yaw)) return false;
            const auto rotation = craft_rotation(facing);
            if (!rotation) return false;
            state.rotation = rotation.value();
        }
    }
    if (!pose.flying) return math::try_add(z, member.hover, z);
    if (grounded || !flight_origin) return true;
    const auto base = water && water->mode ? std::max(z, water->height) : z;
    std::array<Vec2, 59> prediction;
    std::span<const Vec2> forecast;
    const auto& group = movement.squads()[member.squad];
    const bool fly_through = !group.generic_team && pose.loiter > Fixed{} && state.order.kind != OrderKind::attack;
    if (member.strafe_leg == LandStrafeLeg::inbound) {
        if (!LandMovement::predict_approach(member, prediction)) return false;
        forecast = prediction;
    } else if (fly_through && (group.order == LandMoveOrder::reached || group.order == LandMoveOrder::dropped)) {
        if (!movement.predict_recovery(occupancy.terrain(), member, pose.loiter, content.flight_expansion, prediction))
            return false;
        forecast = prediction;
    }
    return orientation && destination && climb_land_member(occupancy.terrain(), state, member, base, pose.height,
        pose.lift, *flight_origin, *orientation, *destination, forecast, fly_through, flight_roofs);
}

namespace {
struct LandPlanBox { Vec2 half, centre; };

bool land_box_at(const LandPlanBox& plan, PlacementBox& box) {
    return math::try_subtract(plan.centre.x, plan.half.x, box.min_x) && math::try_subtract(plan.centre.y, plan.half.y, box.min_y)
        && math::try_add(plan.centre.x, plan.half.x, box.max_x) && math::try_add(plan.centre.y, plan.half.y, box.max_y);
}

// PL-02: the box a new object is tried with, in model axes (X lies across the facing, the front is -Y). Its centre need
// not be the body's position: a walker's neck reaches far ahead. Content without a model box (ours) falls back to the
// authored hard extents, which lie along and across the facing, then to the radius, both centred.
LandPlanBox land_tried_plan(const LandMemberBinding& body) {
    if (body.model_half.x > Fixed{} && body.model_half.y > Fixed{}) return {body.model_half, body.model_centre};
    if (body.hard_x > Fixed{} && body.hard_y > Fixed{}) return {{body.hard_y, body.hard_x}, {}};
    return {{body.locomotion.radius, body.locomotion.radius}, {}};
}

// PL-05: the world box a body standing at `position` blocks a console spawn with.
bool land_block_box(const LandMemberBinding& body, const Vec2 position, const Fixed facing, std::vector<PlacementBox>& boxes) {
    const auto plan = body.world_half.x > Fixed{} && body.world_half.y > Fixed{}
        ? LandPlanBox{body.world_half, body.world_centre} : land_tried_plan(body);
    PlacementBox box;
    Fixed degrees;
    if (!land_box_at(plan, box) || !math::try_multiply(facing, Fixed::from_raw(360 * Fixed::scale), degrees)) return false;
    const auto bounds = blocker_bounds(box, {position.x, position.y, {}}, degrees);
    if (!bounds) return false;
    boxes.push_back(bounds.value());
    return true;
}

// RCC-031a: the original's free-spot test. No mover is passed, so the cell under the centre alone must be Clear, whatever
// the body's own movement class may cross.
bool land_console_query(const LandMemberBinding& body, const std::uint32_t clear_bit, const Fixed facing,
    LandSpawnFilter& filter, LandPlacementQuery& query) {
    filter.admitted = query.desired;
    const auto plan = land_tried_plan(body);
    query.mask = clear_bit; query.radius = {};
    query.creation = land_creation_rings(plan.half.x, plan.half.y, facing);
    return land_box_at(plan, filter.tried);
}
} // namespace

bool session_detail::land_block_movers(const LandSession& land, LandSpawnFilter& filter) {
    std::map<TypeId, const LandMemberBinding*> bodies;
    for (const auto& company : land.content.companies)
        for (const auto& body : company.members) bodies.emplace(body.type, &body);
    for (const auto& member : land.movement.members()) {
        const auto bound = land.bindings.find(member.object);
        const auto found = bound == land.bindings.end() ? bodies.end() : bodies.find(bound->second.first);
        LandMemberBinding stand_in;
        stand_in.locomotion = member.profile; stand_in.hard_x = member.hard_x; stand_in.hard_y = member.hard_y;
        if (!land_block_box(found == bodies.end() ? stand_in : *found->second, member.position, member.hull_facing(), filter.boxes))
            return false;
    }
    return true;
}

namespace {
// LC-43/79/80: the slots of one exact layout share axes. Test the hard boxes before rotating
// them (and a turned squad before its turn), so even zero-gap neighbours can touch without a
// fixed-point round trip through yaw.
// Incomplete geometry keeps the existing disc test. World bodies are always tested separately.
bool land_slot_fits(const LandCompanyBinding& binding, const std::vector<LandSpawnSlot>& slots, std::size_t i) {
    const auto separated = [](Fixed a, Fixed b, Fixed half_a, Fixed half_b) {
        Fixed distance, sum;
        return math::try_subtract(std::max(a, b), std::min(a, b), distance)
            && math::try_add(half_a, half_b, sum) && distance >= sum;
    };
    const auto& member = binding.members[i];
    for (std::size_t j = 0; j < i; ++j) {
        const auto& peer = binding.members[j];
        if (!peer.type) continue;
        if (member.hard_x > Fixed{} && member.hard_y > Fixed{} && peer.hard_x > Fixed{} && peer.hard_y > Fixed{}) {
            const auto mine = slots[i].unturned.value_or(slots[i].local);
            const auto theirs = slots[j].unturned.value_or(slots[j].local);
            if (!separated(mine.x, theirs.x, member.hard_x, peer.hard_x)
                && !separated(mine.y, theirs.y, member.hard_y, peer.hard_y)) return false;
        } else if (LandSpawnFilter::overlaps({slots[i].position, member.locomotion.radius},
                       {slots[j].position, peer.locomotion.radius})) return false;
    }
    return true;
}

// WLPA-84: the world slot per member of a container team (rows layout, one squad cell after the other along the side
// axis), the planned squad of each member and the row-0 anchor member of each squad. A pure function of the binding, the
// entry position and the heading; shared by creation and by the reinforcement admission (LC-42/43).
struct LandContainerLayout {
    std::vector<LandSpawnSlot> spawn_at;
    std::vector<std::size_t> squad_of, anchor_of;
};
bool uses_container_layout(const auto& company) {
    return !company.members.empty() && company.members.front().create_team
        && company.team_type_authored && core::iequals(company.team_locomotor, "LAND_TEAM_CONTAINER_LOCOMOTOR");
}

core::Result<LandContainerLayout> land_container_layout(const LandCompanyBinding& binding, const Vec2 origin,
    const math::SinCos& direction) {
    using Layout = core::Result<LandContainerLayout>;
    const auto bad = [](const char* message) { return Layout::failure(detail::diagnostic(diagnostic_codes::invalid_setup, message)); };
    const auto& company = binding.company;
    LandContainerLayout layout;
    layout.spawn_at.resize(company.members.size());
    layout.squad_of.resize(company.members.size());
    auto& spawn_at = layout.spawn_at;
    auto& squad_of = layout.squad_of;
    auto& anchor_of = layout.anchor_of;
        const auto whole_company = units::plan_land_company(company);
        if (!whole_company) return bad("invalid land company expansion plan");
        const auto two = Fixed::from_raw(2 * Fixed::scale);
        const auto spacing_scale = Fixed::from_raw(land_formation_spacing_scale * Fixed::scale);
        const auto magnitude = [](Fixed value) { return value < Fixed{} ? Fixed::from_raw(-value.raw()) : value; };
        Fixed cursor;
        for (std::size_t group_index = 0; group_index < whole_company->squads.size(); ++group_index) {
            const auto& group = whole_company->squads[group_index].members;
            std::vector<LandRowsInput> inputs;
            std::vector<Fixed> half_cell;
            for (std::size_t k = 0; k < group.size(); ++k) {
                const auto& bound_member = binding.members[group[k]];
                Fixed gap, half_gap, half;
                if (!math::try_multiply(bound_member.formation_spacing.value_or(binding.formation_spacing), spacing_scale, gap)
                    || !math::try_divide(gap, two, half_gap) || !math::try_add(bound_member.hard_y, half_gap, half))
                    return bad("land spawn rows overflow");
                inputs.push_back({static_cast<EntityId>(k + 1), Fixed{}, Fixed::from_raw(static_cast<std::int64_t>(k) * Fixed::scale),
                    bound_member.hard_x, bound_member.hard_y, gap});
                half_cell.push_back(half);
                squad_of[group[k]] = group_index;
            }
            const auto slots = land_rows_layout(inputs);
            if (!slots) return bad("land spawn rows overflow");
            Fixed low, high, best;
            std::size_t anchor = 0;
            bool have_anchor = false;
            for (std::size_t k = 0; k < group.size(); ++k) {
                Fixed edge_low, edge_high, distance;
                if (!math::try_subtract((*slots)[k].y, half_cell[k], edge_low) || !math::try_add((*slots)[k].y, half_cell[k], edge_high)
                    || !math::try_add(magnitude((*slots)[k].x), magnitude((*slots)[k].y), distance))
                    return bad("land spawn rows overflow");
                if (k == 0 || edge_low < low) low = edge_low;
                if (k == 0 || edge_high > high) high = edge_high;
                // Only a row-0 member (forward offset zero) can stand on the entry point; the nearest one to the centre.
                if ((*slots)[k].x == Fixed{} && (!have_anchor || distance < best)) { best = distance; anchor = k; have_anchor = true; }
            }
            // The first squad stands on the entry point, as the container does in the stock spawn: its cell starts so that the
            // anchor member lies on the entry's side axis. Every later squad's cell starts where the previous one ended.
            if (group_index == 0 && !math::try_subtract(low, (*slots)[anchor].y, cursor)) return bad("land spawn rows overflow");
            Fixed shift, advance;
            if (!math::try_subtract(cursor, low, shift) || !math::try_subtract(high, low, advance)
                || !math::try_add(cursor, advance, cursor)) return bad("land spawn rows overflow");
            for (std::size_t k = 0; k < group.size(); ++k) {
                Fixed side_offset, t1, t2, t3, t4;
                if (!math::try_add((*slots)[k].y, shift, side_offset)
                    || !math::try_multiply(direction.cosine, (*slots)[k].x, t1) || !math::try_multiply(direction.sine, side_offset, t2)
                    || !math::try_subtract(t1, t2, t3) || !math::try_add(origin.x, t3, spawn_at[group[k]].position.x)
                    || !math::try_multiply(direction.sine, (*slots)[k].x, t1) || !math::try_multiply(direction.cosine, side_offset, t2)
                    || !math::try_add(t1, t2, t4) || !math::try_add(origin.y, t4, spawn_at[group[k]].position.y))
                    return bad("land spawn slot overflow");
                spawn_at[group[k]].local = {(*slots)[k].x, side_offset};
            }
            anchor_of.push_back(group[anchor]);
        }
    return Layout::success(std::move(layout));
}

core::Result<std::vector<LandSpawnSlot>> land_row_slots(const LandCompanyBinding& binding, const Vec2 origin,
    const math::SinCos& direction) {
    using Slots = core::Result<std::vector<LandSpawnSlot>>;
    // LC-79/80: the linear chain; each adjacent footprint contributes half its spacing times 20.
    std::vector<LandSpawnSlot> slots(binding.members.size());
    Fixed spacing, accumulated;
    if (!math::try_multiply(binding.formation_spacing, Fixed::from_raw(land_formation_spacing_scale * Fixed::scale), spacing))
        return Slots::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "land slot spacing overflow"));
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto& content = binding.members[i];
        if (!content.type) continue;
        if (i > 0) {
            const auto& previous = binding.members[i - 1];
            Fixed combined, additional, geometry, step;
            if (!math::try_add(previous.formation_spacing.value_or(binding.formation_spacing),
                    content.formation_spacing.value_or(binding.formation_spacing), combined)
                || !math::try_multiply(combined, Fixed::from_raw((land_formation_spacing_scale / 2) * Fixed::scale), additional)
                || !math::try_add(previous.hard_y, content.hard_y, geometry) || !math::try_add(geometry, additional, step)
                || !math::try_add(accumulated, step, accumulated))
                return Slots::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "land hard-footprint spacing overflow"));
        }
        Fixed dx, dy, x, y;
        if (!math::try_multiply(accumulated, direction.sine, dx) || !math::try_multiply(accumulated, direction.cosine, dy)
            || !math::try_subtract(origin.x, dx, x) || !math::try_add(origin.y, dy, y))
            return Slots::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "land spawn slot overflow"));
        slots[i] = {{x, y}, {Fixed{}, accumulated}, std::nullopt, Fixed{}, std::nullopt};
    }
    return Slots::success(std::move(slots));
}
}


// LC-01..LC-13, LC-79..LC-84: one company's creation at its entry pose: member placement, squad grouping and the squad
// wrappers. Used for the setup roster and for a landed reinforcement (LC-51); the filter holds the bodies already placed.
core::Result<void> TacticalSession::Impl::spawn_land_company(const LandTerrain& terrain, const UnitState& entry,
    const LandCompanyBinding& binding_row, LandMovement::Checkpoint& moving, std::vector<LiveUnit>& live, LandSpawnFilter& filter,
    EntityId& cursor, std::vector<LandPathRequest>* exact_paths, bool* identity_exhausted) {
    const auto* const binding = &binding_row;
    if (identity_exhausted) *identity_exhausted = false;
    const auto allocate = [&]() -> EntityId {
        if (!cursor || cursor == std::numeric_limits<EntityId>::max()) {
            if (identity_exhausted) *identity_exhausted = true;
            return invalid_entity_id;
        }
        return cursor++;
    };
    const auto yaw = yaw_degrees(entry.rotation);
    if (!yaw) return core::Result<void>::failure(yaw.error());
    const auto facing = math::divide(yaw.value(), Fixed::from_raw(360 * Fixed::scale));
    if (!facing) return core::Result<void>::failure(facing.error());
    const auto direction = math::sin_cos_turn(facing.value());
    const auto& company = binding->company;
    // LR5-13: `at_transport` members are created where the transport stands. Their `position` is their spot until the squads
    // are planned around it.
    const Vec2 transport{entry.position.x, entry.position.y};
    const bool unload = !filter.unload_slots.empty();
    const bool generic_company = core::to_lower(company.team_locomotor) == "team_locomotor";
    std::vector<std::uint8_t> created(company.members.size()), at_transport(company.members.size());
    std::vector<LandMovingMember> members(company.members.size());
    const bool container_layout = uses_container_layout(company);
    // WLPA-84: a container team spawns in its rows layout, one squad cell after the other along the side axis (the
    // team box), not as one long sideward row of the whole company. spawn_at holds the local and world slots;
    // anchor_of is the row-0 member of each planned squad nearest the layout centre, which becomes the squad position so
    // that the parent stands on ground a member was placed on.
    std::vector<LandSpawnSlot> spawn_at;
    std::vector<std::size_t> squad_of(company.members.size()), anchor_of;
    if (container_layout) {
        auto layout = land_container_layout(*binding, {entry.position.x, entry.position.y}, direction);
        if (!layout) return core::Result<void>::failure(layout.error());
        spawn_at = std::move(layout.value().spawn_at); squad_of = std::move(layout.value().squad_of);
        anchor_of = std::move(layout.value().anchor_of);
    } else {
        auto row = land_row_slots(*binding, {entry.position.x, entry.position.y}, direction);
        if (!row) return core::Result<void>::failure(row.error());
        spawn_at = std::move(row.value());
    }
    for (std::size_t i = 0; i < company.members.size(); ++i) {
        if (filter.drop_begin && (i < *filter.drop_begin || i >= *filter.drop_begin + 3)) continue;
        const auto& content = binding->members[i];
        const auto mask = terrain.movement_mask(company.members[i].movement_class);
        // A missing creation type is a failed member, not a replacement by a stock type.
        if (!content.type) continue;
        if (!mask) return invalid("land member movement class has no terrain mask");
        auto& member = members[i];
        member.source = company.members[i]; member.profile = content.locomotion; member.walker = content.walker; member.mask = *mask;
        member.collision_class = content.collision_class;
        member.facing = facing.value();
        if (member.profile.secondary_angle > Fixed{}) member.secondary_facing = math::wrap_turn(member.facing);
        member.hard_x = content.hard_x; member.hard_y = content.hard_y;
        if (!math::try_multiply(content.formation_spacing.value_or(binding->formation_spacing),
                Fixed::from_raw(land_formation_spacing_scale * Fixed::scale), member.gap)) return invalid("land member gap overflow");
        auto& desired = spawn_at[i].position;
        if (filter.ropes && filter.drop_begin) {
            const auto& rope = (*filter.ropes)[i - *filter.drop_begin];
            const auto& bone = *filter.drop_begin == 0 ? rope.first : rope.held;
            Fixed a, b, delta;
            if (!math::try_multiply(bone.y, direction.cosine, a) || !math::try_multiply(bone.x, direction.sine, b)
                || !math::try_add(a, b, delta) || !math::try_subtract(entry.position.x, delta, desired.x)
                || !math::try_multiply(bone.x, direction.cosine, a) || !math::try_multiply(bone.y, direction.sine, b)
                || !math::try_subtract(a, b, delta) || !math::try_add(entry.position.y, delta, desired.y))
                return invalid("troop deployment attachment overflow");
            filter.admitted = desired;
        }
        if (!filter.unload_slots.empty()) {
            desired = filter.unload_slots[i];
            filter.admitted = desired;
        }
        if (exact_paths && !land_slot_fits(*binding, spawn_at, i)) return invalid("land spawn slot is blocked");
        filter.radius = member.profile.radius;
        LandPlacementQuery query;
        query.mask = *mask; query.from = {entry.position.x, entry.position.y}; query.desired = desired;
        // The original searches a new team's place without an object, so without a radius and with no facing of its own: every
        // ring starts at heading zero, world +X (WLPA-25).
        query.facing = Fixed{}; query.filter = &filter;
        if (filter.nearest_free && !land_console_query(content, land->content.clear_bit, facing.value(), filter, query))
            return invalid("land spawn box overflow");
        // LR5-13/14: a transport creates its members where it stands and they walk to their spots. A soldier walks with his
        // squad (below). A spot the straight line from the transport cannot reach leaves a lone unit at the transport, on any
        // ground and on top of the others. A type that does not move off (`Should_Reinforcements_Move` off, or a flying
        // locomotor) stands on its spot at once, without the line test. A spot without room nearby is taken as it is, so a
        // transport loses nobody for lack of room; no route fits the body there, so it is not walked to either.
        // A generic team's members share one route without slots, so they still stand on their spots at once.
        const bool soldier = unload && company.members[i].create_team && !generic_company;
        const bool walks = soldier || (unload && !(company.members[i].create_team && generic_company)
            && !core::iequals(company.members[i].locomotor, "FLYING_LOCOMOTOR")
            && (i >= company.locomotion.size() || company.locomotion[i].reinforcements_move));
        const bool blocked = walks && !soldier && !land_segment_admitted(land->occupancy, transport, desired, Fixed{}, *mask);
        auto placement = blocked ? LandPlacement{LandPlacementStatus::exact, transport, 0}
            : soldier ? LandPlacement{LandPlacementStatus::exact, desired, 0} : land_find_open_position(land->occupancy, query);
        // DELIBERATE DIFFERENCE, the owner's decision is pending (LP-21): the original searches once for the whole team, ignores
        // every other unit and takes the wanted place when no ground is open. Ours searches per member and keeps new units off
        // each other. A body that finds no room on those few places therefore looks again with its own hard radius, on more and
        // wider rings, so a crowded start loses nobody.
        if (placement.status == LandPlacementStatus::none && !query.creation) {
            const auto hard = math::length(Vec2{member.hard_x > Fixed{} ? member.hard_x : member.profile.radius,
                member.hard_y > Fixed{} ? member.hard_y : member.profile.radius});
            query.radius = hard ? hard.value() : member.profile.radius;
            placement = land_find_open_position(land->occupancy, query);
        }
        at_transport[i] = walks && placement.status != LandPlacementStatus::none;
        if (unload && placement.status == LandPlacementStatus::none) placement = {LandPlacementStatus::exact, desired, 0};
        if (exact_paths && !filter.nearest_free && placement.status != LandPlacementStatus::exact) return invalid("land spawn slot is blocked");
        if (placement.status == LandPlacementStatus::none) continue;
        member.object = allocate();
        if (!member.object) return invalid("land member identity space exhausted");
        // LR5-13: reserve the immediately following identity for this vehicle's noncombat passenger.
        if (!member.source.unique_ground_unit.empty() && !allocate())
            return invalid("land passenger identity space exhausted");
        member.position = placement.position;
        created[i] = 1;
        if (filter.nearest_free) {
            if (!land_block_box(content, member.position, facing.value(),
                    member.position == desired ? filter.peer_boxes : filter.boxes)) return invalid("land spawn box overflow");
        } else if (blocked || (filter.admitted && member.position == *filter.admitted))
            filter.exact_peers.push_back({member.position, member.profile.radius});
        else if (!exact_paths) filter.bodies.push_back({member.position, member.profile.radius});
    }
    const auto plan = units::plan_land_company(company, created);
    if (!plan) return invalid("invalid land company expansion plan");
    if (plan->members.empty()) return core::Result<void>::success();
    std::vector<units::LandPlannedSquad> squads = plan->squads;
    if (!plan->forms_squads) for (const auto& member : plan->members) squads.push_back({{member.index}});
    bool first = true;
    for (const auto& group : squads) {
        if (live.size() + group.members.size() + 1 > max_units) return invalid("land expansion exceeds unit budget");
        LandMovingSquad squad;
        squad.object = first ? entry.entity_id : allocate(); first = false;
        if (!squad.object) return invalid("land squad identity space exhausted");
        squad.position = members[group.members.front()].position; squad.facing = facing.value();
        if (container_layout) {
            // WLPA-84: the squad stands on its row-0 member nearest the layout centre (when that member exists); the
            // spawn slots were laid out as rows for the spawn heading, which counts as mapped.
            const auto anchor = anchor_of[squad_of[group.members.front()]];
            if (created[anchor] && std::find(group.members.begin(), group.members.end(), anchor) != group.members.end())
                squad.position = members[anchor].position;
            // Soldiers created at the transport have no rows yet: the walk lays them out.
            squad.has_mapped = std::none_of(group.members.begin(), group.members.end(),
                [&](const auto index) { return at_transport[index] != 0; });
            squad.mapped_axis = facing.value();
        }
        squad.has_formation = plan->forms_squads;
        squad.occupation_width = squad.has_formation ? company.container_occupation_width : members[group.members.front()].profile.occupation_width;
        squad.generic_team = plan->forms_squads && core::to_lower(company.team_locomotor) == "team_locomotor";
        if (plan->forms_squads && !squad.generic_team) {
            // #11920. The first three lead the file out to the walker's
            // left (front rank about 56 units away in the stationary trial).
            // Set the recovery target before contact resolution can push
            // the container through the walker. Feet still start on the ropes.
            if (filter.ropes && container_layout) {
                squad.position = {entry.position.x, entry.position.y};
                const auto& lead = members[group.members.front()];
                for (const int sign : {1, -1}) {
                    const auto reach = Fixed::from_raw(sign * 56 * Fixed::scale);
                    Fixed dx, dy;
                    Vec2 front;
                    if (!math::try_multiply(direction.sine, reach, dx)
                        || !math::try_multiply(direction.cosine, reach, dy)
                        || !math::try_subtract(entry.position.x, dx, front.x)
                        || !math::try_add(entry.position.y, dy, front.y)) return invalid("troop rally overflow");
                    if (!land_segment_admitted(land->occupancy, squad.position, front, lead.profile.radius, lead.mask, squad.occupation_width)) continue;
                    squad.position = front;
                    squad.facing = math::wrap_turn(Fixed::from_raw(facing.value().raw() + sign * (Fixed::scale / 4)));
                    squad.mapped_axis = squad.facing;
                    break;
                }
                squad.order = LandMoveOrder::reached;
            }
            // WLPA-82/95: the squad is one collision body read from its container type; a type without a class has none.
            squad.collision_class = company.team_collision_class;
            squad.jiggle = std::max(company.team_max_jiggle.value_or(Fixed{}), Fixed{});
            if (!binding->effective_team_max_speed) return invalid("land squad requires its converted team maximum speed");
            squad.maximum_speed = binding->effective_team_type_max_speed.value_or(*binding->effective_team_max_speed);
            // LC-82: only successfully created members of this instance constrain the type cap.
            for (const auto index : group.members)
                squad.maximum_speed = std::min(squad.maximum_speed, members[index].profile.maximum_speed);
        } else squad.maximum_speed = members[group.members.front()].profile.maximum_speed;
        const bool leaves_transport = at_transport[group.members.front()] != 0;
        if (leaves_transport && squad.has_formation) {
            // The squad's order goes to its centre. A squad that stays (below 40 units) spreads out where it stands, but not
            // on ground it cannot enter: there every soldier stays at the transport until the first move.
            if (filter.squad_centre) squad.position = *filter.squad_centre;
            const auto& lead = members[group.members.front()];
            if (land_segment_admitted(land->occupancy, transport, transport, Fixed{}, lead.mask)) squad.order = LandMoveOrder::reached;
        }
        if (unload) filter.walks.push_back({squad.object, squad.position});
        // Later rope groups join the first group's controller and selection.
        // Do not register another wrapper, target or path request.
        auto index_of_squad = moving.squads.size();
        if (filter.join_squad) {
            const auto prior = std::ranges::find(moving.squads, filter.join_squad, &LandMovingSquad::object);
            if (prior == moving.squads.end()) return invalid("missing troop drop squad");
            index_of_squad = static_cast<std::size_t>(prior - moving.squads.begin());
            squad = *prior;
        } else {
            const auto stand = leaves_transport ? transport : squad.position;
            auto root = entry; root.entity_id = squad.object;
            root.position.x = stand.x; root.position.y = stand.y;
            root.position.z = terrain.height_at(stand.x, stand.y).value_or(Fixed{});
            auto wrapper = new_unit(root, 0);
            // LC-01/05: a direct object's binding may share its type with its member.
            // The command wrapper is never a second physical body, gun or health pool.
            wrapper.combat.reset(); wrapper.durability.reset();
            live.push_back(std::move(wrapper));
        }
        // WLPA-84/95: a placement search may move a soldier off its planned spot. Its
        // actual offset determines row order, never the size of the container's box.
        // Rope drops and transport exits have their own recovery slots.
        const bool displaced = container_layout && !filter.ropes && !unload && !filter.join_squad
            && std::any_of(group.members.begin(), group.members.end(), [&](const auto index) {
                return members[index].position != spawn_at[index].position;
            });
        std::vector<LandRowsInput> rows;
        for (const auto index : group.members) {
            auto& member = members[index];
            member.squad = index_of_squad;
            Vec2 delta;
            Fixed a, b;
            if (!math::try_subtract(member.position.x, squad.position.x, delta.x)
                || !math::try_subtract(member.position.y, squad.position.y, delta.y)
                || !math::try_multiply(delta.x, direction.cosine, a)
                || !math::try_multiply(delta.y, direction.sine, b)
                || !math::try_add(a, b, member.slot.x)
                || !math::try_multiply(delta.y, direction.cosine, a)
                || !math::try_multiply(delta.x, direction.sine, b)
                || !math::try_subtract(a, b, member.slot.y)) return invalid("land member slot overflow");
            if (filter.ropes && container_layout) member.slot = spawn_at[index].local;
            if (displaced) rows.push_back({member.object, member.slot.x, member.slot.y, member.hard_x, member.hard_y, member.gap});
        }
        if (displaced) {
            const auto slots = land_rows_layout(rows);
            if (!slots) return invalid("land spawn rows overflow");
            for (std::size_t k = 0; k < group.members.size(); ++k) members[group.members[k]].slot = (*slots)[k];
        }
        std::vector<std::uint32_t> masks;
        Fixed largest, area;
        for (const auto index : group.members) {
            auto& member = members[index];
            if (at_transport[index]) member.position = transport;
            // WLPA-30: measure the ideal formation's rear in its local forward axis.
            Fixed rear, a;
            if (!math::try_subtract(Fixed{}, member.slot.x, rear)) return invalid("land formation rear extent overflow");
            squad.rear_extent = std::max(squad.rear_extent, rear);
            auto state = entry; state.entity_id = member.object; state.type_id = binding->members[index].type;
            state.position = {member.position.x, member.position.y,
                terrain.height_at(member.position.x, member.position.y).value_or(Fixed{})};
            if (!member.source.unique_ground_unit.empty()) {
                CarriedObject rider;
                rider.entity_id = member.object + 1;
                rider.type_id = core::object_type_crc(member.source.type);
                rider.named_hero = member.source.named_hero;
                rider.generic_hero = member.source.generic_hero;
                if (!state.contained.empty() || !contain_object(state, rider, false))
                    return invalid("land unique-ground passenger attachment failed");
            }
            live.push_back(new_unit(state, 0));
            // A new member has had no order: hovering walkers (LR13-26) and flyers (LR6-21) stand on the ground.
            if (!land->pose_member(live.back().state, member, false)) return invalid("land member clearance overflow");
            masks.push_back(member.mask);
            largest = std::max(largest, member.profile.radius);
            if (!math::try_multiply(member.profile.radius, member.profile.radius, a)
                || !math::try_add(area, a, area)) return invalid("land formation area overflow");
            moving.members.push_back(std::move(member));
        }
        if (filter.join_squad) {
            moving.squads[index_of_squad].rear_extent = squad.rear_extent;
            continue;
        }
        const auto common = land_common_mask(masks);
        if (!common || !land_is_authored_class(terrain, *common))
            return invalid("land squad has no authored common movement class");
        LandPathRequest request;
        request.entity = squad.object; request.mask = *common; request.radius = largest;
        request.occupation_width = squad.occupation_width;
        request.width = land_formation_width(static_cast<std::uint32_t>(group.members.size()), largest, area);
        if (exact_paths) exact_paths->push_back(request);
        else {
            land->requests.emplace(squad.object, request);
            land->combat_state.targets.emplace(squad.object, std::pair{invalid_entity_id, std::uint64_t{0}});
        }
        if (leaves_transport) squad.position = transport;
        moving.squads.push_back(std::move(squad));
    }
    return core::Result<void>::success();
}

std::optional<LandMemberWidths> session_detail::land_member_widths(const LandSessionContent& content) {
    LandMemberWidths widths;
    for (const auto& binding : content.companies) {
        for (std::size_t i = 0; i < binding.members.size(); ++i) {
            const auto& member = binding.members[i];
            if (!member.type) continue; // failed creation has no movement row
            const LandMemberWidths::key_type key{binding.type, member.type, binding.company.members[i].type};
            const auto [row, inserted] = widths.emplace(key, member.locomotion.occupation_width);
            if (!inserted && row->second != member.locomotion.occupation_width) return std::nullopt;
        }
    }
    return widths;
}

namespace {
bool has_land_command_speed(const EconomyRules& economy) {
    return std::any_of(economy.command_bonuses.begin(), economy.command_bonuses.end(),
        [](const auto& source) { return source.bonus.percentages[5] != Fixed{}; });
}
} // namespace

core::Result<void> TacticalSession::Impl::refresh_land_bonus_speed(
    const std::vector<session_detail::LiveUnit>& live, const PartitionExecutor& executor) {
    struct {
        LandMovement& movement;
        const std::vector<session_detail::LiveUnit>& units;
        std::array<bool, tick_partition_count> invalid_parts{};
    } context{land->movement, live, {}};
    const auto refreshed = land_phase(executor, "land-research-speed", tick_partition_count, [&](std::size_t partition) {
        const auto members = context.movement.members();
        const auto squads = context.movement.squads();
        const auto range = partition_range(partition, members.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto& member = members[i];
            const auto& squad = squads[member.squad];
            const auto* unit = session_detail::land_live_unit(context.units, member.object);
            const auto* team = squad.has_formation && !squad.generic_team
                ? session_detail::land_live_unit(context.units, squad.object) : nullptr;
            if (!unit || !context.movement.set_speed_bonus(i, land_speed_bonus(*unit, unit, land->ongoing_effects),
                    team ? land_speed_bonus(*team, context.movement.member_count(member.squad) == 1 ? unit : nullptr,
                        land->ongoing_effects) : Fixed{},
                    land->rush_speed(member.object, unit->state.type_id, land->ongoing_effects))) {
                context.invalid_parts[partition] = true;
                break;
            }
        }
    });
    if (!refreshed) return refreshed;
    if (std::any_of(context.invalid_parts.begin(), context.invalid_parts.end(), [](bool error) { return error; }))
        return invalid("land speed bonus disagrees with roster or exceeds supported range");
    return core::Result<void>::success();
}

core::Result<void> TacticalSession::Impl::initialize_land(const TacticalContent& source) {
    // Member IDs start above the final setup root; enforce that local precondition
    // before allocating even though ordinary setup validation also checks it.
    EntityId previous{};
    for (const auto& entry : setup.units) {
        if (!entry.entity_id || entry.entity_id <= previous) return invalid("land setup identities must be strictly ascending");
        previous = entry.entity_id;
    }
    for (const auto& rule : source.land.duels) {
        if (!rule.types[0] || !rule.types[1] || rule.range < Fixed{} || rule.spacing < Fixed{}
            || rule.amount < Fixed{} || rule.percentage < Fixed{} || rule.multipliers[0] < Fixed{}
            || rule.multipliers[1] < Fixed{}) return invalid("invalid land duel rule");
        auto remaining = Fixed::scale;
        for (std::size_t i = 0; i < rule.weights.size(); ++i) {
            const auto weight = rule.weights[i].raw();
            if (weight < 0 || weight > remaining || weight == Fixed::scale
                || (weight && rule.exchanges[i].empty())) return invalid("invalid land duel weights");
            remaining -= weight;
            for (const auto& clip : rule.exchanges[i])
                if (!clip.frames || clip.fps <= Fixed{}) return invalid("invalid land duel clock");
        }
        if (remaining) return invalid("incomplete land duel weights");
    }
    auto field = LandOccupancy::create(source.land_terrain, source.land.clear_bit);
    if (!field) return core::Result<void>::failure(field.error());
    if (auto weather = validate_land_weather(source.land.weather); !weather) return weather;
    if (auto effects = validate_land_weather_effects(source.land.weather_effects); !effects) return effects;
    // Both lists are the map's records: the drawn light also names the record whose weather runs (WLEN-02).
    if (!source.land.environments.empty() && std::max<std::size_t>(source.land.lights.size(), 1) != source.land.environments.size())
        return invalid("the lights and the environment records of a land map differ in number");
    land = std::make_unique<LandSession>(source.land, std::move(field).value());
    land->light = land_start_light(setup.seed, land->content.lights);
    land->environment.stream = land_environment_stream(setup.seed);
    for (const auto& row : combat.profiles) {
        auto extent = detail::type_soft_radius(combat, &motion, row.type_id);
        if (const auto* footprint = combat.footprint(row.type_id))
            extent = std::max({extent, footprint->x_extent, footprint->y_extent,
                footprint->deployed_bow_extent.value_or(Fixed{}), footprint->deployed_beam_extent.value_or(Fixed{})});
        land->target_query_margin = std::max(land->target_query_margin, extent);
    }
    if (auto committed = land->occupancy.commit(source.land.occupations, InlineExecutor{}); !committed) return committed;
    // L1 canonicalizes cells and object order. Retain that immutable witness for
    // restore checks, including explicit inputs with repeated or unsorted cells.
    const auto occupied = land->occupancy.occupations();
    land->content.occupations.assign(occupied.begin(), occupied.end());
    std::set<TypeId> bound;
    const auto valid_clip = [](const LandDeploymentClip& clip) {
        return clip.stored_frames >= 2 && clip.fps > Fixed{} && clip.almost_finished_ticks <= clip.held_ticks
            && clip.held_ticks <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() / Fixed::scale);
    };
    for (const auto& [type, builder] : source.land.builders) {
        if (!type || builder.rate <= Fixed{}) return invalid("invalid land builder binding");
        if (!valid_clip(builder.deploy) || !valid_clip(builder.undeploy))
            return invalid("invalid land builder clock");
    }
    for (auto& [type, fire] : land->content.fire_deployments) {
        if (!type || (fire.clocks && source.land.builders.contains(type))) return invalid("invalid land fire deployment binding");
        if (!fire.clocks) continue;
        const auto* profile = source.abilities.find(type);
        const auto slot = profile ? ability_slot(*profile, AbilityKind::deploy) : std::nullopt;
        if (slot) fire.discard_unsupported_clocks(profile->abilities[*slot].expiration_frames != 0);
        if (!fire.clocks) continue;
        if (fire.automatic == slot.has_value() || fire.clocks->rate <= Fixed{})
            return invalid("land fire deployment requires one controller and a positive rate");
        if (!valid_clip(fire.clocks->deploy) || !valid_clip(fire.clocks->undeploy))
            return invalid("invalid land fire deployment clock");
    }
    for (const auto& binding : source.land.companies) {
        if (!binding.type || !bound.insert(binding.type).second
            || binding.members.size() != binding.company.members.size() || binding.formation_spacing < Fixed{}
            || (binding.effective_team_max_speed && *binding.effective_team_max_speed < Fixed{}))
            return invalid("invalid or duplicate land company content binding");
        for (std::size_t i = 0; i < binding.members.size(); ++i) {
            const auto& member = binding.company.members[i];
            const auto& body = binding.members[i];
            if (member.stay_in_transport || member.locomotor.empty())
                return invalid("land member requires transport or locomotor admission");
            if (!member.unique_ground_unit.empty() && !session_detail::land_mounted_pair(binding, i))
                return invalid("land unique-ground member disagrees with its physical body");
            const auto& p = body.locomotion;
            if (p.maximum_speed < Fixed{} || p.acceleration < Fixed{} || p.deceleration < Fixed{}
                || p.turn_rate < Fixed{} || p.radius < Fixed{}) return invalid("invalid effective land locomotion profile");
        }
    }
    // Repeated company slots have no persistent ordinal after failed births or casualties.
    if (!land_member_widths(source.land)) return invalid("ambiguous land member occupation grid within one company");
    for (const auto type : source.land.static_objects)
        if (!type || !bound.insert(type).second) return invalid("invalid or duplicate land static-object content binding");
    for (const auto& [type, box] : source.land.flight_obstacles)
        if (!type || box.half_x <= Fixed{} || box.half_y <= Fixed{})
            return invalid("invalid land flight obstacle footprint");
    // LE-OCCUPY: pad body rows are strictly ordered with positive extents and a class. A row whose type has no static root
    // in the session is never matched (a caller may trim the static types of a content it reuses).
    for (std::size_t i = 0; i < source.land.pad_bodies.size(); ++i) {
        const auto& row = source.land.pad_bodies[i];
        if (!row.type || (i && !(source.land.pad_bodies[i - 1].type < row.type)) || row.half_x <= Fixed{} || row.half_y <= Fixed{}
            || row.group == units::LandCollisionGroup::none || row.group > units::LandCollisionGroup::giant_vehicle)
            return invalid("invalid land pad body content binding");
    }
    for (std::size_t i = 0; i < source.land.console_structures.size(); ++i) {
        const auto& row = source.land.console_structures[i];
        if (!row.type || (i && !(source.land.console_structures[i - 1].type < row.type)) || row.half_x <= Fixed{}
            || row.half_y <= Fixed{} || row.group == units::LandCollisionGroup::none
            || row.group > units::LandCollisionGroup::giant_vehicle)
            return invalid("invalid land console structure content binding");
    }
    for (std::size_t i = 0; i < source.land.obstacle_types.size(); ++i)
        if (!source.land.obstacle_types[i] || (i && source.land.obstacle_types[i - 1] >= source.land.obstacle_types[i]))
            return invalid("invalid land obstacle type content binding");
    // LC-44..53: reinforcement points and rules are ordered content; a malformed row refuses the content, not a match later.
    for (const auto type : source.land.point_objects)
        if (!type || !bound.insert(type).second) return invalid("invalid or duplicate land point-object content binding");
    {
        const auto& rules = source.land.reinforcement;
        const auto increasing = [](const auto& rows, const auto& key) {
            for (std::size_t i = 1; i < rows.size(); ++i) if (!(key(rows[i - 1]) < key(rows[i]))) return false;
            return true;
        };
        if (!increasing(rules.points, [](const auto& row) { return row.type; })
            || !increasing(rules.capacities, [](const auto& row) { return row.type; })
            || !increasing(rules.preventions, [](const auto& row) { return row.type; })
            || !increasing(rules.caps, [](const auto& row) { return row.player; })
            || !std::is_sorted(source.land.point_objects.begin(), source.land.point_objects.end()))
            return invalid("land reinforcement rules are not strictly ordered");
        if (rules.allow_fraction.raw() < 0 || rules.allow_fraction.raw() > Fixed::scale)
            return invalid("land reinforcement fraction is outside [0, 1]");
    }
    LandMovement::Checkpoint moving;
    moving.contact_settings = source.land.contacts;
    std::vector<LiveUnit> live;
    LandSpawnFilter filter;
    // LC-104 (G-11/G-14a): a free garrison's setup names start companies; the registered objects are the members they create.
    std::vector<std::vector<EntityId>> garrison_members(free_garrisons.size());
    // Sparse creation follows authored Company_Units order (LC-01), including partial placement.
    // Ordinary per-member tick work belongs to the partitioned movement service below.
    for (const auto& entry : setup.units) {
        const auto binding = std::find_if(source.land.companies.begin(), source.land.companies.end(),
            [&](const auto& row) { return row.type == entry.type_id; });
        if (binding == source.land.companies.end()) {
            // LC-44..53: a reinforcement point is a static root with no instance occupation.
            const bool point = std::binary_search(source.land.point_objects.begin(), source.land.point_objects.end(), entry.type_id);
            if (!point && std::find(source.land.static_objects.begin(), source.land.static_objects.end(), entry.type_id)
                == source.land.static_objects.end()) return invalid("land setup unit has no company or static-object content binding");
            if (!point && std::none_of(source.land.occupations.begin(), source.land.occupations.end(),
                [&](const auto& row) { return row.object == entry.entity_id; }))
                return invalid("land static root has no instance occupation");
            if (live.size() == max_units) return invalid("land static roots exceed unit budget");
            land->static_roots.emplace(entry.entity_id, entry);
            live.push_back(new_unit(entry, 0));
            continue;
        }
        const auto members_before = moving.members.size();
        if (auto created = spawn_land_company(*source.land_terrain, entry, *binding, moving, live, filter, next_id); !created) return created;
        // LC-50 (LR-STARTPOP): the free starting forces never count against the company cap (retail shows 0/9 at the start with
        // the free companies on the map). Start companies outside a player's free garrison keep the landed-company share:
        // each created member carries the company population divided by the company's member count (unobserved in retail).
        // The members this company created are the ones it appended to the movement state, whatever ids the allocator gave
        // them, so a start with several owners credits each member to its own company.
        const bool free_start = std::any_of(free_garrisons.begin(), free_garrisons.end(), [&](const auto& garrison) {
            return garrison.setup.player == entry.owner
                && std::binary_search(garrison.registered.begin(), garrison.registered.end(), entry.entity_id);
        });
        const auto share = population_share(binding->company.population_value.value_or(0),
            static_cast<std::uint32_t>(binding->company.members.size()));
        if (share > 0 && !free_start)
            for (auto index = members_before; index < moving.members.size(); ++index)
                shares.emplace(moving.members[index].object, PopulationShare{entry.owner, share});
        for (std::size_t row = 0; row < free_garrisons.size(); ++row) {
            const auto& registered = free_garrisons[row].registered;
            if (free_garrisons[row].setup.player != entry.owner
                || !std::binary_search(registered.begin(), registered.end(), entry.entity_id)) continue;
            for (auto index = members_before; index < moving.members.size(); ++index)
                garrison_members[row].push_back(moving.members[index].object);
        }
    }
    for (std::size_t row = 0; row < free_garrisons.size(); ++row) {
        std::sort(garrison_members[row].begin(), garrison_members[row].end());
        free_garrisons[row].registered = std::move(garrison_members[row]);
    }
    std::sort(moving.members.begin(), moving.members.end(), [](const auto& a, const auto& b) { return a.object < b.object; });
    auto movement = LandMovement::from_checkpoint(std::move(moving));
    if (!movement) return invalid("invalid land locomotion content");
    land->movement = std::move(*movement);
    std::sort(live.begin(), live.end(), [](const auto& a, const auto& b) { return a.state.entity_id < b.state.entity_id; });
    for (const auto& unit : live) {
        land->bindings.emplace(unit.state.entity_id, std::pair{unit.state.type_id, unit.state.owner});
        const bool is_static = std::find(source.land.static_objects.begin(), source.land.static_objects.end(), unit.state.type_id)
            != source.land.static_objects.end();
        for (const auto& occupation : source.land.occupations) if (!is_static && occupation.object == unit.state.entity_id)
            return invalid("land static occupancy overlaps a spawned identity");
    }
    // The setup only names company roots. Register command sources and
    // recipients after expanding their live bodies and carried identities.
    if (!economy.command_bonuses.empty()) {
        auto ledger = update_command_ledger(live, 0, InlineExecutor{});
        if (!ledger) return core::Result<void>::failure(ledger.error());
        const auto applied = apply_command_bonuses(live, ledger.value(), ledgers, 0, InlineExecutor{});
        if (!applied) return applied;
        command_ledger = std::move(ledger).value();
        if (has_land_command_speed(economy)) {
            if (auto speed = refresh_land_bonus_speed(live, InlineExecutor{}); !speed) return speed;
        }
    }
    land_rebuild_direct(*land, *this, live);
    rebuild(live, false);
    // LC-87: tick zero marks every revealer's circle, as the shared session does at creation; the members exist only now.
    if (fog) {
        std::vector<UnitState> states;
        states.reserve(live.size());
        for (const auto& unit : live) states.push_back(unit.state);
        auto sensing = SensorField::build(setup.players, states, sensors, {}, command_ledger.reveal_multipliers);
        if (!sensing) return core::Result<void>::failure(sensing.error());
        if (auto marked = fog->advance(0, false, revealers(sensing.value(), states), InlineExecutor{}); !marked) return marked;
        if (tracks_player_reveal()) last_fog_multipliers = fog_multipliers(command_ledger);
    }
    initialize_land_strikes();
    publish_staged(live, {}, {});
    return core::Result<void>::success();
}

namespace session_detail {
bool land_flyer_under_way(const LandSession& land, const EntityId object, const TypeId type) {
    const auto found = land.member_clearance.find(type);
    if (found == land.member_clearance.end() || !found->second.flying) return false;
    const auto members = land.movement.members();
    const auto member = std::find_if(members.begin(), members.end(),
        [object](const auto& row) { return row.object == object; });
    if (member == members.end()) return false;
    const auto order = land.movement.squads()[member->squad].order;
    return order != LandMoveOrder::idle && order != LandMoveOrder::reached && order != LandMoveOrder::dropped;
}
// LDA-04. The gate belongs to the physical target, including redirected hits.
bool LandSession::shield_stowed(const UnitState& unit) const {
    const auto policy = content.fire_deployments.find(unit.type_id);
    if (policy == content.fire_deployments.end() || !policy->second.shield_only_deployed) return false;
    const auto members = movement.members();
    const auto body = std::lower_bound(members.begin(), members.end(), unit.entity_id,
        [](const auto& member, EntityId id) { return member.object < id; });
    return body == members.end() || body->object != unit.entity_id || body->state != LandWalkState::deployed;
}
// LC-31/WLAB-90: an attack order switches independent, single-body artillery whose body gun fires deployed only and is
// its only gun that fires deployed. Mounts that fire packed (the SPMA-T's small guns) do not change that.
bool LandSession::order_artillery(const LandMovingSquad& squad, TypeId type, const CombatTable& combat) const {
    if (squad.has_formation || squad.generic_team || !content.combat_deployment(type) || !content.auto_deploys(type)) return false;
    const auto& policy = content.fire_deployments.at(type);
    if (policy.body.mobile || !policy.body.deployed) return false;
    const auto* gun = combat.find(type);
    const auto body = [](const WeaponProfile& weapon) { return weapon.hardpoint == object_weapon; };
    const auto body_or_packed = [&](const WeaponProfile& weapon) {
        return body(weapon) || weapon.hardpoint >= policy.mounts.size() || !policy.mounts[weapon.hardpoint].deployed;
    };
    return gun && std::any_of(gun->weapons.begin(), gun->weapons.end(), body)
        && std::all_of(gun->weapons.begin(), gun->weapons.end(), body_or_packed);
}

bool land_refresh_pads(LandSession& land, const std::map<EntityId, PadState>& pad_states, std::span<const LiveUnit> live) {
    auto& pads = land.pad_scratch;
    pads.clear();
    const auto& rows = land.content.pad_bodies;
    const auto& open = land.content.console_structures;
    const auto by_type = [](const auto& entry, const TypeId type) { return entry.type < type; };
    land.flight_roofs.clear();
    const auto& obstacles = land.content.flight_obstacles;
    const bool flying = land.loiters && !obstacles.empty();
    if (flying || !rows.empty() || !open.empty()) for (const auto& [id, root] : land.static_roots) {
        if (flying) {
            const auto roof = obstacles.find(root.type_id);
            if (roof != obstacles.end()) {
                const auto& shape = roof->second;
                const auto box = land_box(root, {root.type_id, shape.half_x, shape.half_y});
                Fixed top;
                if (!box || !math::try_add(root.position.z, shape.top, top)) return false;
                land.flight_roofs.push_back({*box, top});
            }
        }
        auto row = std::lower_bound(rows.begin(), rows.end(), root.type_id, by_type);
        if (row == rows.end() || row->type != root.type_id) {
            // #10887: a console-created child with no pad under it is a free-standing structure with its own body.
            // Paid sites and deployed builders' products are dynamic children too and keep their ordinary bodies.
            const auto unit = std::lower_bound(live.begin(), live.end(), id,
                [](const LiveUnit& value, const EntityId key) { return value.state.entity_id < key; });
            if (unit == live.end() || unit->state.entity_id != id || !unit->script_view
                || !is_land_console_spawn(unit->script_view->identity)
                || std::any_of(pad_states.begin(), pad_states.end(),
                    [id](const auto& pad) { return pad.second.constructed == id; })) continue;
            const auto body = std::lower_bound(open.begin(), open.end(), root.type_id, by_type);
            if (body == open.end() || body->type != root.type_id) continue;
            const auto half = math::atan2_turn(root.rotation.z, root.rotation.w);
            if (!half) return false;
            pads.push_back({id, {root.position.x, root.position.y}, math::wrap_turn(Fixed::from_raw(2 * half.value().raw())),
                body->half_x, body->half_y, body->group});
            continue;
        }
        // #6976 (WLPA-66 as the data reads): the footprint is solid under a building or its construction. A buildable pad that
        // carries neither is open ground for the squad that comes to use it (the pad click opens its menu). A pad state exists
        // for every economy point profile; a pad body row exists only for a type with the build behavior (land_content.hpp), so
        // today the two sets agree. A later body row for a non-buildable point would need an explicit buildable test here.
        if (const auto state = pad_states.find(id);
            state != pad_states.end() && state->second.under_construction == invalid_entity_id && state->second.constructed == invalid_entity_id)
            continue;
        // The root's pose is a pure yaw (setup and the economy build it from a heading): the half-angle quaternion gives the
        // facing in turns. A box is symmetric under a half turn, so the sign ambiguity of the quaternion is harmless.
        const auto half = math::atan2_turn(root.rotation.z, root.rotation.w);
        if (!half) return false;
        pads.push_back({id, {root.position.x, root.position.y}, math::wrap_turn(Fixed::from_raw(2 * half.value().raw())),
            row->half_x, row->half_y, row->group});
    }
    return land.movement.set_pads(pads);
}
} // namespace session_detail

const Player* session_detail::land_quit_enemy(const TacticalSetup& setup, const VictoryRules& victory,
    const EconomyRules& economy, const PlayerId issuer) {
    // Land starts bind the lobby in VictoryRules (including unattended human rows), without SKSU.
    if (setup.domain != BattleDomain::land || setup.campaign || setup.controllers || setup.departure_policy
        || setup.story || setup.native_scene || setup.attract_pool || economy.campaign
        || !std::binary_search(victory.humans.begin(), victory.humans.end(), issuer)) return nullptr;
    if (const auto* account = economy.player(issuer); account && account->ai) return nullptr;
    if (setup.skirmish && (setup.skirmish->campaign_origin
        || std::none_of(setup.skirmish->slots.begin(), setup.skirmish->slots.end(),
            [issuer](const auto& slot) { return slot.human && slot.player == issuer; }))) return nullptr;
    const auto lobby = [&](const Player& player) {
        return player.commandable()
            && std::binary_search(victory.contenders.begin(), victory.contenders.end(), player.player_id)
            && std::binary_search(victory.controlled_players.begin(), victory.controlled_players.end(), player.player_id);
    };
    const auto leaving = std::find_if(setup.players.begin(), setup.players.end(),
        [issuer](const Player& player) { return player.player_id == issuer; });
    if (leaving == setup.players.end() || !lobby(*leaving)) return nullptr;
    for (const auto& player : setup.players)
        if (player.team_id != leaving->team_id && lobby(player)) return &player;
    return nullptr;
}

bool TacticalSession::Impl::deployed_extents(const EntityId id, const TargetFootprint* footprint) const noexcept {
    if (!land || footprint == nullptr || (!footprint->deployed_bow_extent && !footprint->deployed_beam_extent)) return false;
    const auto members = land->movement.members();
    const auto member = std::lower_bound(members.begin(), members.end(), id,
        [](const auto& row, const EntityId key) { return row.object < key; });
    return member != members.end() && member->object == id
        && (member->state == LandWalkState::deploying || member->state == LandWalkState::deployed);
}

core::Result<bool> TacticalSession::Impl::land_builder_open(PlayerId issuer, const UnitState& source,
    const LandSessionContent::BuilderSeller& seller, std::span<const session_detail::LiveUnit> live,
    const PartitionExecutor& executor) const {
    using Result = core::Result<bool>;
    const auto* buyer = player_of(issuer);
    const auto account = economy.player_at(issuer, completed_tick);
    const auto site = pads.find(source.entity_id);
    if (!buyer || !buyer->commandable() || !account || account->ai || !allied(source.owner, issuer)
        || (setup.controllers && (source.control != UnitControl::mobile || source.owner != issuer))
        || economy.pads.point(source.type_id) || arrivals.contains(source.entity_id)
        || seller.blocking_radius < Fixed{} || !land->build_site(source)
        || std::none_of(seller.offers.begin(), seller.offers.end(),
            [&](const auto& offer) { return offer.faction == buyer->faction_id; })
        || (site != pads.end() && (session_detail::builder_has_child(pads, source.entity_id)
            || site->second.contents_locked || completed_tick < site->second.cooldown_until))
        || (fog && !fog->revealed(static_cast<std::size_t>(buyer - setup.players.data()), source.position)))
        return Result::success(false);

    CaptureProfile area;
    area.radius = seller.blocking_radius;
    std::array<bool, tick_partition_count> blocked{};
    const auto checked = executor.execute_phase("land-builder-proximity", tick_partition_count,
        [&](const std::size_t part) {
            const auto range = partition_range(part, live.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto& candidate = live[i];
                const auto& state = candidate.state;
                // LC-01: wrappers have no physical body.
                if (land->requests.contains(state.entity_id) || arrivals.contains(state.entity_id)
                    || (candidate.durability && candidate.durability->hull <= Fixed{})) continue;
                const auto* rule = economy.pads.candidate(state.type_id);
                if (rule && !rule->collidable) continue;
                const CaptureCandidate row{{state.entity_id, state.owner, state.position}, state.type_id};
                if (!pad_construction_allowed(area, {}, issuer, setup.players, std::span{&row, 1},
                        economy.pads, source.entity_id, source.position)) {
                    blocked[part] = true;
                    break;
                }
            }
        });
    if (!checked) return Result::failure(checked.error());
    return Result::success(std::none_of(blocked.begin(), blocked.end(), [](bool value) { return value; }));
}

core::Result<TacticalTick> TacticalSession::Impl::step_land(TacticalSession& session, const PartitionExecutor& executor) {
    core::tick_profile::Scope profile("serial.tactical.land");
    const auto tick = completed_tick;
    const auto first_new = next_id;
    land->cues.clear(); // a failed step can leave some
    const auto held_before = land->lifts();
    land->quick_reveals.clear();
    auto live = [&] {
        core::tick_profile::Scope phase("land-serial-prepare");
        return sorted_live();
    }();
    if (auto served = service_weaken(live, tick, executor); !served)
        return core::Result<TacticalTick>::failure(served.error());
    std::vector<std::pair<EntityId, math::Vec3>> starts;
    bool hunt_due = combat.profiles.empty() && !abilities.profiles.empty();
    if (!combat.profiles.empty()) {
        starts.resize(live.size());
        std::array<bool, tick_partition_count> hunters{};
        const auto copied = executor.execute_phase("land-combat-history", tick_partition_count, [&](std::size_t partition) {
            const auto range = partition_range(partition, live.size());
            for (auto i = range.begin; i < range.end; ++i) {
                starts[i] = {live[i].state.entity_id, live[i].state.position};
                if (!hunters[partition] && session_detail::land_hunter_due(live[i], abilities, tick)) hunters[partition] = true;
            }
        });
        if (!copied) return core::Result<TacticalTick>::failure(copied.error());
        hunt_due = std::any_of(hunters.begin(), hunters.end(), [](bool due) { return due; });
    }
    std::vector<core::Diagnostic> diagnostics;
    std::vector<session_detail::LandObjectCommand> object_commands;
    // LC-57: the buy, cancel and pad routes run in the shared economy (land_economy) after the frame's combat.
    std::vector<PlayerCommand> economy_commands;
    // V-20, V-25: a reveal-all or a script's local reveal names a recipient and no unit. The changes, in command order, are applied to the fog below at the
    // same point the shared service applies them (before the grids are serviced), and the order is accepted in the events.
    std::vector<FogRevealChange> pending_reveals;
    std::vector<Projectile> pending_ability_projectiles;
    std::vector<Event> command_events;
    // HCB-12 (#9426): the beacon records of this tick, staged like the space step (the expired ones leave at the start of the
    // tick, the placements follow in command order) and committed with the tick.
    bool weather_changed = false; // WLEN-12
    auto staged_beacons = beacons;
    std::erase_if(staged_beacons, [tick](const BeaconState& beacon) { return beacon.expires_tick <= tick; });
    // Unlike space, land records orders before combat. Sample the completed prefix once for abilities,
    // fire and impacts. Publication folds this tick's switches in key order for the next step.
    const auto prior = scan_debug_use();
    const auto place_move = [&](LandPathRequest& request, bool generic_team, bool packing) {
        if (session_detail::place_land_move(*land, request, generic_team, packing)) return true;
        diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
            "land move has no legal destination in the reachable zone"));
        return false;
    };
    std::optional<std::pair<PlayerQuit, Player>> departure;
    // LC-31: the view in which `sources` (launcher members) judge a clicked target, for land_deploy_attack. A clicked
    // wrapper resolves exactly as LC-29/90 will at fire time. Only the sources and the one target roster are copied;
    // the view borrows them from `units`, which must outlive it.
    const auto launcher_world = [&](std::vector<LiveUnit>& units, const EntityId target,
        const std::span<const EntityId> sources) -> core::Result<detail::CombatWorld> {
        const auto copy = [&](const EntityId id) {
            const auto* body = session_detail::land_live_unit(live, id);
            if (body) units.push_back(*body);
            return body != nullptr;
        };
        copy(target);
        for (const auto id : sources) copy(id);
        const auto squads = land->movement.squads();
        const auto wrapper = std::find_if(squads.begin(), squads.end(), [target](const auto& row) { return row.object == target; });
        std::vector<EntityId> roster;
        if (wrapper != squads.end()) {
            const auto index = static_cast<std::size_t>(wrapper - squads.begin());
            for (const auto& member : land->movement.members())
                if (member.squad == index && copy(member.object)) roster.push_back(member.object);
        }
        std::sort(units.begin(), units.end(), [](const auto& a, const auto& b) { return a.state.entity_id < b.state.entity_id; });
        auto world = combat_world(units, starts, tick, executor, prior.cease_fire);
        if (!world) return world;
        if (auto marked = session_detail::land_squad_reach(world.value(), *land); !marked)
            return core::Result<detail::CombatWorld>::failure(marked.error());
        if (wrapper != squads.end()) world.value().teams.emplace_back(target, std::move(roster));
        return world;
    };
    std::map<EntityId, session_detail::LandAttackApproach> approaches;
    // WLAB-69: the bribes that waited for their credits before this tick's orders.
    const auto waiting_bribes = land_waiting_bribes(live);
    for (auto command = pending.begin(); command != pending.end() && command->first.tick == tick;) {
        // WBF-48: notify in journal order. The player remains active through this frame.
        const auto issuer = command->first.player_id;
        const bool quitting = std::holds_alternative<QuitPayload>(command->second.payload);
        if (quitting || (!quits.empty() && quits.front().player == issuer)) {
            const auto* enemy = quitting && !departure && quits.empty()
                ? session_detail::land_quit_enemy(setup, victory, economy, issuer) : nullptr;
            if (enemy) {
                departure.emplace(PlayerQuit{issuer, tick}, *enemy);
                command_events.push_back(Event{tick, EventKind::player_quit, issuer, command->first.sequence});
            } else {
                command_events.push_back(Event{tick, EventKind::order_rejected, issuer, command->first.sequence,
                    invalid_entity_id, order_kind(command->second.payload), RejectReason::battle_decided});
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "land player has intentionally quit", {}, core::Severity::warning));
            }
            executed.push_back(command->second);
            command = pending.erase(command);
            continue;
        }
        if (battle_switch(command->second.payload)) {
            // Like space, a valid switch always applies. note_debug_results records its acceptance.
            executed.push_back(command->second);
            command = pending.erase(command);
            continue;
        }
        if (const auto* beacon = std::get_if<BeaconPayload>(&command->second.payload)) {
            const bool allowed = place_beacon_record(setup.beacon_rules, staged_beacons, command->first.player_id, *beacon, tick,
                command->first.sequence);
            command_events.push_back(Event{tick, allowed ? EventKind::order_accepted : EventKind::order_rejected,
                command->first.player_id, command->first.sequence, invalid_entity_id, OrderKind::beacon,
                allowed ? RejectReason::none : RejectReason::beacon_unavailable});
            executed.push_back(command->second);
            command = pending.erase(command);
            continue;
        }
        if (const auto* strike = std::get_if<LandStrikePayload>(&command->second.payload)) {
            command_events.push_back(land_strike_command(live, command->second, *strike, tick));
            executed.push_back(command->second);
            command = pending.erase(command);
            continue;
        }
        if (const auto* reveal = std::get_if<RevealAllPayload>(&command->second.payload)) {
            pending_reveals.push_back({reveal->player, reveal->restore});
            command_events.push_back(Event{tick, EventKind::order_accepted, command->first.player_id, command->first.sequence,
                invalid_entity_id, OrderKind::reveal_all});
            executed.push_back(command->second);
            command = pending.erase(command);
            continue;
        }
        if (const auto* local = std::get_if<ScriptFogRevealPayload>(&command->second.payload)) { // V-25
            pending_reveals.push_back(FogRevealChange{local->player, false, local->handle, local->undo, local->x, local->y,
                local->inner, local->outer});
            command_events.push_back(Event{tick, EventKind::order_accepted, command->first.player_id, command->first.sequence,
                invalid_entity_id, OrderKind::script_fog_reveal});
            executed.push_back(command->second);
            command = pending.erase(command);
            continue;
        }
        if (std::holds_alternative<ScriptForceWeatherPayload>(command->second.payload)) { // WLEN-13
            weather_changed |= force_land_weather(land->environment.weather, land->weather_scenario(), land->environment.stream);
            command_events.push_back(Event{tick, EventKind::order_accepted, command->first.player_id, command->first.sequence,
                invalid_entity_id, OrderKind::script_force_weather});
            executed.push_back(command->second);
            command = pending.erase(command);
            continue;
        }
        if (session_detail::land_economy_route(command->second.payload)) {
            // WBP-07/09: test the selected physical member against the request
            // frame, before movement or an unpaid order can become occupancy.
            // The economy rechecks authority and terms after combat. It never
            // repeats the proximity test on delivery.
            const auto& order = command->second;
            const auto* build = std::get_if<PadBuildPayload>(&order.payload);
            const auto* body = build && !land->content.builder_sellers.empty() && order.units.size() == 1
                ? session_detail::land_live_unit(live, order.units.front()) : nullptr;
            const auto* seller = body ? land->seller(body->state.type_id) : nullptr;
            if (seller) {
                const auto& source = body->state;
                const auto* buyer = player_of(issuer);
                const auto allowed = buyer && seller->find(buyer->faction_id, build->type)
                    ? land_builder_open(issuer, source, *seller, live, executor) : core::Result<bool>::success(false);
                if (!allowed) return core::Result<TacticalTick>::failure(allowed.error());
                if (!allowed.value()) {
                    command_events.push_back(Event{tick, EventKind::order_rejected, issuer, order.key.sequence,
                        source.entity_id, OrderKind::pad_build, RejectReason::cannot_produce});
                    executed.push_back(order);
                    command = pending.erase(command);
                    continue;
                }
            }
            economy_commands.push_back(command->second);
            executed.push_back(command->second);
            command = pending.erase(command);
            continue;
        }
        if (session_detail::land_object_route(command->second.payload)) {
            object_commands.push_back(command->second);
            executed.push_back(command->second);
            command = pending.erase(command);
            continue;
        }
        // Replay keeps the command as issued. The filters below only shorten the working selection.
        const auto original = command->second;
        // LR5-14/16: no unit of a company takes an order before the whole company is out of its transport. The order is
        // dropped for it, not kept for the finalize step; the other units of the selection still obey.
        if (std::erase_if(command->second.units, [&](const EntityId id) { return land->unloading(id); })) {
            diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                "a company that is still unloading takes no order", {}, core::Severity::warning));
            if (command->second.units.empty()) {
                executed.push_back(original);
                command = pending.erase(command);
                continue;
            }
        }
        // WLAB-02..11, WLAB-77: an ability command delegates any order changes to the switch.
        if (std::holds_alternative<AbilityPayload>(command->second.payload)
            || std::holds_alternative<AreaAbilityPayload>(command->second.payload)) {
            land_ability_command(live, command->second, diagnostics, prior.objects_off, pending_ability_projectiles);
            if (const auto* use = std::get_if<AbilityPayload>(&command->second.payload);
                use && use->ability == AbilityKind::hunt && use->action == AbilityAction::activate) hunt_due = true;
            executed.push_back(original);
            command = pending.erase(command);
            continue;
        }
        // G-02/G-07: a garrison order sends the accepted squads to the host as a move (the entry decides the rest); an unload
        // order only releases occupants, it moves nothing. Both stay in the replay record as issued.
        const auto locked_count = std::erase_if(command->second.units, [&](EntityId selected) {
            if (land->duel(selected)) return true;
            if (const auto* attack = std::get_if<AttackPayload>(&original.payload); attack && land->duel(attack->target))
                return true;
            return std::any_of(land->ongoing_effects.begin(), land->ongoing_effects.end(), [&](const auto& effect) {
                if (const auto* confusion = std::get_if<session_detail::LandConfusion>(&effect))
                    return confusion->applied && confusion->root == selected && tick < confusion->finish;
                if (const auto* cable = std::get_if<session_detail::LandCable>(&effect))
                    return cable->root == selected && tick < cable->release;
                const auto* hack = std::get_if<session_detail::LandHack>(&effect);
                return hack && hack->root == selected && tick < hack->finish;
            });
        });
        if (locked_count) {
            diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                "land ability locks the squad against new orders", {}, core::Severity::warning));
            if (command->second.units.empty()) {
                executed.push_back(original);
                command = pending.erase(command);
                continue;
            }
        }
        // WLAB-29/66: reject moves before allocating formation slots or booking a garrison walk.
        if (std::holds_alternative<MovePayload>(original.payload) || std::holds_alternative<LandGarrisonPayload>(original.payload)) {
            const auto squads = land->movement.squads();
            const auto locked = std::erase_if(command->second.units, [&](const EntityId id) {
                const auto squad = std::find_if(squads.begin(), squads.end(), [id](const auto& row) { return row.object == id; });
                if (squad == squads.end()) return false;
                const auto index = static_cast<std::size_t>(squad - squads.begin());
                for (const auto& member : land->movement.members()) {
                    if (member.squad != index) continue;
                    if (const auto* drop = land->troop_drop(member.object); drop && tick - drop->started < LandTroopDrop::pack)
                        return true;
                    if (land->throw_refuses_move(member.object, tick)) return true;
                    const auto* body = session_detail::land_live_unit(live, member.object);
                    if (!body || !body->abilities || body->state.owner != issuer) continue;
                    const auto* profile = abilities.find(body->state.type_id);
                    if (!profile) continue;
                    const auto slot = ability_slot(*profile, AbilityKind::missile_shield);
                    if (slot && profile->abilities[*slot].disable_movement && body->abilities->slots[*slot].active) return true;
                }
                return false;
            });
            if (locked) {
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "an active ability prevents movement", {}, core::Severity::warning));
                if (command->second.units.empty()) {
                    executed.push_back(original);
                    command = pending.erase(command);
                    continue;
                }
            }
        }
        // WLAB-17/90: keep the replay selection. A deployed holder accepts a ground
        // move alone, never a formation slot or boarding walk.
        std::map<EntityId, const LandMovingMember*> artillery;
        if ((!land->content.builders.empty() || !land->content.fire_deployments.empty())
            && !std::holds_alternative<LandUnloadPayload>(original.payload)) {
            const auto squads = land->movement.squads();
            const auto locked = std::erase_if(command->second.units, [&](const EntityId id) {
                const auto* unit = session_detail::land_live_unit(live, id);
                if (!unit || unit->state.owner != issuer) return false;
                const auto squad = std::find_if(squads.begin(), squads.end(), [id](const auto& row) { return row.object == id; });
                if (squad == squads.end()) return false;
                const auto index = static_cast<std::size_t>(squad - squads.begin());
                const bool held = land->movement.builder_locked(index);
                const bool attack = std::holds_alternative<AttackPayload>(original.payload);
                const bool stop = std::holds_alternative<StopPayload>(original.payload);
                const bool move = std::holds_alternative<MovePayload>(original.payload);
                if (!held && (!attack || squad->has_formation || squad->generic_team)) return false;
                const auto members = land->movement.members();
                const auto member = std::find_if(members.begin(), members.end(), [index](const auto& m) { return m.squad == index; });
                if (member == members.end()) return held;
                const auto* body = session_detail::land_live_unit(live, member->object);
                if (!body) return held;
                // WLAB-90: a pack-up under way takes any new order. Otherwise the type's flag decides, and a
                // standing child keeps its builder in place.
                const auto type = body->state.type_id;
                const bool exiting = member->state == LandWalkState::undeploying;
                const bool armed = land->content.combat_deployment(type);
                // Packing up asks for the flag alone. The gun layout only decides who deploys to fire (order_artillery).
                const bool leaves = held && armed && land->content.auto_deploys(type) && squad->speed_limit() > Fixed{};
                const bool strikes = attack && ((exiting && armed) || leaves || land->order_artillery(*squad, type, combat));
                const bool travels = move && squad->speed_limit() > Fixed{} && (exiting || (land->content.auto_deploys(type)
                    && !(land->content.builders.contains(type) && session_detail::builder_has_child(pads, member->object))));
                const bool cancels = stop && exiting
                    && (unit->state.order.kind == OrderKind::move || unit->state.order.kind == OrderKind::attack);
                if (strikes || travels || cancels) {
                    if (body->state.owner != issuer || controller_admission(setup, original, unit->state) != RejectReason::none
                        || controller_admission(setup, original, body->state) != RejectReason::none) return true;
                    artillery.emplace(id, &*member);
                    return false;
                }
                return held && (!armed || !(attack || stop) || exiting);
            });
            if (locked) {
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "land deployment cannot accept this order", {}, core::Severity::warning));
                if (command->second.units.empty()) {
                    executed.push_back(original);
                    command = pending.erase(command);
                    continue;
                }
            }
        }
        bool garrison_move = false;
        if (const auto* garrison = std::get_if<LandGarrisonPayload>(&original.payload)) {
            // DEV-24: admission records the walk and stops the host before the ordinary move guard runs.
            // Filter only the working selection so replay retains the command as issued.
            const auto squads = land->movement.squads();
            const auto jumping = std::erase_if(command->second.units, [&](const EntityId id) {
                if (land->ability_motion.empty()) return false;
                const auto* unit = session_detail::land_live_unit(live, id);
                if (!unit || unit->state.owner != command->first.player_id) return false;
                const auto squad = std::find_if(squads.begin(), squads.end(), [id](const auto& row) { return row.object == id; });
                return squad != squads.end() && session_detail::land_squad_jumping(*land, static_cast<std::size_t>(squad - squads.begin()));
            });
            if (jumping != 0)
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "land squad is jumping; it takes no order until it has landed", {}, core::Severity::warning));
            bool refused_spawn = false;
            auto accepted = session_detail::admit_land_garrison(*land, live, command->first.player_id, command->second, *garrison,
                snapshot_players, combat, tick, refused_spawn);
            if (refused_spawn) {
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    land_console_refusal_prefix(command->first.player_id) + "console-spawned units cannot enter a garrison or host one",
                    {}, core::Severity::warning));
            } else if (accepted.empty() && jumping == 0) {
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "land garrison needs an own or allied host and an owned entrant that can move and that the host accepts"));
            }
            if (accepted.empty()) {
                executed.push_back(original);
                command = pending.erase(command);
                continue;
            }
            const auto* host = session_detail::land_live_unit(live, garrison->host);
            command->second.units = std::move(accepted);
            command->second.payload = MovePayload{host->state.position};
            garrison_move = true;
        } else if (const auto* unload = std::get_if<LandUnloadPayload>(&original.payload)) {
            if (session_detail::admit_land_unload(*land, live, command->first.player_id, command->second, *unload, snapshot_players, combat,
                    tick) == 0)
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "land unload needs an owned host, or an ally's with an own squad inside"));
            executed.push_back(original);
            command = pending.erase(command);
            continue;
        }
        // LMF-01..LMF-08: a move order for several squads puts them into formations. Squads that cannot join (generic
        // teams, squads that cannot move) and orders without authored formation constants keep the per-squad rule.
        std::vector<LandFormationPlan> group_plans;
        std::vector<EntityId> group_leads; // the pending orders this command creates
        std::vector<EntityId> group_members; // every squad of those orders
        std::map<EntityId, std::pair<std::size_t, Vec2>> group_slots; // squad -> (plan index, slot)
        {
            const auto* group_move = std::get_if<MovePayload>(&command->second.payload);
            std::vector<EntityId> eligible;
            std::map<EntityId, Fixed> ranges;
            for (const auto id : command->second.units) {
                const auto unit = std::lower_bound(live.begin(), live.end(), id,
                    [](const auto& row, EntityId key) { return row.state.entity_id < key; });
                const auto squads = land->movement.squads();
                const auto squad = std::find_if(squads.begin(), squads.end(), [id](const auto& row) { return row.object == id; });
                if (unit == live.end() || unit->state.entity_id != id || unit->state.owner != command->first.player_id
                    || squad == squads.end()) continue;
                if (!group_move || garrison_move || artillery.contains(id) || squad->generic_team || squad->speed_limit() <= Fixed{}
                    || std::find(eligible.begin(), eligible.end(), id) != eligible.end()) continue;
                const auto index = static_cast<std::size_t>(squad - squads.begin());
                // WLAB-16: a squad refused below cannot lead the search or receive a slot.
                if (session_detail::land_squad_jumping(*land, index)) continue;
                eligible.push_back(id);
                const auto members = land->movement.members();
                const auto leader = std::find_if(members.begin(), members.end(), [index](const auto& row) { return row.squad == index; });
                const auto binding = leader != members.end() ? land->bindings.find(leader->object) : land->bindings.end();
                const auto* profile_row = binding != land->bindings.end() ? combat.find(binding->second.first) : nullptr;
                ranges[id] = profile_row && profile_row->max_attack_distance ? *profile_row->max_attack_distance : Fixed{};
            }
            if (group_move && land->content.formation.authored && eligible.size() > 1) {
                const auto base = land->requests.at(eligible.front());
                const auto squads = land->movement.squads();
                const auto first = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == eligible.front(); });
                // The click: the nearest position in the class the order's squads share when the point itself is closed
                // (LMF-03); the first squad's class when they share none.
                auto snap_mask = base.mask;
                for (const auto member : eligible) snap_mask &= land->requests.at(member).mask;
                if (!land_is_authored_class(land->occupancy.terrain(), snap_mask)) snap_mask = base.mask;
                const std::array masks{snap_mask};
                land->destination_zones.prepare(land->occupancy, masks);
                const auto& zones = *land->destination_zones.find(snap_mask);
                const auto placement = land_nearest_zone_position(land->occupancy, zones, first->position,
                    {group_move->destination.x, group_move->destination.y});
                if (placement) {
                    auto plans = session_detail::plan_land_group_move(*land, eligible, *placement, ranges);
                    if (plans) {
                        group_plans = std::move(*plans);
                        for (const auto& plan : group_plans) group_leads.push_back(plan.lead);
                        for (std::size_t plan = 0; plan < group_plans.size(); ++plan)
                            for (const auto& slot : group_plans[plan].slots) {
                                group_slots.emplace(slot.id, std::pair{plan, slot.offset});
                                group_members.push_back(slot.id);
                            }
                    }
                }
            }
        }
        std::vector<LiveUnit> attack_units;
        std::optional<detail::CombatWorld> attack_world;
        for (const auto id : command->second.units) {
            const auto unit = std::lower_bound(live.begin(), live.end(), id,
                [](const auto& row, EntityId key) { return row.state.entity_id < key; });
            const auto squads = land->movement.squads();
            const auto squad = std::find_if(squads.begin(), squads.end(), [id](const auto& row) { return row.object == id; });
            if (unit == live.end() || unit->state.entity_id != id || unit->state.owner != command->first.player_id
                || squad == squads.end()) {
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "land command requires an owned squad"));
                continue;
            }
            const auto index = static_cast<std::size_t>(squad - squads.begin());
            // WLAB-16 (#7084): a squad that is jumping takes no order until it has landed (retail answer unverified, DEV-24).
            if (session_detail::land_squad_jumping(*land, index)) {
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "land squad is jumping; it takes no order until it has landed", {}, core::Severity::warning));
                continue;
            }
            const auto launcher = artillery.find(id);
            const bool exiting = launcher != artillery.end() && launcher->second->state == LandWalkState::undeploying;
            const bool deployed = launcher != artillery.end() && !exiting && launcher->second->state >= LandWalkState::deploying;
            bool deploying = false, packs = false;
            // G-04: leave a pending transit visible to WLAB-06 until it has
            // checked the switch. Ordinary orders retain their replacement rule.
            const auto replace_entry = [&] {
                if (!garrison_move) land->cancel_boarding(id);
            };
            if (launcher == artillery.end()) replace_entry();
            const auto* move = std::get_if<MovePayload>(&command->second.payload);
            const auto* attack = std::get_if<AttackPayload>(&command->second.payload);
            const bool stop = std::holds_alternative<StopPayload>(command->second.payload);
            if (!move && !attack && !stop) {
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "land command payload has no supported handler"));
                continue;
            }
            if (attack) {
                const auto target = std::lower_bound(live.begin(), live.end(), attack->target,
                    [](const auto& row, EntityId key) { return row.state.entity_id < key; });
                const auto enemy_squad = std::find_if(squads.begin(), squads.end(),
                    [&](const auto& row) { return row.object == attack->target; });
                const auto targetable = [&](const auto& candidate) {
                    const auto* row = combat.find(candidate.state.type_id);
                    return row && row->valid_target && row->living_projectile_collision
                        && candidate.durability && candidate.durability->hull > Fixed{};
                };
                bool target_admitted = target != live.end() && target->state.entity_id == attack->target && targetable(*target);
                if (enemy_squad != squads.end()) {
                    const auto target_index = static_cast<std::size_t>(enemy_squad - squads.begin());
                    for (const auto& member : land->movement.members()) if (member.squad == target_index) {
                        const auto child = std::lower_bound(live.begin(), live.end(), member.object,
                            [](const auto& row, EntityId key) { return row.state.entity_id < key; });
                        if (child != live.end() && child->state.entity_id == member.object && targetable(*child)) {
                            target_admitted = true; break;
                        }
                    }
                }
                if (target == live.end() || target->state.entity_id != attack->target
                    || !is_hostile_to(unit->state.owner, target->state.owner)
                    || !target_admitted) {
                    diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                        "land attack requires a living hostile member, structure or squad"));
                    continue;
                }
                // A wrapper resolves to a member at fire time. Its roster has no common slot namespace.
                if (attack->hardpoint != attack_hull) {
                    const auto* health = target->durability ? health_profile(*target) : nullptr;
                    if (enemy_squad != squads.end() || !health || !damage_target_valid(*health, attack->hardpoint)
                        || attack->hardpoint >= target->durability->hardpoints.size()
                        || !target_hardpoint_standing(*target, attack->hardpoint)) {
                        diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                            "land attack requires a standing targetable hardpoint on the named host"));
                        continue;
                    }
                }
                if (launcher != artillery.end()) {
                    // Resolve the clicked wrapper exactly as LC-29/90 will at fire time.
                    // Copy just the selected launchers and the one target roster.
                    // Keep the copies alive while the view borrows their state.
                    if (!attack_world) {
                        std::vector<EntityId> sources;
                        for (const auto& entry : artillery) sources.push_back(entry.second->object);
                        auto world = launcher_world(attack_units, attack->target, sources);
                        if (!world) return core::Result<TacticalTick>::failure(world.error());
                        attack_world.emplace(std::move(world).value());
                    }
                    // An order out of reach does not deploy here: the chase does once the piece has walked into reach.
                    // WLAB-90: a deployed piece packs up for that walk, at the order only.
                    using session_detail::LandDeployAttack;
                    const auto answer = exiting ? LandDeployAttack::refused
                        : land_deploy_attack(*attack_world, launcher->second->object, attack->target, attack->hardpoint);
                    deploying = !deployed && answer == LandDeployAttack::engage;
                    packs = deployed && answer == LandDeployAttack::walk;
                }
            }
            auto request = land->requests.at(id);
            const auto planned = move ? group_slots.find(id) : group_slots.end();
            const bool in_formation = planned != group_slots.end();
            const bool packing = move && launcher != artillery.end();
            packs = packs || (packing && !exiting);
            const auto* aircraft = !in_formation && !garrison_move && (move || stop)
                ? land->movement.single_flyer(index) : nullptr;
            const auto* pilot = aircraft ? session_detail::land_live_unit(live, aircraft->object) : nullptr;
            const auto flight = pilot ? land->member_clearance.find(pilot->state.type_id) : land->member_clearance.end();
            const bool airborne = flight != land->member_clearance.end() && flight->second.loiter > Fixed{};
            // WLPA-88: only a team container keeps walking to its splice anchor. A lone vehicle
            // redirects from its current position, even on a long unobstructed segment.
            const auto anchor = move && !in_formation && squad->has_formation
                ? land->movement.bounded_splice_anchor(index) : std::nullopt;
            if (move && !in_formation) {
                request.start = anchor ? *anchor : squad->position;
                request.end = {move->destination.x, move->destination.y};
                const auto boarding = garrison_move ? land->garrison_entries.find(id) : land->garrison_entries.end();
                if (boarding != land->garrison_entries.end()) {
                    if (const auto door = session_detail::land_garrison_entrance(*land, live, boarding->second)) request.end = *door;
                    // LC-38: an entrance with no reachable spot keeps the order and the squad's earlier walk; the garrison
                    // service tries the walk again.
                    if (!session_detail::place_land_move(*land, request, true, packing)) {
                        boarding->second.unplanned = tick;
                        continue;
                    }
                }
                else if (airborne) {
                    // LR6-18. Ground reachability and occupation do not snap the flight goal.
                    request.start = aircraft->position;
                    if (!land->occupancy.terrain().height_at(request.end.x, request.end.y)) {
                        diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                            "flight destination is outside the map"));
                        continue;
                    }
                }
                // A boarding walk places no formation box round the host it is walking into.
                else if (!place_move(request, squad->generic_team || garrison_move, packing)) continue;
            }
            // WLPA-105: a squad that a contact route holds keeps walking it when the new order goes to the same end. Its new
            // order path goes under the route once the search ends.
            const bool under_route = move && !in_formation && !packing && !anchor && land->movement.held_by_contact(index)
                && !squad->path.nodes.empty() && squad->path.nodes.back() == request.end;
            // WLAB-17 runs its normal admission, switch and stop. Commit only
            // the actual order over that stop, with no synthetic replay input.
            if (packs || deploying) {
                const auto action = packs ? AbilityAction::deactivate : AbilityAction::activate;
                const PlayerCommand toggle{original.key, {id}, AbilityPayload{AbilityKind::deploy, action},
                    original.issuing_seat, original.origin, original.debug};
                land_ability_command(live, toggle, diagnostics, prior.objects_off, pending_ability_projectiles);
                if (launcher->second->state != (packs ? LandWalkState::undeploying : LandWalkState::deploying)) continue;
            }
            if (launcher != artillery.end()) replace_entry();
            // WLAB-35: a Stop can leave the ability on without keeping the gun on its mark.
            const auto pending_mark = stop ? session_detail::land_pending_mark(*this, *land, live, index) : std::nullopt;
            const auto pivot = pending_mark
                ? land->movement.finish_turn_step(index, Fixed::from_ratio(1, logical_frames_per_second).value())
                : LandMovement::PivotStop::none;
            const bool committed = pending_mark && (unit->state.order.kind == OrderKind::stop
                ? unit->state.order.destination == *pending_mark : pivot == LandMovement::PivotStop::committed);
            // A refused replacement leaves the current tracker and any pending search intact.
            if (anchor) land->movement.cut_splice_anchor(index, *anchor);
            // The order is accepted for this squad: it leaves any formation whose centre path is still being searched
            // (but not the orders this command just planned).
            session_detail::release_land_formation_member(*land, id, group_leads);
            land->searches.erase(id);
            if (!anchor && !under_route && pivot == LandMovement::PivotStop::none
                && !land->movement.drop_order(index, move != nullptr, airborne))
                return core::Result<TacticalTick>::failure(
                    detail::diagnostic(diagnostic_codes::invalid_command, "land stop rejected"));
            // A new order replaces a held destination without restarting the exit clock.
            const auto start = exiting ? unit->state.order.issued_tick : tick;
            const bool replacing_attack = unit->state.order.kind == OrderKind::attack;
            approaches.erase(id);
            unit->state.order = Order{};
            unit->state.order.issued_tick = start;
            if (move) {
                if (in_formation) {
                    // LMF-01/07: the lead's search is the formation's one centre path; every member waits for it.
                    const auto& plan = group_plans[planned->second.first];
                    static_cast<void>(land->movement.set_formation(index, plan.lead, planned->second.second));
                    if (id == plan.lead) {
                        LandFormationOrder formation;
                        formation.lead = plan.lead; formation.heading = plan.heading; formation.slots = plan.slots;
                        auto centre = land->requests.at(plan.lead);
                        centre.start = plan.start; centre.end = plan.destination; centre.mask = plan.mask;
                        centre.radius = std::max(centre.radius, plan.radius); centre.width = std::max(centre.width, plan.width);
                        // WLPA-100 per formation: the click was snapped for the class the order's squads share (LMF-03); a
                        // formation whose own class cannot reach that point (stock Hover bikes on Endor, where Steep closes
                        // the shared target) ends at the nearest position of its own zone, as one of its squads ordered
                        // alone would, instead of finding no route and dropping the order.
                        {
                            const std::array zone_masks{plan.mask};
                            land->destination_zones.prepare(land->occupancy, zone_masks);
                            if (const auto* zones = land->destination_zones.find(plan.mask))
                                if (const auto snapped = land_nearest_zone_position(land->occupancy, *zones, plan.start, plan.destination))
                                    centre.end = *snapped;
                            // The authored terrain grid can admit an end behind a neck its bodies do not fit. The width pass
                            // then floods up to its work limit, about 64 ticks, before the order moves. End at the nearest
                            // position of the physical grid at once, as the retry of a lone squad does after its refusal.
                            const auto physical = land_footprint(centre.radius, land->occupancy.terrain().spacing());
                            const auto width = std::max(centre.occupation_width,
                                static_cast<std::uint32_t>(static_cast<std::int64_t>(physical.high) - physical.low + 1));
                            if (width > 1) {
                                land->destination_zones.prepare(land->occupancy, zone_masks, width);
                                if (const auto* zones = land->destination_zones.find(plan.mask, width))
                                    if (const auto snapped = land_nearest_zone_position(land->occupancy, *zones, plan.start, centre.end))
                                        centre.end = *snapped;
                            }
                        }
                        formation.request = centre;
                        // An older pending order led by the same squad is released first.
                        // (its other members that this command renews keep their new field and search)
                        session_detail::release_land_formation_member(*land, plan.lead, {}, group_members);
                        land->searches.emplace(plan.lead, LandPathService::begin(land->occupancy, land->arena, centre));
                        land->formations[plan.lead] = std::move(formation);
                    }
                } else {
                    static_cast<void>(land->movement.set_formation(index, 0, {}));
                    land->requests[id] = request;
                    if (airborne) {
                        motion_detail::Calc calc;
                        const auto length = calc.length(calc.sub(request.end.x, request.start.x), calc.sub(request.end.y, request.start.y));
                        if (!calc.ok()) return core::Result<TacticalTick>::failure(calc.error("flight path length"));
                        if (!land->movement.install_path(index, {LandPathStatus::found, {request.start, request.end}, length}, tick))
                            return core::Result<TacticalTick>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                                "flight path rejected"));
                    } else if (!packing) land->searches.emplace(id, LandPathService::begin(land->occupancy, land->arena, request));
                }
                unit->state.order.kind = OrderKind::move; unit->state.order.destination = move->destination;
            } else if (attack) {
                static_cast<void>(land->movement.set_formation(index, 0, {}));
                unit->state.order.kind = OrderKind::attack;
                unit->state.order.target = attack->target;
                unit->state.order.hardpoint = attack->hardpoint;
                if (command->second.units.size() > 1 && land->content.formation.attack_authored && !squad->generic_team)
                    approaches.emplace(id, session_detail::LandAttackApproach{executed.size(), index});
            } else {
                static_cast<void>(land->movement.set_formation(index, 0, {}));
                unit->state.order.kind = OrderKind::stop;
                if (pending_mark) unit->state.order.destination = committed ? *pending_mark : unit->state.position;
            }
            // Move releases the target. Stop ends a directed attack but leaves a
            // passive contact alone. Neither restarts the LC-30 opportunity clock.
            const bool release_target = move || replacing_attack;
            if (!packing && attack) land->combat_state.targets[id] = {attack->target, tick};
            else if (!packing && release_target) land->combat_state.targets[id].first = invalid_entity_id;
            session_detail::land_forget_waiting(abilities, *unit);
            // Commands are sparse ordered commits. The ordinary member target/fire service is partitioned.
            for (const auto& member : land->movement.members()) if (member.squad == index) {
                const auto child = std::lower_bound(live.begin(), live.end(), member.object,
                    [](const auto& row, EntityId key) { return row.state.entity_id < key; });
                if (!land->ongoing_effects.empty()) {
                    // Release a replaced quake before checking the caster lock for
                    // the new order. Repeating the target keeps the next pulse.
                    std::erase_if(land->ongoing_effects, [&](const auto& effect) {
                        const auto* quake = std::get_if<session_detail::LandEarthquake>(&effect);
                        return quake && quake->channel.caster == member.object
                            && (!attack || quake->channel.target != attack->target);
                    });
                    // WLAB-55: an attack on another target releases the whole old gather, even if the new target is out of
                    // reach, and the caster rests before its next drain. An attack on a victim it already has keeps the drain.
                    if (attack) for (auto& effect : land->ongoing_effects) {
                        auto* beam = std::get_if<session_detail::LandDrain>(&effect);
                        if (!beam || !beam->charged || beam->ready || beam->victims.caster != member.object) continue;
                        const auto& victims = beam->victims.damaged;
                        const auto held = [&](const EntityId target) {
                            return std::binary_search(victims.begin(), victims.end(), target);
                        };
                        if (held(attack->target) || std::any_of(land->movement.members().begin(), land->movement.members().end(),
                                [&](const auto& other) { return squads[other.squad].object == attack->target && held(other.object); }))
                            continue;
                        const auto* data = land->content.attack(child->state.type_id, AbilityKind::drain_life, true);
                        beam->victims.damaged.clear();
                        beam->ready = tick + (data ? data->charge_frames : 1U);
                    }
                }
                child->state.order = unit->state.order;
                session_detail::land_forget_waiting(abilities, *child);
                if (child->abilities) {
                    const auto* profile = abilities.find(child->state.type_id);
                    const auto area = profile ? ability_slot(*profile, AbilityKind::barrage) : std::nullopt;
                    if (area) {
                        auto& slot = child->abilities->slots[*area];
                        if (slot.active) {
                            const auto& row = profile->abilities[*area];
                            static_cast<void>(deactivate_ability(row, slot, tick, AbilityEndCause::new_order,
                                land_recharge(live, *child, row)));
                        }
                        if (!pending_mark) slot.position.reset();
                    }
                }
                if (attack && !land->held_by_attack(member.object)) {
                    const auto handlers = land->content.attacks.find(child->state.type_id);
                    if (handlers != land->content.attacks.end()) {
                        CombatRandom roll(setup.seed, tick, member.object, land_attack_activation_slot);
                        for (std::size_t handler = 0; handler < handlers->second.size(); ++handler) {
                            const auto& strike = handlers->second[handler];
                            if (strike.style != LandAttackStyle::eat && strike.style != LandAttackStyle::generic
                                && strike.style != LandAttackStyle::sweep) continue;
                            const auto appropriate = [&](EntityId candidate) {
                                const auto* body = session_detail::land_live_unit(live, candidate);
                                const auto* profile = body ? combat.find(body->state.type_id) : nullptr;
                                if (!body || !body->durability || !profile
                                    || !special_type_matches(strike.filter, body->state.type_id, profile->category_bits)) return false;
                                Fixed dx, dy, distance;
                                if (!math::try_subtract(body->state.position.x, child->state.position.x, dx)
                                    || !math::try_subtract(body->state.position.y, child->state.position.y, dy)
                                    || !math::try_length(math::Vec2{dx, dy}, distance)
                                    || land_ability_range(strike.range, true, distance, Fixed{}) != AbilityRange::in_range) return false;
                                if (strike.style == LandAttackStyle::eat) return !land->held_by_attack(candidate);
                                const auto bearing = math::atan2_turn(dy, dx);
                                Fixed delta;
                                if (!bearing || !math::try_subtract(bearing.value(), member.hull_facing(), delta)) return false;
                                const auto error = math::wrap_turn(delta).raw();
                                const auto limit = Fixed::from_ratio(strike.style == LandAttackStyle::sweep ? 15 : 5, 360).value();
                                return error >= -limit.raw() && error <= limit.raw();
                            };
                            EntityId victim = attack->target;
                            if (!appropriate(victim)) {
                                victim = invalid_entity_id;
                                for (const auto& other : land->movement.members())
                                    if (squads[other.squad].object == attack->target && appropriate(other.object)) {
                                        victim = other.object;
                                        break;
                                    }
                            }
                            if (!victim || strike.chance <= Fixed{}
                                || roll.uniform(0, static_cast<std::uint32_t>(Fixed::scale - 1)) > strike.chance.raw()) continue;
                            land->ongoing_effects.emplace_back(session_detail::LandMelee{member.object, victim,
                                static_cast<std::uint32_t>(handler), tick, member.hull_facing(), false});
                            break;
                        }
                    }
                }
                // WLAB-47: a special attack follows an admitted attack order. It has no
                // command-card switch and never takes the victim's locomotor lock.
                if (attack && !land->content.earthquake_targets.empty() && !land->held_by_attack(member.object)) {
                    const auto* quake = land->content.attack(child->state.type_id, AbilityKind::none);
                    const auto* victim = quake ? session_detail::land_live_unit(live, attack->target) : nullptr;
                    const auto* target_profile = victim ? combat.find(victim->state.type_id) : nullptr;
                    const auto& eligible = land->content.earthquake_targets;
                    Fixed dx, dy, distance;
                    if (victim && victim->durability && quake->interval && target_profile
                        && std::binary_search(eligible.begin(), eligible.end(), victim->state.type_id)
                        && special_type_matches(quake->filter, victim->state.type_id, target_profile->category_bits)
                        && math::try_subtract(victim->state.position.x, child->state.position.x, dx)
                        && math::try_subtract(victim->state.position.y, child->state.position.y, dy)
                        && math::try_length(math::Vec2{dx, dy}, distance)
                        && land_ability_range(quake->range, true, distance, Fixed{}) == AbilityRange::in_range) {
                        CombatRandom roll(setup.seed, tick, member.object, land_attack_activation_slot);
                        if (roll.uniform(0, static_cast<std::uint32_t>(Fixed::scale - 1)) < quake->chance.raw()) {
                            land->ongoing_effects.emplace_back(session_detail::LandEarthquake{
                                {member.object, attack->target, tick, tick + quake->interval}});
                            land->cue(LandAbilityCue::Moment::activated, AbilityKind::none, tick, *child, *child, attack->target);
                            // WLAB-47, WLAB-58: the start ends the caster's cloak: a Force cloak with its own fade,
                            // any other cloak with the 0.3 s fade.
                            if (child->abilities && child->abilities->stealth_on) {
                                const auto* holder = abilities.find(child->state.type_id);
                                if (!holder || !ability_slot(*holder, AbilityKind::force_cloak))
                                    land->quick_reveals.insert(member.object);
                                clear_stealth(*child);
                            }
                        }
                    }
                }
                if (move && !land->ongoing_effects.empty()) {
                    const auto* attack_profile = land->content.attack(child->state.type_id, AbilityKind::force_telekinesis);
                    if (attack_profile && attack_profile->terminate_on_move)
                        std::erase_if(land->ongoing_effects, [&](const auto& effect) {
                            const auto* hold = std::get_if<session_detail::LandTelekinesis>(&effect);
                            return hold && hold->caster == member.object;
                        });
                }
                // WAB-51: only an admitted replacement cancels Hunt. This order
                // has already replaced the path and will set the new target below.
                if (child->abilities) {
                    const auto* held = abilities.find(child->state.type_id);
                    const auto slot = held ? ability_slot(*held, AbilityKind::hunt) : std::nullopt;
                    if (slot && child->abilities->slots[*slot].active)
                        static_cast<void>(deactivate_ability(held->abilities[*slot], child->abilities->slots[*slot], tick,
                            AbilityEndCause::new_order));
                }
                if (child->combat && (attack || release_target)) {
                    child->combat->attack_target = attack ? attack->target : invalid_entity_id;
                    child->combat->attack_hardpoint = attack ? attack->hardpoint : no_hardpoint;
                    child->combat->direct = attack != nullptr;
                    if (attack) child->combat->next_scan_frame = tick;
                    for (auto& weapon : child->combat->weapons) weapon.opportunity.target = invalid_entity_id;
                }
            }
        }
        executed.push_back(original);
        command = pending.erase(command);
    }
    // LR1-01/02: commands see existing locks. New clashes see the targets
    // left by those commands, before autonomous actions or locomotion.
    if (auto served = session_detail::land_duel_prefix(*this, *land, live, executor); !served)
        return core::Result<TacticalTick>::failure(served.error());
    land_bribe_retry(live, waiting_bribes, prior.objects_off, pending_ability_projectiles);
    if (!prior.cease_fire) land_ability_autofire(live, prior.objects_off, pending_ability_projectiles);
    if (hunt_due) {
        if (auto hunted = session_detail::land_hunt_service(*this, *land, live, executor); !hunted)
            return core::Result<TacticalTick>::failure(hunted.error());
    }
    std::vector<Fixed> point_clips;
    {
        // LC-29: an ordered target the guns cannot reach yet is walked to; a squad in reach holds and fires.
        core::tick_profile::Scope phase("land-attack-chase");
        auto chase = session_detail::land_chase_plan(*this, *land, live, approaches);
        if (!chase) return core::Result<TacticalTick>::failure(chase.error());
        if (!approaches.empty()) session_detail::begin_land_attack_formations(*land, approaches);
        using ChaseKind = session_detail::LandChaseAction::Kind;
        land->body_aims.clear();
        for (const auto& action : chase.value()) {
            const auto index = action.squad;
            if (action.kind == ChaseKind::aim) {
                if (action.body_aim.target != invalid_entity_id) land->movement.settle(index);
                land->body_aims.push_back(action.body_aim);
                continue;
            }
            if (action.kind == ChaseKind::clip) {
                if (point_clips.empty()) point_clips.resize(land->movement.squads().size());
                point_clips[index] = action.distance;
                continue;
            }
            const auto id = land->movement.squads()[index].object;
            if (action.kind == ChaseKind::walk) {
                const auto entry = approaches.find(id);
                if (entry != approaches.end() && entry->second.grouped) continue;
            }
            // A retry replaces a path. A Stop here would also tear down a neighbour's detour.
            const bool retry = action.kind == ChaseKind::approach;
            if (retry) land->movement.settle(index, true);
            const auto position = land->movement.squads()[index].position;
            const bool generic_team = land->movement.squads()[index].generic_team;
            auto* root = session_detail::land_live_unit(live, id);
            if (root == nullptr) continue;
            if (action.kind == ChaseKind::deploy) {
                // The order's own test (minimum range, category, a gun that can engage) decides here too: a refused piece
                // stays packed and is asked again on the next cadence frame.
                const auto saved = root->state.order;
                const auto members = land->movement.members();
                const auto launcher = std::find_if(members.begin(), members.end(),
                    [index](const auto& member) { return member.squad == index; });
                if (launcher == members.end()) continue;
                const std::array sources{launcher->object};
                std::vector<LiveUnit> units;
                const auto world = launcher_world(units, saved.target, sources);
                if (!world) return core::Result<TacticalTick>::failure(world.error());
                if (land_deploy_attack(world.value(), launcher->object, saved.target, saved.hardpoint)
                    != session_detail::LandDeployAttack::engage) continue;
                // The switch ends the order like any manual one; the order and its target come back once it has taken.
                const PlayerCommand toggle{{tick, root->state.owner, 0}, {id}, AbilityPayload{AbilityKind::deploy, AbilityAction::activate}};
                std::vector<core::Diagnostic> refused; // a refusal retries on the next cadence frame
                land_ability_command(live, toggle, refused, prior.objects_off, pending_ability_projectiles);
                root = session_detail::land_live_unit(live, id);
                if (root == nullptr || root->state.order.kind == OrderKind::attack) continue;
                root->state.order = saved;
                land->combat_state.targets[id] = {saved.target, tick};
                for (const auto& member : land->movement.members()) if (member.squad == index) {
                    auto* child = session_detail::land_live_unit(live, member.object);
                    if (child == nullptr) continue;
                    child->state.order = saved;
                    if (!child->combat) continue;
                    child->combat->attack_target = saved.target;
                    child->combat->attack_hardpoint = saved.hardpoint;
                    child->combat->direct = true;
                    child->combat->next_scan_frame = tick;
                    for (auto& weapon : child->combat->weapons) weapon.opportunity.target = invalid_entity_id;
                }
                continue;
            }
            if (action.kind == ChaseKind::lay) {
                // WLAB-70: the waiting mine order is in reach. It runs as an ordinary one; a refusal retries on the next frame.
                auto* holder = session_detail::land_live_unit(live, action.holder);
                const auto* waiting = holder ? session_detail::land_mine_order(abilities, *holder) : nullptr;
                if (!waiting) continue;
                AbilityPayload order{AbilityKind::proximity_mines, AbilityAction::activate};
                order.position = waiting->position;
                std::vector<core::Diagnostic> refused;
                land_ability_command(live, {{tick, root->state.owner, 0}, {id}, order}, refused, prior.objects_off,
                    pending_ability_projectiles, action.holder == id ? invalid_entity_id : action.holder);
                continue;
            }
            auto request = land->requests.at(id);
            if (action.kind == ChaseKind::turn) {
                // A request that ends where the squad stands marks the turn: it is over once the heading is met.
                if (!land->movement.turn_towards(index, action.goal, tick)) continue;
                session_detail::release_land_formation_member(*land, id);
                request.start = request.end = land->movement.squads()[index].position;
                land->requests[id] = request;
                continue;
            }
            if (retry) {
                // The target arc already checked the zone and neighbouring boxes. Ordinary
                // Move placement can displace this point back outside the weapon's reach.
                request.start = position;
                request.end = action.goal;
            } else if (action.kind == ChaseKind::walk || action.kind == ChaseKind::restart
                || action.kind == ChaseKind::leave || action.kind == ChaseKind::crush) {
                request.start = position;
                request.end = action.goal;
                if (action.kind == ChaseKind::leave) {
                    const std::array masks{request.mask};
                    land->destination_zones.prepare(land->occupancy, masks);
                    // LP-24 reads the hard radius (the length of both half sizes), not the soft one the path keeps clear.
                    Fixed hard{};
                    for (const auto& member : land->movement.members()) {
                        if (member.squad != index) continue;
                        const auto length = math::length(math::Vec2{member.hard_x > Fixed{} ? member.hard_x : member.profile.radius,
                            member.hard_y > Fixed{} ? member.hard_y : member.profile.radius});
                        if (!length) return core::Result<TacticalTick>::failure(length.error());
                        hard = std::max(hard, length.value());
                    }
                    const auto open = land_find_standoff_position(land->occupancy, {position, action.goal, action.minimum,
                        action.distance, hard, land->destination_zones.find(request.mask)});
                    if (!open) continue;
                    request.end = *open;
                }
                // Do not relocate a crush order to a formation slot beside the victim.
                if (action.kind != ChaseKind::crush && !session_detail::place_land_move(*land, request, generic_team, false)) continue;
            }
            session_detail::release_land_formation_member(*land, id);
            land->searches.erase(id);
            if (action.kind == ChaseKind::plant) {
                land->movement.finish_point_approach(index, action.goal, action.turret_yaw);
                continue;
            }
            if (action.kind == ChaseKind::restart) land->movement.restart_point_approach(index);
            if (action.kind == ChaseKind::stop) {
                // LC-29: a grenade squad brakes from the first frame in which its arc reaches, as in the original. Other
                // squads walk a margin further in and stand at once.
                const auto members = land->movement.members();
                const auto member = std::find_if(members.begin(), members.end(), [index](const auto& row) { return row.squad == index; });
                const auto* body = member == members.end() ? nullptr : session_detail::land_live_unit(live, member->object);
                if (body != nullptr && detail::body_weapon(combat.find(body->state.type_id),
                        land->alternate_projectile(body->state.entity_id)).is_grenade()) {
                    if (const auto end = land->movement.brake(index)) {
                        static_cast<void>(land->movement.set_formation(index, 0, {}));
                        request.end = *end;
                        land->requests[id] = request;
                        continue;
                    }
                }
            }
            static_cast<void>(land->movement.drop_order(index, retry));
            if (action.kind == ChaseKind::stop) continue;
            static_cast<void>(land->movement.set_formation(index, 0, {}));
            land->requests[id] = request;
            land->searches.emplace(id, LandPathService::begin(land->occupancy, land->arena, request));
        }
    }
    {
        core::tick_profile::Scope phase("land-path-slices");
        land->search_order.clear();
        for (auto& [id, search] : land->searches) { static_cast<void>(id); land->search_order.push_back(&search); }
        LandPathAdmission admission(land_session_path_budget, 1);
        admission.begin_frame(tick);
        // One search alone may use the whole tick's budget; several share it equally (never below the base slice). The
        // choice depends on the number of pending searches only, so it is the same on any worker count.
        const auto pending_searches = std::max<std::uint64_t>(land->search_order.size(), 1);
        const auto slice = std::clamp<std::uint64_t>(land_session_path_budget / pending_searches, land_session_path_slice,
            land_session_path_budget);
        auto slices = land->scheduler.run(executor, land->search_order, admission, slice);
        if (!slices) return core::Result<TacticalTick>::failure(slices.error());
        for (auto search = land->searches.begin(); search != land->searches.end();) {
            if (!LandPathService::ended(search->second)) { ++search; continue; }
            if (const auto formation = land->formations.find(search->first); formation != land->formations.end()) {
                // LMF-07: the centre path of a formation ended; every member takes the shared route at its slot.
                auto path = LandPathService::result(search->second);
                const auto order = std::move(formation->second);
                land->formations.erase(formation);
                search = land->searches.erase(search);
                if (path.status != LandPathStatus::found && order.request.width > Fixed{}) {
                    // What retail does after a refused formation path was not read (unverified). A formation wider than a
                    // gap its members fit alone must not stand still: the centre path is asked once more without a width
                    // (the members narrow along it, LMF-07).
                    auto again = order;
                    again.request.width = Fixed{};
                    land->searches.emplace(again.lead, LandPathService::begin(land->occupancy, land->arena, again.request));
                    land->formations[again.lead] = std::move(again);
                } else if (path.status != LandPathStatus::found) {
                    // A second refusal: every member searches alone for its slot, and says so if it finds no route.
                    for (const auto& slot : order.slots) {
                        // They no longer name a lead that has no order.
                        const auto all = land->movement.squads();
                        const auto member = std::find_if(all.begin(), all.end(), [&](const auto& row) { return row.object == slot.id; });
                        if (member != all.end()) static_cast<void>(land->movement.set_formation(static_cast<std::size_t>(member - all.begin()), 0, {}));
                        session_detail::begin_land_member_search(*land, slot.id, order, slot.offset);
                    }
                } else {
                    const auto* lead = session_detail::land_live_unit(live, order.lead);
                    const auto click = lead != nullptr && lead->state.order.kind == OrderKind::move
                        ? math::Vec2{lead->state.order.destination.x, lead->state.order.destination.y} : path.nodes.back();
                    for (const auto& alone : session_detail::install_land_formation(*land, order, path, click, tick))
                        session_detail::begin_land_member_search(*land, alone.first, order, alone.second);
                }
                continue;
            }
            const auto squads = land->movement.squads();
            const auto squad = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == search->first; });
            if (squad == squads.end()) { search = land->searches.erase(search); continue; }
            auto path = LandPathService::result(search->second);
            // The authored terrain grid can admit a destination behind a neck too
            // narrow for width repair. Retry at the closest reachable ring on the
            // physical grid, retaining the original mask, width and slice budget.
            // On unchanged ground the adjusted endpoint is already in this zone,
            // so a second refusal falls through to the normal rejection.
            if (path.status == LandPathStatus::width_rejected) {
                auto& request = land->requests.at(search->first);
                const auto physical = land_footprint(request.radius, land->occupancy.terrain().spacing());
                const auto width = std::max(request.occupation_width,
                    static_cast<std::uint32_t>(static_cast<std::int64_t>(physical.high) - physical.low + 1));
                const std::array masks{request.mask};
                land->destination_zones.prepare(land->occupancy, masks, width);
                const auto& zones = *land->destination_zones.find(request.mask, width);
                const auto adjusted = land_nearest_zone_position(land->occupancy, zones, request.start, request.end);
                if (width > 1 && adjusted && *adjusted != request.end) {
                    // Reuse the formation's continuous anchor search with the wider
                    // footprint. A cell centre can overshoot an open diagonal anchor.
                    // Accept only anchors in the connected physical zone, so a failed
                    // second search cannot re-enter this adjustment on unchanged ground.
                    auto destination = *adjusted;
                    if (!squad->generic_team && land->content.formation.authored) {
                        const std::array single{request.entity};
                        const auto plans = session_detail::plan_land_group_move(*land, single, request.end, {}, width);
                        if (plans && !plans->empty()) {
                            const auto anchor = plans->front().destination;
                            if (land_nearest_zone_position(land->occupancy, zones, request.start, anchor) == anchor)
                                destination = anchor;
                        }
                    }
                    request.end = destination;
                    search->second = LandPathService::begin(land->occupancy, land->arena, request);
                    ++search;
                    continue;
                }
            }
            if (path.status != LandPathStatus::found)
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    "land move path search ended without a route", {}, core::Severity::warning));
            const auto id = search->first;
            const auto index = static_cast<std::size_t>(squad - squads.begin());
            // WLPA-88/89: a result that starts at the squad's current splice anchor joins the walk without a stop. A
            // too-sharp corner or a stale result searches once from standing (the stop and turn of WLPA-68).
            bool again = false;
            if (path.status == LandPathStatus::found && land->movement.held_by_contact(index) && !squad->path.nodes.empty()
                && !path.nodes.empty() && path.nodes.back() == squad->path.nodes.back()) {
                static_cast<void>(land->movement.place_under_route(index, std::move(path)));
            } else if (path.status == LandPathStatus::found) {
                auto result = LandMovement::SpliceResult::rejected;
                if (const auto anchor = land->movement.splice_anchor(index); anchor && !path.nodes.empty() && path.nodes.front() == *anchor)
                    result = land->movement.splice_path(index, path);
                if (result == LandMovement::SpliceResult::sharp) again = true;
                else if (result == LandMovement::SpliceResult::rejected) {
                    if (path.nodes.empty() || path.nodes.front() != squad->position
                        || !land->movement.install_path(index, std::move(path), tick, &land->content.formation)) again = true;
                }
            } else if (squad->order == LandMoveOrder::following || squad->order == LandMoveOrder::recovering) {
                // The replacement found no route: the squad that kept walking for it now stops, as before.
                if (!land->movement.drop_order(index)) return core::Result<TacticalTick>::failure(
                    detail::diagnostic(diagnostic_codes::invalid_command, "land stop rejected"));
            }
            search = land->searches.erase(search);
            if (again) {
                auto request = land->requests.at(id);
                if (!land->movement.drop_order(index, true)) return core::Result<TacticalTick>::failure(
                    detail::diagnostic(diagnostic_codes::invalid_command, "land stop rejected"));
                request.start = land->movement.squads()[index].position;
                land->requests[id] = request;
                land->searches.emplace(id, LandPathService::begin(land->occupancy, land->arena, request));
            }
        }
    }
    // WLEN-05: after the path preparation, before the objects are serviced.
    weather_changed |= service_land_weather(land->environment.weather, land->weather_scenario(), land->environment.stream);
    const auto formation_speeds = session_detail::prepare_land_formation_speeds(*land, executor);
    if (!formation_speeds) return core::Result<TacticalTick>::failure(formation_speeds.error());
    if (!session_detail::land_refresh_pads(*land, pads, live)) return core::Result<TacticalTick>::failure(detail::diagnostic(
        diagnostic_codes::invalid_setup, "land pad body is outside the supported range"));
    std::size_t rushing = 0;
    const auto fires = land->burning_alone();
    // A Berserker rush overrides the coordinated speed only for its lifetime (WLAB-54).
    for (const auto& effect : land->ongoing_effects) {
        const auto* area = std::get_if<session_detail::LandAreaAttack>(&effect);
        if (!area || area->kind != AbilityKind::berserker) continue;
        const auto* source = session_detail::land_live_unit(live, area->caster);
        if (!source) continue;
        const auto* spin = land->content.attack(source->state.type_id, area->kind);
        if (!spin || tick - area->started >= spin->duration) continue;
        for (const auto& body : land->movement.members()) if (body.object == area->caster) {
            ++rushing;
            const auto index = static_cast<std::size_t>(&body - land->movement.members().data());
            if (!land->movement.set_speed_bonus(index, {}, {}, spin->speed))
                return core::Result<TacticalTick>::failure(detail::diagnostic(
                    diagnostic_codes::invalid_setup, "invalid land rush speed"));
            if (land->formation_speeds.empty()) land->formation_speeds.resize(land->movement.squads().size());
            land->formation_speeds[body.squad] = spin->speed;
            break;
        }
    }
    // #10877: the movement members that fly, with the distance each loiters per frame once its move has ended.
    land->loiter_steps.clear();
    land->attack_runs.clear();
    if (land->loiters) {
        const auto members = land->movement.members();
        land->loiter_steps.resize(members.size());
        land->attack_runs.resize(members.size());
        // LC-90: build a single pre-move view for the ordered flyers and their targets only.
        // As in the fire pass the first member leads, and a wrapper resolves against its roster.
        const auto squads = land->movement.squads();
        std::map<EntityId, std::vector<EntityId>> rosters;
        std::set<EntityId> participants;
        std::vector<EntityId> leaders(squads.size());
        for (std::size_t i = 0; i < members.size(); ++i) {
            auto& leader = leaders[members[i].squad];
            if (!leader) leader = members[i].object;
            const auto* unit = session_detail::land_live_unit(live, members[i].object);
            if (!unit) continue;
            const auto found = land->member_clearance.find(unit->state.type_id);
            if (found == land->member_clearance.end()) continue;
            land->loiter_steps[i] = found->second.loiter;
            if (!found->second.flying || unit->state.order.kind != OrderKind::attack) continue;
            participants.insert(leader);
            participants.insert(unit->state.order.target);
            rosters.try_emplace(unit->state.order.target);
        }
        if (!participants.empty()) {
            for (const auto& member : members) {
                const auto row = rosters.find(squads[member.squad].object);
                if (row == rosters.end()) continue;
                row->second.push_back(member.object);
                participants.insert(member.object);
            }
            std::vector<LiveUnit> attack_units;
            attack_units.reserve(participants.size());
            for (const auto id : participants)
                if (const auto* body = session_detail::land_live_unit(live, id)) attack_units.push_back(*body);
            auto view = combat_world(attack_units, starts, tick, executor, prior.cease_fire);
            if (!view) return core::Result<TacticalTick>::failure(view.error());
            auto& world = view.value();
            for (auto& [id, roster] : rosters)
                if (!roster.empty()) world.teams.emplace_back(id, std::move(roster));
            for (std::size_t i = 0; i < members.size(); ++i) {
                const auto* unit = session_detail::land_live_unit(live, members[i].object);
                if (!unit || unit->state.order.kind != OrderKind::attack) continue;
                const auto* leader = world.find(leaders[members[i].squad]);
                if (!leader) continue;
                const auto* target = land_order_target(world, *leader, unit->state.order.target);
                if (!target) continue;
                const auto flight = land->member_clearance.find(unit->state.type_id);
                if (flight == land->member_clearance.end() || !flight->second.flying) continue;
                const auto& clearance = flight->second;
                // LR6-18. Fly to a visible ordered target even outside firing
                // range. The stationary squad anchor does not fly the pass.
                const auto& member = members[i];
                motion_detail::Calc calc;
                // LR6-18. Test arrival at the current leg's speed. A replacement
                // path gets its own limit once its endpoint has been chosen.
                auto length = member.strafe_length;
                auto travel = land_flight_step(member, member.speed, length);
                if (!travel) return core::Result<TacticalTick>::failure(detail::diagnostic(
                    diagnostic_codes::invalid_setup, "land attack speed overflow"));
                auto goal = target->position;
                const auto point = member.terrain_target;
                const auto distance = [&](Vec2 xy) {
                    return calc.length(calc.sub(xy.x, member.position.x), calc.sub(xy.y, member.position.y));
                };
                // LR6-18. A path owns the destination chosen when it began. The
                // closest live member of a ground squad can change mid-pass.
                // It cannot end a leg or pull its endpoint sideways.
                const bool extension = member.strafe_leg == LandStrafeLeg::outbound;
                const auto remaining = distance(point);
                bool turn_back = extension && remaining <= travel->distance;
                if (extension && !turn_back && member.profile.turn_rate > Fixed{}) {
                    // LR6-18. Approximate the end of the outbound path by the
                    // tangent where the returning arc reaches the strafe extent.
                    // Its centre is one turn radius to the side of the aircraft.
                    const auto omega = calc.mul(member.profile.turn_rate, motion_detail::two_pi);
                    const auto bend = calc.div(travel->speed, omega);
                    if (bend < calc.sub(clearance.strafe, bend)) {
                        const auto range = std::max(Fixed{}, calc.sub(clearance.strafe, remaining));
                        turn_back = calc.add(calc.length(range, bend), bend) >= clearance.strafe;
                    }
                }
                const bool started = member.strafe_leg == LandStrafeLeg::none || turn_back
                    || (!extension && remaining <= travel->distance);
                auto leg = LandStrafeLeg::inbound;
                if (!started) {
                    // Object approaches track physical height each tick. An
                    // extension is a fixed position, including its height.
                    goal.x = point.x;
                    goal.y = point.y;
                    if (extension) goal.z = member.strafe_height;
                    leg = member.strafe_leg;
                } else {
                    // LR6-18, WWP-21. The same soft footprint applies to buildings
                    // and mobile targets. Only an object approach goes to the far
                    // side. An extension is already an explicit position.
                    const auto radius = detail::target_soft_radius(world.motion, *target);
                    const auto inside = calc.add(radius, calc.mul(clearance.strafe, Fixed::from_ratio(3, 10).value()));
                    if (!turn_back && clearance.strafe > Fixed{} && distance({goal.x, goal.y}) < inside) {
                        const auto axis = math::sin_cos_turn(member.facing);
                        goal.x = calc.add(goal.x, calc.mul(axis.cosine, clearance.strafe));
                        goal.y = calc.add(goal.y, calc.mul(axis.sine, clearance.strafe));
                        goal.z = calc.add(goal.z, target->profile ? target->profile->flight_target_adjustment()
                                                                 : motion_detail::whole(6));
                        goal.z = calc.add(goal.z, clearance.prepare);
                        leg = LandStrafeLeg::outbound;
                    } else if (radius > Fixed{}) {
                        // Normalize before projecting to XY. The vertical component
                        // uses the physical centres, independent of the pitch goal.
                        const auto dx = calc.sub(target->position.x, member.position.x);
                        const auto dy = calc.sub(target->position.y, member.position.y);
                        const auto dz = calc.sub(target->position.z, unit->state.position.z);
                        const auto separation = calc.length(calc.length(dx, dy), dz);
                        if (separation > Fixed{}) {
                            goal.x = calc.add(goal.x, calc.mul(radius, calc.div(dx, separation)));
                            goal.y = calc.add(goal.y, calc.mul(radius, calc.div(dy, separation)));
                        }
                    }
                    length = distance({goal.x, goal.y});
                    travel = land_flight_step(member, member.speed, length);
                    if (!travel) return core::Result<TacticalTick>::failure(detail::diagnostic(
                        diagnostic_codes::invalid_setup, "land attack speed overflow"));
                }
                if (!calc.ok()) return core::Result<TacticalTick>::failure(calc.error("land attack destination"));
                if (travel->distance <= Fixed{}) continue;
                land->loiter_steps[i] = travel->distance;
                land->attack_runs[i] = LandAttackRun{goal, turn_back, leg, started, travel->speed, length,
                    {target->position.x, target->position.y}};
            }
        }
    }
    // WLAB-61: turn in place through the normal movement rate clamp. Track the
    // target position seen at proposal time even if it moves in the same tick.
    std::vector<std::optional<Fixed>> aim_headings;
    // LC-31: the same turn brings a gun without a turret to bear. No order, path or leg clip takes part.
    std::sort(land->body_aims.begin(), land->body_aims.end(), [](const auto& a, const auto& b) { return a.body < b.body; });
    for (const auto& aim : land->body_aims) {
        const auto members = land->movement.members();
        const auto body = std::lower_bound(members.begin(), members.end(), aim.body,
            [](const auto& member, EntityId key) { return member.object < key; });
        if (body == members.end() || body->object != aim.body) continue;
        // The gun does not wait for a slower visible hull, so its target can be gone first. The hull then finishes the turn.
        if (aim.target == invalid_entity_id && (body->hull_facing() == body->facing
                || land->movement.squads()[body->squad].facing != body->facing)) continue;
        if (aim_headings.empty()) aim_headings.resize(members.size());
        aim_headings[static_cast<std::size_t>(body - members.begin())] = aim.heading;
    }
    for (const auto& effect : land->ongoing_effects) {
        const auto* area = std::get_if<session_detail::LandAreaAttack>(&effect);
        if (!area || area->kind != AbilityKind::flame_thrower) continue;
        const auto* target = session_detail::land_live_unit(live, area->target);
        const auto members = land->movement.members();
        const auto body = std::lower_bound(members.begin(), members.end(), area->caster,
            [](const auto& member, EntityId key) { return member.object < key; });
        if (!target || body == members.end() || body->object != area->caster) continue;
        // A fixed body cannot satisfy an alignment wait. Keep its ordinary spray clock.
        // The observed pivot belongs to a lone caster. Keep formation orders in
        // charge of the facing of squads with more than one body.
        if (body->profile.turn_rate <= Fixed{} || land->movement.member_count(body->squad) != 1) continue;
        Fixed dx, dy;
        if (!math::try_subtract(target->state.position.x, body->position.x, dx)
            || !math::try_subtract(target->state.position.y, body->position.y, dy)
            || (dx == Fixed{} && dy == Fixed{})) continue;
        const auto heading = math::atan2_turn(dy, dx);
        if (!heading) continue;
        if (aim_headings.empty()) aim_headings.resize(members.size());
        aim_headings[static_cast<std::size_t>(body - members.begin())] = heading.value();
    }
    // WLAB-67/68: a hacker and a repairer keep facing their target, also when it moves or their place lies elsewhere.
    const auto face_on = [&](const EntityId caster, const EntityId victim) {
        const auto* target = session_detail::land_live_unit(live, victim);
        const auto members = land->movement.members();
        const auto body = std::lower_bound(members.begin(), members.end(), caster,
            [](const auto& member, EntityId key) { return member.object < key; });
        Fixed dx, dy;
        if (!target || body == members.end() || body->object != caster || body->profile.turn_rate <= Fixed{}
            || !math::try_subtract(target->state.position.x, body->position.x, dx)
            || !math::try_subtract(target->state.position.y, body->position.y, dy)
            || (dx == Fixed{} && dy == Fixed{})) return;
        const auto heading = math::atan2_turn(dy, dx);
        if (!heading) return;
        if (aim_headings.empty()) aim_headings.resize(members.size());
        aim_headings[static_cast<std::size_t>(body - members.begin())] = heading.value();
    };
    // WLAB-42: the order turned the caster of Force lightning to its victim, which dies in the same service, so there is nothing
    // left to face on. The caster keeps that heading until the clip ends. A lone body's container turned with it and holds it already.
    const auto hold_facing = [&](const EntityId caster) {
        const auto members = land->movement.members();
        const auto body = std::lower_bound(members.begin(), members.end(), caster,
            [](const auto& member, EntityId key) { return member.object < key; });
        if (body == members.end() || body->object != caster || land->movement.single_body(body->squad)) return;
        if (aim_headings.empty()) aim_headings.resize(members.size());
        aim_headings[static_cast<std::size_t>(body - members.begin())] = body->facing;
    };
    for (const auto& effect : land->ongoing_effects) {
        if (const auto* hack = std::get_if<session_detail::LandHack>(&effect)) face_on(hack->member, hack->target);
        else if (const auto* bolt = std::get_if<session_detail::LandLightning>(&effect)) hold_facing(bolt->caster);
    }
    if (land_repairs()) for (const auto& unit : live) if (unit.abilities)
        if (const auto repair = land_repair_view(unit.state.type_id, *unit.abilities)) face_on(repair->caster, repair->victim);
    // LDA-01. Use the accepted paths, including chase, stop and replacement orders.
    if (land->automatic_deployment) {
        const auto advanced = land_phase(executor, "land-automatic-deployment", tick_partition_count, [&](std::size_t partition) {
            const auto members = land->movement.members();
            const auto range = partition_range(partition, members.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto* body = session_detail::land_live_unit(live, members[i].object);
                if (!body) continue;
                const auto policy = land->content.fire_deployments.find(body->state.type_id);
                if (policy != land->content.fire_deployments.end() && policy->second.automatic)
                    land->movement.advance_automatic(i, policy->second);
            }
        });
        if (!advanced) return core::Result<TacticalTick>::failure(advanced.error());
    }
    // Hold only during movement proposals. The deployment gate belongs to its own
    // animation, so preserve any pre-existing lock and never serialize a borrowed gate.
    std::vector<EntityId> held_members;
    // WLAB-56/66: one service frees a thrower's targeting and movement. The attack service ends the
    // throw between the two phases, so the guns keep the hold this tick's movement saw.
    land->throw_holds.clear();
    for (const auto& effect : land->ongoing_effects)
        if (const auto* shot = std::get_if<session_detail::LandThrow>(&effect); shot && land->held_by_throw(*shot))
            land->throw_holds.push_back(shot->flight.caster);
    std::sort(land->throw_holds.begin(), land->throw_holds.end());
    if (!land->ongoing_effects.empty()) for (const auto& body : land->movement.members()) {
        if (!land->held_by_attack(body.object) || body.gates.animation_prevents_movement) continue;
        auto gates = body.gates;
        gates.animation_prevents_movement = true;
        if (land->movement.set_gates(body.object, gates)) held_members.push_back(body.object);
    }
    // LR13-26: a hovering walker rises before its first step and comes down for passengers, standing still for both.
    if (land->hovers) {
        const auto members = land->movement.members();
        land->hover_holds.assign(members.size(), 0);
        struct {
            session_detail::LandSession& land;
            std::vector<LiveUnit>& units;
        } context{*land, live};
        const auto served = land_phase(executor, "land-hover", tick_partition_count, [&context](const std::size_t partition) {
            auto& field = context.land;
            const auto bodies = field.movement.members();
            const auto range = partition_range(partition, bodies.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto* unit = session_detail::land_live_unit(context.units, bodies[i].object);
                const auto found = unit ? field.member_clearance.find(unit->state.type_id) : field.member_clearance.end();
                if (found == field.member_clearance.end() || found->second.flying || found->second.height <= Fixed{}) continue;
                field.hover_holds[i] = field.movement.service_hover(i, found->second.height,
                    Fixed::from_raw(Fixed::scale / logical_frames_per_second)) ? 1 : 0;
            }
        });
        if (!served) return core::Result<TacticalTick>::failure(served.error());
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (!land->hover_holds[i] || members[i].gates.animation_prevents_movement) continue;
            auto gates = members[i].gates;
            gates.animation_prevents_movement = true;
            const auto id = members[i].object;
            if (land->movement.set_gates(id, gates)) held_members.push_back(id);
        }
    }
    // WLPA-57 (#6062): each squad's side for the contact rules, from its owner and the immutable player table (WHZ-51).
    {
        const auto squads = land->movement.squads();
        land->contact_sides.assign(squads.size(), -1);
        land->contact_team_gaps.assign(squads.size(), Fixed{});
        land->contact_team_intervals.assign(squads.size(), Fixed{});
        for (std::size_t i = 0; i < squads.size(); ++i) {
            if (squads[i].has_formation && !squads[i].generic_team) {
                const auto root = land->bindings.find(squads[i].object);
                const auto company = root == land->bindings.end() ? land->content.companies.end()
                    : std::find_if(land->content.companies.begin(), land->content.companies.end(),
                        [&](const auto& item) { return item.type == root->second.first; });
                if (company != land->content.companies.end())
                    land->contact_team_intervals[i] = company->company.team_prediction_interval.value_or(Fixed{});
                if (company != land->content.companies.end()
                    && !math::try_multiply(company->company.team_formation_spacing.value_or(Fixed{}),
                        Fixed::from_raw(land_formation_spacing_scale * Fixed::scale), land->contact_team_gaps[i]))
                    land->contact_team_gaps[i] = Fixed{};
            }
            const auto unit = std::lower_bound(live.begin(), live.end(), squads[i].object,
                [](const auto& row, EntityId key) { return row.state.entity_id < key; });
            if (unit == live.end() || unit->state.entity_id != squads[i].object) continue;
            const auto player = std::lower_bound(snapshot_players.begin(), snapshot_players.end(), unit->state.owner,
                [](const SnapshotPlayer& row, PlayerId value) { return row.player_id < value; });
            if (player != snapshot_players.end() && player->player_id == unit->state.owner && !player->neutral)
                land->contact_sides[i] = static_cast<std::int64_t>(player->team_id);
        }
    }
    {
        const auto members = land->movement.members();
        // LC-110: the owner's faction decides, whatever the type's own affiliation.
        std::vector<PlayerId> runners;
        for (const auto& player : setup.players)
            if (std::binary_search(combat.land_scattering_factions.begin(), combat.land_scattering_factions.end(), player.faction_id))
                runners.push_back(player.player_id);
        std::sort(runners.begin(), runners.end());
        std::vector<LandMovement::CrushPolicy> policy(members.size());
        land->push_predictions.assign(members.size(), land->content.push_prediction);
        for (std::size_t i = 0; i < members.size(); ++i) {
            const auto* unit = session_detail::land_live_unit(live, members[i].object);
            const auto& squad = land->movement.squads()[members[i].squad];
            auto interval = land->contact_team_intervals[members[i].squad];
            if (unit && (!squad.has_formation || squad.generic_team)) {
                const auto found = land->content.prediction_intervals.find(unit->state.type_id);
                if (found != land->content.prediction_intervals.end()) interval = found->second;
            }
            auto& prediction = land->push_predictions[i];
            prediction.seconds = std::max(prediction.seconds, interval);
            const auto* type = unit ? combat.find_target_type(unit->state.type_id) : nullptr;
            if (!type) continue;
            const bool scatters = std::binary_search(runners.begin(), runners.end(), unit->state.owner);
            policy[i] = {land->contact_sides[members[i].squad], type->squash_damage_type != no_type_index,
                type->supercrusher, type->squashable, type->squashable_by_supercrusher, scatters};
        }
        land->movement.set_crush_policy(std::move(policy));
        land->movement.set_fleeing_speed(land->content.fleeing_speed);
        land->movement.set_crusher_prediction(land->content.crusher_prediction_distance);
    }
    auto moved = [&] {
        core::tick_profile::Scope phase("land-member-proposals");
        struct Spacing final : LandMovement::RowSpacing {
            const std::vector<LiveUnit>& roster;
            const AbilityTable& table;
            Fixed spread;
            Spacing(const std::vector<LiveUnit>& units, const AbilityTable& profiles, Fixed value)
                : roster(units), table(profiles), spread(value) {}
            Fixed factor(EntityId id) const override {
                const auto* unit = session_detail::land_live_unit(roster, id);
                const auto* profile = unit && unit->abilities ? table.find(unit->state.type_id) : nullptr;
                const auto slot = profile ? ability_slot(*profile, AbilityKind::spread_out) : std::nullopt;
                return slot && *slot < unit->abilities->slots.size() && unit->abilities->slots[*slot].active
                    ? spread : Fixed::from_raw(Fixed::scale);
            }
        };
        const Spacing spacing(live, abilities, land->content.spread_out_spacing.value_or(Fixed::from_raw(Fixed::scale)));
        std::vector<std::pair<EntityId, EntityId>> boarding;
        for (const auto& [entrant, entry] : land->garrison_entries)
            if (entry.phase == session_detail::LandGarrisonPhase::moving || entry.phase == session_detail::LandGarrisonPhase::fading)
                boarding.emplace_back(entrant, entry.host);
        land->movement.set_boarding(boarding);
        land->movement.set_airborne(session_detail::land_airborne_squads(*land));
        // The animation gate alone still permits a pivot. Keep a queued
        // pack-up order, but hold both the parent and the physical feet.
        auto left_behind = land->standing_burners();
        for (const auto& effect : land->ongoing_effects) {
            const auto* drop = std::get_if<LandTroopDrop>(&effect);
            if (!drop || tick - drop->started >= LandTroopDrop::finished) continue;
            const auto hold = [&](EntityId id) {
                const auto at = std::lower_bound(left_behind.begin(), left_behind.end(), id);
                if (at == left_behind.end() || *at != id) left_behind.insert(at, id);
            };
            hold(drop->carrier);
            // Earlier groups start recovering their slots while the next
            // three are still on the ropes. Only the current riders wait
            // for the slide (20 samples) and the landing (12 samples).
            if (tick - drop->started < LandTroopDrop::third + 32)
                for (const auto id : drop->riders) if (id) hold(id);
        }
        return land->movement.step(land->occupancy, executor, Fixed::from_ratio(1, logical_frames_per_second).value(), true,
            land->formation_speeds, land->loiter_steps, land->attack_runs,
            land->content.spread_out_spacing ? &spacing : nullptr, land->content.flight_expansion, aim_headings, left_behind,
            &land->content.formation, point_clips);
    }();
    for (const auto id : held_members) {
        const auto members = land->movement.members();
        const auto body = std::lower_bound(members.begin(), members.end(), id,
            [](const auto& member, EntityId key) { return member.object < key; });
        if (body == members.end() || body->object != id) continue;
        auto gates = body->gates;
        gates.animation_prevents_movement = false;
        static_cast<void>(land->movement.set_gates(id, gates));
    }
    if (!moved) return core::Result<TacticalTick>::failure(moved.error());
    // LR1-03/D5: a late contact path may affect the next ordinary invocation, never a second move here.
    auto contacts = [&] {
        core::tick_profile::Scope phase("land-contacts");
        return land->movement.service_contacts(land->occupancy, executor, tick, land->contact_sides,
            land->contact_team_gaps, land->push_predictions);
    }();
    if (!contacts) return core::Result<TacticalTick>::failure(contacts.error());
    {
        core::tick_profile::Scope phase("land-occupancy-commit");
        if (commit_observer) commit_observer("land-occupancy-commit", true);
        auto committed = land->movement.commit_occupancy(land->occupancy, executor);
        if (commit_observer) commit_observer("land-occupancy-commit", false);
        if (!committed) return core::Result<TacticalTick>::failure(committed.error());
    }
    const auto expire_landing = [tick](LiveUnit& unit) {
        if (unit.arrival_vulnerable_until && tick + 1 >= *unit.arrival_vulnerable_until) unit.arrival_vulnerable_until.reset();
    };
    {
        core::tick_profile::Scope phase("land-publication");
        const auto squads = land->movement.squads();
        const auto members = land->movement.members();
        // LR8-08, G-04..07: a flyer that boards stays on the ground until the garrison commit. Exiting passengers are
        // placed by leave_host.
        auto& transferring = land->ground_transfers;
        transferring.clear();
        if (!land->member_clearance.empty()) {
            for (const auto& [entrant, entry] : land->garrison_entries) {
                if (entry.phase == session_detail::LandGarrisonPhase::inside) continue;
                transferring.push_back(entrant);
            }
            std::sort(transferring.begin(), transferring.end());
        }
        const auto grounded = [&](EntityId id) { return std::binary_search(transferring.begin(), transferring.end(), id); };
        // LC-60: a bomber keeps the pose its run gives it; it is neither a member nor a squad.
        std::vector<EntityId> flying;
        for (const auto& run : land->bombing_runs)
            for (const auto& bomber : run.bombers) if (bomber.object != invalid_entity_id) flying.push_back(bomber.object);
        std::sort(flying.begin(), flying.end());
        std::array<std::uint8_t, tick_partition_count> publication_errors{};
        std::array<std::vector<EntityId>, tick_partition_count> released_moves;
        // LR5-22: the landing vulnerability ends before this frame's combat.
        const auto published = executor.execute_phase("land-publication", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, live.size());
            for (auto i = range.begin; i < range.end; ++i) {
                expire_landing(live[i]);
                auto& state = live[i].state;
                // Static roots keep their authored pose and skip both movement lookups.
                if (land->static_roots.contains(state.entity_id)
                    || std::binary_search(flying.begin(), flying.end(), state.entity_id)) continue;
                const auto member = std::lower_bound(members.begin(), members.end(), state.entity_id,
                    [](const auto& row, EntityId id) { return row.object < id; });
                Vec2 position;
                Fixed facing;
                const bool body = member != members.end() && member->object == state.entity_id;
                if (body) {
                    position = member->position; facing = member->hull_facing();
                    // Visit once per committed member, even with a dropped movement
                    // order. Frame zero belongs to the switch tick.
                    if (member->state >= LandWalkState::deploying && land->movement.builder_locked(member->squad)) {
                        const bool entering = member->state != LandWalkState::undeploying;
                        if (const auto* clip = land->content.deployment_clip(state.type_id, entering)) {
                            auto start = state.order.issued_tick;
                            if (entering && land->content.combat_deployment(state.type_id)) {
                                const auto* profile = abilities.find(state.type_id);
                                const auto slot = profile ? ability_slot(*profile, AbilityKind::deploy) : std::nullopt;
                                if (!slot || !live[i].abilities || *slot >= live[i].abilities->slots.size()) {
                                    publication_errors[partition] = 1;
                                    continue;
                                }
                                start = live[i].abilities->slots[*slot].started_tick;
                            }
                            land->movement.advance_builder(static_cast<std::size_t>(member - members.begin()),
                                start == tick, clip->almost_finished_ticks, clip->held_ticks);
                            if (!entering && member->state == LandWalkState::stopped && state.order.kind == OrderKind::move)
                                released_moves[partition].push_back(squads[member->squad].object);
                        }
                    }
                } else {
                    const auto squad = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == state.entity_id; });
                    if (squad == squads.end()) {
                        publication_errors[partition] = 1; continue;
                    }
                    position = squad->position; facing = squad->facing;
                }
                Fixed degrees;
                if (!math::try_multiply(facing, Fixed::from_raw(360 * Fixed::scale), degrees)) {
                    publication_errors[partition] = 1; continue;
                }
                const auto rotation = yaw_rotation(degrees);
                if (!rotation) { publication_errors[partition] = 1; continue; }
                const auto previous = state.position;
                const auto orientation = state.rotation;
                state.position = {position.x, position.y, land->occupancy.terrain().height_at(position.x, position.y).value_or(Fixed{})};
                state.rotation = rotation.value();
                if (!body || land->member_clearance.empty()) continue;
                const auto index = static_cast<std::size_t>(member - members.begin());
                const auto& group = squads[member->squad];
                const bool recovering = group.order == LandMoveOrder::reached || group.order == LandMoveOrder::dropped;
                const auto waypoint = recovering && member->terrain_target != Vec2{} ? member->terrain_target
                    : !group.path.nodes.empty() ? group.path.nodes.back() : group.position;
                math::Vec3 destination{waypoint.x, waypoint.y, {}};
                if (recovering && index < land->attack_runs.size() && land->attack_runs[index]) {
                    const auto& run = *land->attack_runs[index];
                    destination = run.destination;
                    if (run.leg == LandStrafeLeg::inbound) {
                        destination.x = run.target_centre.x;
                        destination.y = run.target_centre.y;
                    }
                }
                if (!land->pose_member(state, *member, grounded(state.entity_id) || grounded(group.object),
                        group.order != LandMoveOrder::idle ? &previous : nullptr, &orientation, &destination)) {
                    publication_errors[partition] = 1; continue;
                }
            }
        });
        if (!published) return core::Result<TacticalTick>::failure(published.error());
        if (std::any_of(publication_errors.begin(), publication_errors.end(), [](auto error) { return error != 0; }))
            return core::Result<TacticalTick>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
                "land publication has an invalid pose or deployment slot"));
        // Start once on release, including a zero-length exit. Path slices run next tick.
        for (const auto& released : released_moves) for (const auto id : released) {
            auto& request = land->requests.at(id);
            if (place_move(request, false, false))
                land->searches.emplace(id, LandPathService::begin(land->occupancy, land->arena, request));
        }
    }
    std::vector<Event> events = std::move(command_events);
    std::vector<CombatEvent> combat_events;
    const auto pose_revision = land->occupancy.revision();
    // G-04..G-07: the named garrison service seam, after the movement and occupancy commit and before combat.
    std::vector<EntityId> unloaded;
    if (auto garrisoned = land_garrison_service(live, executor, unloaded); !garrisoned)
        return core::Result<TacticalTick>::failure(garrisoned.error());
    // The timer of a unit inside a garrison runs on; it was not in the pass above.
    for (const auto id : unloaded) if (auto* unit = session_detail::land_live_unit(live, id)) expire_landing(*unit);
    // WLAB-09 (#3238): the abilities whose time limit is up end before combat reads their multipliers.
    land_control_service(live, object_commands);
    land_complete_hacks(live);
    std::vector<EntityId> flares;
    land_ability_service(live, flares);
    if (const auto players = console_switch_players(prior.instant_recharge, tick); !players.empty())
        if (auto ended = land_instant_recharge(live, players, executor); !ended) return core::Result<TacticalTick>::failure(ended.error());
    if (auto cast = land_attack_service(live, executor, aim_headings, prior.cease_fire); !cast)
        return core::Result<TacticalTick>::failure(cast.error());
    land_charge_service(live, object_commands, pending_ability_projectiles);
    // WLAB-08: the Force-disabling carriers scan after the movement commit; the window is read by the next tick's commands.
    land_force_disable_service(live);
    // WLAB-71 (#3239): the permanent weapon swap holds its index before combat reads it.
    land_weapon_swap_service(live);
    // WLAB-16 (#7084): the jet-pack flights take the published pose of their units before combat reads it.
    land_jump_service(live);
    // LBS-02: shield state is set from the committed owners and hulls before combat and the bombing checks read it.
    if (auto shielded = land_base_shield_service(live, executor); !shielded)
        return core::Result<TacticalTick>::failure(shielded.error());
    // LBS-07: the units on a dome's edge, from the shield states just set, before combat reads their factors.
    land_shield_crossing_service(live);
    Tick phases(session, this, executor, prior);
    // WLAB-33: use the same journal as explicit damage so death removes the
    // movement member and its empty command wrapper in the ordinary commit.
    for (const auto& entry : land->ongoing_effects) {
        const auto* theft = std::get_if<session_detail::LandVehicleTheft>(&entry);
        if (!theft) continue;
        auto* host = session_detail::land_live_unit(live, theft->vehicle);
        const auto* host_profile = host && host->abilities ? abilities.find(host->state.type_id) : nullptr;
        const auto eject = host_profile ? ability_slot(*host_profile, AbilityKind::eject_vehicle_thief) : std::nullopt;
        if (!eject || !host->abilities->slots[*eject].active) continue;
        // WLAB-33 is one hit per switch. Consume it before combat, even if the
        // host blocks the damage. A survivor keeps the passenger until death
        // and can take another explicit ejection after the ordinary lockout.
        auto& slot = host->abilities->slots[*eject];
        const auto& ability = host_profile->abilities[*eject];
        static_cast<void>(deactivate_ability(ability, slot, tick, AbilityEndCause::spent));
        slot.ready_tick = tick + land_recharge(live, *host, ability);
        PlayerCommand damage;
        damage.key = {tick, host->state.owner, 0};
        damage.units = {theft->vehicle};
        damage.payload = DamagePayload{Fixed::from_raw(1000000LL * Fixed::scale)};
        object_commands.push_back(std::move(damage));
    }
    if (auto counted = phases.land_victory_census(live); !counted)
        return core::Result<TacticalTick>::failure(counted.error());
    phases.land_track_owner_changes();
    if (auto fought = phases.land_combat(live, starts, object_commands, unloaded, events, combat_events, flares); !fought)
        return core::Result<TacticalTick>::failure(fought.error());
    // RCC-016: the console hears why a unit it named was not killed.
    for (const auto& entry : object_commands) {
        const auto* order = std::get_if<PlayerCommand>(&entry);
        if (!order || !order->debug) continue;
        for (const auto& event : events)
            if (event.kind == EventKind::order_rejected && event.order == OrderKind::damage
                && event.player == order->key.player_id && event.sequence == order->key.sequence)
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    land_console_refusal_prefix(order->key.player_id) + "unit " + std::to_string(event.unit) + ": "
                        + std::string(to_string(event.order)) + " rejected (" + std::string(to_string(event.reason)) + ")",
                    {}, core::Severity::warning));
    }
    land_control_after_combat(live);
    // WSH-01/06: pulse against the settled health and roster, including deaths and
    // garrison exits. The shared negative pulse path runs with ordinary impacts.
    if (auto healed = service_healing(live, arrivals, tick, executor, combat_events); !healed)
        return core::Result<TacticalTick>::failure(healed.error());
    const auto force_sight_players = land_channel_service(live);
    // LC-60, LC-66: the bombing runs and then the bombardment run after the frame's combat, before the economy (the original's
    // frame order); their shots start flight on the next service, like the ability projectiles.
    std::vector<std::pair<PlayerId, LandStrikeKind>> spent_strikes;
    if (auto struck = land_strike_service(live, pending_ability_projectiles, spent_strikes); !struck)
        return core::Result<TacticalTick>::failure(struck.error());
    // The newly ordered projectiles start flight on the next service. The reveal
    // circle can mark this tick even for a projectile with a zero lifetime.
    if (!pending_ability_projectiles.empty()) {
        std::vector<Projectile> rows;
        rows.reserve(projectiles.size() + pending_ability_projectiles.size());
        rows.assign(projectiles.begin(), projectiles.end());
        const auto boundary = static_cast<std::ptrdiff_t>(rows.size());
        rows.insert(rows.end(), std::make_move_iterator(pending_ability_projectiles.begin()),
            std::make_move_iterator(pending_ability_projectiles.end()));
        std::inplace_merge(rows.begin(), rows.begin() + boundary, rows.end(),
            [](const auto& a, const auto& b) { return a.id < b.id; });
        projectiles = std::move(rows);
    }
    if (auto served = service_weaken(live, tick, executor); !served)
        return core::Result<TacticalTick>::failure(served.error());
    const auto held_speed = [&] {
        if (!bonus_categories.empty()) for (const auto& account : ledgers) for (const auto& held : account.completed) {
            const auto* upgrade = economy.upgrade(held.type);
            if (upgrade && std::any_of(upgrade->bonuses.begin(), upgrade->bonuses.end(),
                    [](const auto& bonus) { return bonus.percentages[5] != Fixed{}; })) return true;
        }
        return false;
    };
    const bool previously_held = held_speed();
    if (auto serviced = phases.land_economy(live, economy_commands, unloaded, events, diagnostics); !serviced)
        return core::Result<TacticalTick>::failure(serviced.error());
    land_strike_spend(spent_strikes);
    // Both scripted transfers in combat and pad captures in economy follow the entrant poll.
    if (!land->garrison_entries.empty()) {
        for (const auto& event : events)
            if (event.kind == EventKind::object_owner_changed || event.kind == EventKind::pad_captured)
                session_detail::land_garrison_owner_changed(*land, live, event.unit, event.player, snapshot_players, combat, tick);
    }
    if (departure) phases.land_stage_quit(departure->first, departure->second);
    if (auto garrisons = phases.land_free_garrisons(live); !garrisons)
        return core::Result<TacticalTick>::failure(garrisons.error());
    if (auto landed = phases.land_reinforcements(live, events, diagnostics); !landed)
        return core::Result<TacticalTick>::failure(landed.error());
    auto duel_wins = session_detail::land_duel_wins(*land, live, events);
    session_detail::release_lost_duels(*land, live);
    // Economy can sell a converted child or destroy its linked pad after combat.
    // Prune against the final roster, including residents hidden in a garrison.
    std::erase_if(land->ongoing_effects, [&](const auto& effect) {
        const auto* transfer = std::get_if<session_detail::LandConversion>(&effect);
        return transfer && !session_detail::land_live_unit(live, transfer->object) && !land->garrison_hiding(transfer->object);
    });
    const bool live_command_sources = std::any_of(economy.command_bonuses.begin(), economy.command_bonuses.end(),
        [](const auto& source) { return !source.battlefield || !source.enabled_players.empty(); });
    const bool command_refresh = live_command_sources
        && (next_id != first_new || live.size() != handles.size() || !unloaded.empty()
            || std::any_of(events.begin(), events.end(), [](const auto& event) {
                return event.kind == EventKind::unit_destroyed || event.kind == EventKind::object_owner_changed
                    || event.kind == EventKind::pad_captured;
            }));
    if (command_refresh) {
        auto returned = unloaded;
        std::sort(returned.begin(), returned.end());
        auto ledger = update_command_ledger(live, first_new, executor, nullptr, returned);
        if (!ledger) return core::Result<TacticalTick>::failure(ledger.error());
        const auto applied = apply_command_bonuses(live, ledger.value(), ledgers, 0, executor);
        if (!applied) return core::Result<TacticalTick>::failure(applied.error());
        command_ledger = std::move(ledger).value();
    }
    // A casualty or a freed pad can open a slope sample arm after publication. Restore checks
    // stationary deployments against the final grid. Refresh only the transform, never the clip.
    if (pose_revision != land->occupancy.revision() && !land->member_clearance.empty()) {
        struct {
            std::vector<LiveUnit>& units;
            std::array<bool, tick_partition_count> invalid{};
        } context{live, {}};
        const auto refreshed = land_phase(executor, "land-deployment-poses", tick_partition_count, [&](std::size_t partition) {
            const auto members = land->movement.members();
            const auto range = partition_range(partition, members.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto& member = members[i];
                if (member.state < LandWalkState::deploying) continue;
                auto* body = session_detail::land_live_unit(context.units, member.object);
                if (!body || !land->pose_deployment(body->state, member)) {
                    context.invalid[partition] = true;
                    break;
                }
            }
        });
        if (!refreshed) return core::Result<TacticalTick>::failure(refreshed.error());
        if (std::any_of(context.invalid.begin(), context.invalid.end(), [](bool error) { return error; }))
            return core::Result<TacticalTick>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
                "invalid land deployment pose after occupancy change"));
    }
    // WPR-51: read the final roster after completion, withdrawal, garrison exits and same-frame deployments.
    // Publish before the save boundary and the next order's splice/turn checks. No path or animation is restarted.
    const bool rush_ended = rushing && rushing != static_cast<std::size_t>(std::count_if(
        land->ongoing_effects.begin(), land->ongoing_effects.end(), [](const auto& effect) {
            const auto* area = std::get_if<session_detail::LandAreaAttack>(&effect);
            return area && area->kind == AbilityKind::berserker;
        }));
    const bool fires_changed = fires != land->burning_alone(); // also when a squadmate's death leaves one alone
    if (rush_ended || fires_changed || previously_held || held_speed() || (command_refresh && has_land_command_speed(economy))) {
        if (auto speed = refresh_land_bonus_speed(live, executor); !speed)
            return core::Result<TacticalTick>::failure(speed.error());
    }
    phases.judge_lost_structures(live); // PU-06: what fell after the economy counts from the next frame on
    phases.land_commit_victory(events);
    if (fog) {
        // LC-87: the shared fog service on the tick's final positions: the grids due this tick are serviced, then
        // each revealer releases and re-marks its circle. Row work is partitioned; the commit is the assignment below.
        core::tick_profile::Scope fog_phase("land-fog");
        std::vector<UnitState> states;
        states.reserve(live.size());
        DisabledReveals disabled; // TL-29
        for (const auto& unit : live) {
            states.push_back(unit.state);
            disabled.add(unit);
        }
        disabled.close(arrivals);
        if (!std::is_sorted(states.begin(), states.end(), [](const UnitState& a, const UnitState& b) { return a.entity_id < b.entity_id; }))
            std::sort(states.begin(), states.end(), [](const UnitState& a, const UnitState& b) { return a.entity_id < b.entity_id; });
        auto sensing = SensorField::build_for_tick(setup.players, states, sensors, disabled.ids, command_ledger.reveal_multipliers, {}, true,
            weather_sight(live));
        if (!sensing) return core::Result<TacticalTick>::failure(sensing.error());
        // LC-91 (V-19): each shot of a revealing unit shows its shooter to the owner of the unit it fired at, read
        // from the combat view like the space service, so a shot whose shooter or target died in the same tick
        // still flashes.
        std::vector<FogFlash> flashes;
        for (const auto player : force_sight_players) flashes.push_back(FogFlash{player, {}, {}, true});
        if (auto shown = phases.land_fire_flashes(sensing.value(), combat_events, flashes); !shown)
            return core::Result<TacticalTick>::failure(shown.error());
        auto next = *fog;
        for (const auto& change : pending_reveals) {
            if (auto revealed = next.apply_reveal(change, executor); !revealed)
                return core::Result<TacticalTick>::failure(revealed.error());
        }
        std::array<PlayerId, max_players> forced{};
        std::size_t forced_count{};
        std::optional<std::array<Fixed, max_players>> next_multipliers;
        if (command_refresh && tracks_player_reveal()) {
            next_multipliers = fog_multipliers(command_ledger);
            for (std::size_t i = 0; i < setup.players.size(); ++i)
                if ((*next_multipliers)[i] != last_fog_multipliers[i]) forced[forced_count++] = setup.players[i].player_id;
        }
        if (weather_changed) { // WLEN-12: every revealer reads its range again
            forced_count = 0;
            for (const auto& player : setup.players) forced[forced_count++] = player.player_id;
        }
        auto fog_sources = revealers(sensing.value(), states, disabled.held);
        if (auto appended = append_ability_revealers(fog_sources, executor); !appended)
            return core::Result<TacticalTick>::failure(appended.error());
        if (auto advanced = next.advance(tick, true, fog_sources, executor, flashes,
                std::span(forced.data(), forced_count)); !advanced)
            return core::Result<TacticalTick>::failure(advanced.error());
        fog = std::move(next);
        if (next_multipliers) last_fog_multipliers = *next_multipliers;
    }
    {
        // WLAB-85: a hold can end in an order, in its service or with its caster, so the tick's two ends are compared.
        const auto held = land->lifts();
        const auto changed = [&](const auto& from, const auto& other, const LandAbilityCue::Moment moment) {
            for (const auto& lift : from) {
                if (std::ranges::binary_search(other, lift.key(), {}, &session_detail::LandSession::Lift::key)) continue;
                const auto* object = session_detail::land_live_unit(live, lift.object);
                if (object && object->durability && object->durability->hull.raw() > 0)
                    land->cues.push_back({tick, moment, lift.kind, lift.holder, lift.caster, lift.object, {},
                        object->state.type_id, object->state.owner, object->state.position, 0});
            }
        };
        changed(held, held_before, LandAbilityCue::Moment::lifted);
        changed(held_before, held, LandAbilityCue::Moment::released);
    }
    {
        core::tick_profile::Scope rebuild_phase("land-rebuild");
        // LC-57: sales and linked removals postdate combat. Checkpoint only the
        // clocks of the final roster, including on ticks that skipped combat.
        std::erase_if(land->combat_state.weapon_clocks, [&](const auto& row) {
            return !session_detail::land_live_unit(live, row.first);
        });
        rebuild(live, false);
    }
    note_debug_results(tick, events); // DC-7 #8374: the cheat announcements follow the tick's own result
    beacons = std::move(staged_beacons);
    ++completed_tick;
    {
        core::tick_profile::Scope publish_phase("land-publish-staged");
        publish_staged(live, std::move(events), std::move(combat_events));
    }
    TacticalTick result;
    result.completed_tick = completed_tick; result.snapshot = current_snapshot; result.diagnostics = std::move(diagnostics);
    result.damage_changes = phases.take_damage_changes();
    result.land_notices = phases.take_land_notices();
    result.duel_wins = std::move(duel_wins);
    if (hash_policy == StateHashPolicy::on_demand) return core::Result<TacticalTick>::success(std::move(result));
    auto bytes = [&] {
        core::tick_profile::Scope phase("land-canonical-state");
        return std::make_shared<const std::vector<std::uint8_t>>(canonical_bytes(executor));
    }();
    if (state_bytes_kept) result.state_bytes = bytes;
    core::tick_profile::Scope hash_phase("land-state-hash");
    if (hasher) result.state_hash = hasher->hash(std::move(bytes));
    else { result.state_sha256 = sim::sha256_hex(*bytes); result.state_hash = StateHash(result.state_sha256); }
    return core::Result<TacticalTick>::success(std::move(result));
}

namespace {
// LC-80, LR5-12: squad centres form a block whose cell is this many squad half extents.
constexpr auto land_preview_squad_pitch = Fixed::from_raw(5 * Fixed::scale / 2);
constexpr auto land_unload_squad_pitch = Fixed::from_raw(3 * Fixed::scale);

core::Result<std::vector<LandSpawnSlot>> land_placement_slots(const LandCompanyBinding& binding,
    const Vec2 origin, const Fixed yaw_degrees, const LandCompanyPlacement placement, const LandSlotUse use) {
    using Slots = core::Result<std::vector<LandSpawnSlot>>;
    const auto& company = binding.company;
    if (binding.members.size() != company.members.size())
        return Slots::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "land company member count mismatch"));
    const auto turns = math::divide(yaw_degrees, Fixed::from_raw(360 * Fixed::scale));
    if (!turns) return Slots::failure(turns.error());
    const auto direction = math::sin_cos_turn(turns.value());
    std::vector<LandSpawnSlot> slots;
    const bool container_layout = uses_container_layout(company);
    // LR5-12: complete geometry supplies one footprint for the company's rollout.
    // Bindings without that geometry keep their previous spacing-only fallback.
    if (placement == LandCompanyPlacement::rollout && !binding.members.empty()
        && binding.members.front().hard_x > Fixed{} && binding.members.front().hard_y > Fixed{}) {
        for (const auto& member : binding.members) {
            Fixed checked;
            if (!math::try_multiply(member.formation_spacing.value_or(binding.formation_spacing),
                    Fixed::from_raw(land_formation_spacing_scale * Fixed::scale), checked))
                return Slots::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "land member gap overflow"));
        }
        const auto& first = binding.members.front();
        Fixed gap;
        if (!math::try_multiply(first.formation_spacing.value_or(binding.formation_spacing),
                Fixed::from_raw(land_formation_spacing_scale * Fixed::scale), gap))
            return Slots::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "land rollout spacing overflow"));
        const auto count = company.members.size();
        const auto team_size = company.members.front().create_team
            ? static_cast<std::size_t>(company.max_squad_size.value_or(static_cast<std::uint32_t>(count))) : 0U;
        const auto local = land_rollout_layout({1, {}, {}, first.hard_x, first.hard_y, gap}, count, team_size, container_layout,
            use == LandSlotUse::preview ? land_preview_squad_pitch : land_unload_squad_pitch);
        if (!local) return Slots::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "invalid land rollout layout"));
        slots.resize(count);
        const auto world = [&](const Vec2 at, Vec2& result) {
            Fixed xx, xy, yx, yy, dx, dy;
            return math::try_multiply(at.x, direction.cosine, xx) && math::try_multiply(at.x, direction.sine, xy)
                && math::try_multiply(at.y, direction.sine, yx) && math::try_multiply(at.y, direction.cosine, yy)
                && math::try_subtract(xx, yx, dx) && math::try_add(xy, yy, dy)
                && math::try_add(origin.x, dx, result.x) && math::try_add(origin.y, dy, result.y);
        };
        for (std::size_t i = 0; i < count; ++i) {
            const auto& planned = (*local)[i];
            auto& slot = slots[i];
            slot.local = planned.local;
            if (planned.unturned != planned.local) slot.unturned = planned.unturned;
            slot.bearing = planned.bearing;
            Vec2 centre;
            if (!world(planned.local, slot.position) || !world(planned.centre, centre))
                return Slots::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "land rollout position overflow"));
            slot.centre = centre;
        }
    } else if (container_layout) {
        auto layout = land_container_layout(binding, origin, direction);
        if (!layout) return Slots::failure(layout.error());
        slots = std::move(layout.value().spawn_at);
    } else {
        return land_row_slots(binding, origin, direction);
    }
    return Slots::success(std::move(slots));
}

} // namespace

core::Result<std::vector<LandSpawnSlot>> land_company_placement_slots(const LandCompanyBinding& binding,
    const Vec2 origin, const Fixed yaw_degrees, const LandSlotUse use) {
    return land_placement_slots(binding, origin, yaw_degrees, LandCompanyPlacement::rollout, use);
}

namespace {
// A body's hard box, its X half extent along the heading. Content without a complete box (ours) uses the radius.
session_detail::LandBox land_hard_box(const Vec2 centre, const Fixed heading, const Fixed hard_x, const Fixed hard_y, const Fixed radius) {
    const auto direction = math::sin_cos_turn(heading);
    const bool complete = hard_x > Fixed{} && hard_y > Fixed{};
    return {centre, direction.cosine, direction.sine, complete ? hard_x : radius, complete ? hard_y : radius};
}

// LC-43: does the box meet a placed object the mask does not admit? Objects count through the cells they occupy (LR-BOX);
// the ground itself is no reason to refuse. An overflow counts as blocked.
bool land_box_meets_object(const LandOccupancy& grid, const session_detail::LandBox& box, const std::uint32_t mask) {
    const auto& terrain = grid.terrain();
    const auto spacing = terrain.spacing();
    const auto half = Fixed::from_raw(spacing.raw() / 2);
    Fixed reach;
    if (!math::try_add(box.half_x, box.half_y, reach)) return true; // no corner lies farther out along an axis
    const auto column = land_cell_of(box.centre.x, spacing, terrain.width()), row = land_cell_of(box.centre.y, spacing, terrain.height());
    if (!column || !row) return true;
    const auto around = land_footprint(reach, spacing);
    const auto range = [&](const std::uint32_t cell, const std::uint32_t count) {
        return std::pair{std::max<std::int64_t>(std::int64_t{cell} + around.low, 0),
            std::min<std::int64_t>(std::int64_t{cell} + around.high, std::int64_t{count} - 1)};
    };
    const auto [low_x, high_x] = range(*column, terrain.width());
    const auto [low_y, high_y] = range(*row, terrain.height());
    if (grid.admits_footprint(static_cast<std::uint32_t>(low_x), static_cast<std::uint32_t>(low_y),
            static_cast<std::uint32_t>(high_x), static_cast<std::uint32_t>(high_y), mask)) return false;
    for (const auto& object : grid.occupations()) {
        for (const auto& [bits, cells] : {std::pair{object.primary_passability, &object.primary_cells},
                 std::pair{object.secondary_passability, &object.secondary_cells}}) {
            if ((bits & mask) == bits) continue;
            for (const auto cell : *cells) {
                const auto x = cell % terrain.width(), y = cell / terrain.width();
                if (x < low_x || x > high_x || y < low_y || y > high_y) continue;
                const session_detail::LandBox square{{land_cell_centre(x, spacing), land_cell_centre(y, spacing)},
                    Fixed::from_raw(Fixed::scale), {}, half, half};
                if (session_detail::land_boxes_overlap(box, square).value_or(true)) return true;
            }
        }
    }
    return false;
}
} // namespace

// LC-42..45: whole-company landing admission. Every member of the company, laid out at the point with the owner's
// reinforcement facing, must have a free slot. Transport unloads later place one group at a time (LR5-11).
core::Result<bool> TacticalSession::Impl::land_company_admission(const LandCompanyBinding& binding, const PlayerId player,
    const math::Vec3& point, const Fixed yaw_degrees, const UnitStage& staged, const LandCompanyPlacement placement) const {
    using Admitted = core::Result<bool>;
    const auto& rules = land->content.reinforcement;
    const auto& company = binding.company;
    const Vec2 origin{point.x, point.y};
    const auto& terrain = land->occupancy.terrain();
    const auto layout = land_placement_slots(binding, origin, yaw_degrees, placement, LandSlotUse::preview);
    if (!layout) return Admitted::failure(layout.error());
    const auto facing = math::divide(yaw_degrees, Fixed::from_raw(360 * Fixed::scale));
    if (!facing) return Admitted::failure(facing.error());
    const auto& slots = layout.value();
    LandSpawnFilter filter;
    const auto* issuer = player_of(player);
    const auto issuer_index = issuer != nullptr ? static_cast<std::size_t>(issuer - setup.players.data()) : std::size_t{0};
    // RCC-031a: a console (direct) spawn takes the first free spot of the creation search per body and has no fog test.
    const bool direct = placement == LandCompanyPlacement::direct;
    filter.nearest_free = direct;
    if (direct && !session_detail::land_block_movers(*land, filter)) return Admitted::success(false);
    std::vector<session_detail::LandBox> standing;
    if (!direct) for (const auto& member : land->movement.members())
        standing.push_back(land_hard_box(member.position, member.hull_facing(), member.hard_x, member.hard_y, member.profile.radius));
    std::vector<math::Vec3> positions;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto& content = binding.members[i];
        if (!content.type) continue;
        const auto mask = terrain.movement_mask(company.members[i].movement_class);
        if (!mask) return Admitted::success(false);
        auto at = slots[i].position;
        if (direct) {
            if (!land_slot_fits(binding, slots, i)) return Admitted::success(false);
            filter.radius = content.locomotion.radius;
            LandPlacementQuery query;
            query.mask = *mask; query.from = origin; query.desired = at;
            query.filter = &filter;
            if (!land_console_query(content, land->content.clear_bit, facing.value(), filter, query)) return Admitted::success(false);
            const auto found = land_find_open_position(land->occupancy, query);
            if (found.status == LandPlacementStatus::none) return Admitted::success(false);
            if (!land_block_box(content, found.position, facing.value(),
                    found.position == query.desired ? filter.peer_boxes : filter.boxes)) return Admitted::success(false);
            at = found.position;
        } else {
            // LC-43: the original refuses a slot for an object whose hard box meets the member's. Impassable ground, the
            // soft radius and the company's own members refuse nothing. The slot must lie on the playable map (ours).
            if (!land_cell_of(at.x, terrain.spacing(), terrain.width()) || !land_cell_of(at.y, terrain.spacing(), terrain.height())
                || !terrain.playable_centre(at.x, at.y).value_or(true)) return Admitted::success(false);
            // The member's box points from the drop point to its slot, not along the reinforcement facing.
            Fixed heading;
            if (at != origin) {
                Vec2 out;
                if (!math::try_subtract(at.x, origin.x, out.x) || !math::try_subtract(at.y, origin.y, out.y)) return Admitted::success(false);
                const auto angle = math::atan2_turn(out.y, out.x);
                if (!angle) return Admitted::failure(angle.error());
                heading = angle.value();
            }
            const auto box = land_hard_box(at, heading, content.hard_x, content.hard_y, content.locomotion.radius);
            if (std::any_of(standing.begin(), standing.end(), [&](const auto& body) {
                    return session_detail::land_boxes_overlap(box, body).value_or(true); })
                || land_box_meets_object(land->occupancy, box, *mask)) return Admitted::success(false);
        }
        positions.push_back({at.x, at.y, terrain.height_at(at.x, at.y).value_or(Fixed{})});
        // LC-43: permitted fog at the slot's own position.
        if (!direct && fog && issuer != nullptr && !fog->revealed(issuer_index, positions.back())) return Admitted::success(false);
    }
    if (placement == LandCompanyPlacement::direct) return Admitted::success(!positions.empty());
    // LC-44: with Use_Reinforcement_Points every member begins disabled and an allied live point within its radius
    // (inclusive) enables it; without, every member begins enabled.
    std::vector<std::uint8_t> enabled(positions.size(), rules.use_points ? 0 : 1);
    for (const auto& [id, unit] : staged) {
        static_cast<void>(id);
        if (unit.durability && unit.durability->hull.raw() <= 0) continue;
        const auto* enabling = rules.point(unit.state.type_id);
        if (rules.use_points && enabling != nullptr && enabling->enabling_radius.raw() > 0 && allied(unit.state.owner, player)) {
            for (std::size_t m = 0; m < positions.size(); ++m)
                if (within_range(unit.state.position, positions[m], enabling->enabling_radius, RangeMetric::planar)) enabled[m] = 1;
        }
        // LC-45: an enemy prevention radius refuses a member strictly inside it. An energy-pool object prevents only with a
        // powered base; land has no base-power model, so the base counts as powered (deviation LR-POWER).
        const auto* prevention = rules.prevention(unit.state.type_id);
        if (prevention != nullptr && prevention->radius.raw() > 0 && !allied(unit.state.owner, player)) {
            for (const auto& position : positions)
                if (strictly_within_range(unit.state.position, position, prevention->radius, RangeMetric::planar))
                    return Admitted::success(false);
        }
    }
    // A company with no member to place is not admitted (nothing would land).
    return Admitted::success(!enabled.empty() && std::all_of(enabled.begin(), enabled.end(), [](const std::uint8_t bit) { return bit != 0; }));
}

std::vector<LandTroopDrop> TacticalSession::land_troop_drops() const {
    std::vector<LandTroopDrop> result;
    if (impl_->land) for (const auto& effect : impl_->land->ongoing_effects)
        if (const auto* drop = std::get_if<LandTroopDrop>(&effect)) result.push_back(*drop);
    return result;
}

std::vector<TacticalSession::LandLandingView> TacticalSession::land_landings() const {
    std::vector<LandLandingView> result;
    if (!impl_->land) return result;
    result.reserve(impl_->land->landings.size());
    const auto& terrain = *impl_->land->occupancy.terrain_handle();
    for (const auto& landing : impl_->land->landings) {
        const auto& companies = impl_->land->content.companies;
        const auto found = std::find_if(companies.begin(), companies.end(),
            [&](const LandCompanyBinding& row) { return row.type == landing.company; });
        const auto* binding = found != companies.end() ? &*found : nullptr;
        LandLandingView view;
        view.sequence = landing.sequence; view.owner = landing.owner; view.company = landing.company;
        view.position = landing.position; view.created_frame = landing.created_frame;
        view.phase = landing.phase; view.phase_frame = landing.phase_frame; view.hold_until = landing.hold_until;
        view.groups_done = landing.next_group; view.yaw = landing.yaw; view.deployed = landing.deployed;
        view.phase_length = binding ? session_detail::land_phase_frames(*binding, landing.phase_of()) : 0;
        // LR5-03, LZ-01: terrain plus the company-specific clearance and landing layer.
        view.transport_z = terrain.height_at(landing.position.x, landing.position.y).value_or(math::Fixed{});
        if (binding && !math::try_add(view.transport_z, binding->company.landing.hover_offset, view.transport_z))
            view.transport_z = math::Fixed{};
        result.push_back(std::move(view));
    }
    return result;
}

std::optional<LandDuelPose> TacticalSession::land_duel_pose(EntityId id) const {
    if (!impl_->land) return {};
    const auto* pair = impl_->land->duel(id);
    if (!pair || pair->outcome >= 3) return {};
    const auto& rule = impl_->land->content.duels[pair->rule];
    const auto side = pair->bodies[0] == id || pair->roots[0] == id ? 0U : 1U;
    return LandDuelPose{rule.names[pair->outcome][side], pair->variant, pair->elapsed};
}

const LandMovement* TacticalSession::land_movement() const noexcept { return impl_->land ? &impl_->land->movement : nullptr; }
std::uint32_t TacticalSession::land_light() const noexcept { return impl_->land ? impl_->land->light : 0; }
const LandPathRequest* TacticalSession::land_path_request(const EntityId object) const noexcept {
    if (!impl_->land) return nullptr;
    const auto& land = *impl_->land;
    auto request = land.requests.find(object);
    if (request == land.requests.end()) {
        const auto members = land.movement.members();
        const auto member = std::ranges::lower_bound(members, object, {}, &LandMovingMember::object);
        if (member == members.end() || member->object != object) return nullptr;
        request = land.requests.find(land.movement.squads()[member->squad].object);
    }
    return request == land.requests.end() ? nullptr : &request->second;
}

// WLEN-17 and WLEN-21: the players a held Weatherproof upgrade protects. Its owner alone, whatever the ability says about
// allies (LR12-05): the original writes the owner's list for each of them.
std::vector<PlayerId> TacticalSession::Impl::weatherproof_players(const std::span<const LiveUnit> live) const {
    std::vector<PlayerId> result;
    for (const auto& account : ledgers) for (const auto& held : account.completed) {
        const auto* card = held.script_identity ? nullptr : economy.upgrade(held.type);
        if (!card || !card->weatherproof) continue;
        const auto holder = std::find_if(live.begin(), live.end(), // mid-tick rosters need not be sorted
            [&](const LiveUnit& unit) { return unit.state.entity_id == held.station; });
        if (holder == live.end() || (holder->durability && holder->durability->hull.raw() <= 0) || !allied(account.player, holder->state.owner)) continue;
        result.push_back(account.player);
        break;
    }
    return result;
}
WeatherSight TacticalSession::Impl::weather_sight(const std::span<const LiveUnit> live) const {
    if (!land || land->content.weather_effects.sight.empty()) return {};
    const auto weather = land_weather_in_force(land->environment.weather);
    if (!weather) return {};
    return {land->content.weather_effects.sight, *weather, weatherproof_players(live)};
}
std::optional<LandWeatherView> TacticalSession::land_weather() const {
    const auto* scenario = impl_->land ? impl_->land->weather_scenario() : nullptr;
    if (scenario == nullptr) return std::nullopt;
    return land_weather_view(impl_->land->environment.weather, scenario);
}
const LandOccupancy* TacticalSession::land_occupancy() const noexcept { return impl_->land ? &impl_->land->occupancy : nullptr; }

} // namespace eawr::sim::tactical
