#include "eawr/sim/tactical/formation.hpp"

#include "eawr/sim/math/math.hpp"
#include "../math/wide.hpp"
#include "motion_internal.hpp"
#include "pathfind_internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

// docs/behaviour/space-movement.md, "Formations": the rules are cited there (FM-nn) with their
// research evidence; this file follows FoC's space movement coordinator step by step, in Q24
// where FoC uses binary32.
namespace eawr::sim::tactical {
namespace {

using math::Fixed;
using math::Vec2;
using math::Vec3;
using motion_detail::Calc;
using motion_detail::clamp180;
using motion_detail::whole;

[[nodiscard]] constexpr Fixed ratio(const std::int64_t numerator, const std::int64_t denominator) noexcept {
    return Fixed::from_raw(numerator * Fixed::scale / denominator);
}

constexpr Fixed half = ratio(1, 2);
constexpr Fixed quarter = ratio(1, 4);
constexpr Fixed min_line_step = whole(50);
constexpr std::uint32_t line_candidates = 30;
// The slot probe's end frame: binary32 4.2949673e9, which is 2^32.
constexpr Fixed probe_end = Fixed::from_raw((std::int64_t{1} << 32) * Fixed::scale);
// The layers' processing order (FM-02, research E344-02).
constexpr std::array<SpaceLayer, 4> bucket_order{
    SpaceLayer::capital, SpaceLayer::frigate, SpaceLayer::corvette, SpaceLayer::super_capital};

[[nodiscard]] Fixed length3(Calc& calc, const Vec3 value) { return calc.length(value); }

[[nodiscard]] Vec3 minus3(Calc& calc, const Vec3 a, const Vec3 b) {
    return {calc.sub(a.x, b.x), calc.sub(a.y, b.y), calc.sub(a.z, b.z)};
}

// A unit XY direction, or nullopt for the zero vector.
[[nodiscard]] std::optional<Vec2> direction(Calc& calc, const Fixed x, const Fixed y) {
    if (x.raw() == 0 && y.raw() == 0) return std::nullopt;
    const Fixed length = calc.length(x, y);
    if (length.raw() == 0) return std::nullopt;
    return Vec2{calc.div(x, length), calc.div(y, length)};
}

struct Mapped {
    std::size_t member{};
    Vec3 destination{};
};

[[nodiscard]] bool closer_than(Calc& calc, const Vec3 a, const Vec3 b, const Fixed limit) {
    const auto limit_raw = limit.raw();
    if (limit_raw <= 0) return false;
    const auto limit_u = static_cast<std::uint64_t>(limit_raw);
    if (math::detail::unsigned_magnitude(a.x.raw() - b.x.raw()) >= limit_u
        || math::detail::unsigned_magnitude(a.y.raw() - b.y.raw()) >= limit_u
        || math::detail::unsigned_magnitude(a.z.raw() - b.z.raw()) >= limit_u) {
        return false;
    }
    return length3(calc, minus3(calc, a, b)) < limit;
}

// The debug build's nearest open position search for a slot (FM-05, research E344-05,
// E344-06, E266-01): the plain move's search (AV-19) with the layer's group ignored. FoC tests
// the mapped slots against `point` itself, not against the ring point, so a point closer to a
// mapped slot than the two occupation radii rejects every ring and is kept (FM-05a).
[[nodiscard]] Vec3 nearest_open(Calc& calc, pathfind_detail::Boxes& boxes, const FormationMember& member,
    const Vec3 point, const CollisionWorld& world, const std::uint64_t frame, std::span<const EntityId> bucket_ids,
    const std::vector<std::pair<Vec3, Fixed>>& placed, const AvoidanceRules& rules,
    std::optional<core::Diagnostic>& failure, const std::uint8_t filter) {
    if (!member.parking) for (const auto& [other, other_radius] : placed) {
        if (closer_than(calc, point, other, calc.add(member.occupation_radius, other_radius))) return point;
    }
    Footprint footprint;
    footprint.layer = member.layer;
    footprint.radius = member.soft_radius;
    if (member.parking) footprint.parking_room = member.occupation_radius;
    const auto open = pathfind_detail::nearest_open_position(boxes, rules, footprint, world, member.entity, frame,
        {member.position.x, member.position.y}, {point.x, point.y}, bucket_ids, filter, placed);
    if (!open) {
        failure = open.error();
        return point;
    }
    return {open.value().x, open.value().y, point.z};
}

// The search along a slot's ray (FM-05, research E344-06): the first free point on the ray from
// `anchor` along `d`, one step of max(50, r / 4) at a time, 30 points at most; else the open
// position nearest the anchor.
[[nodiscard]] Vec3 along_line(Calc& calc, pathfind_detail::Boxes& boxes,
    const FormationMember& member, const Vec3 anchor, const Vec2 d,
    const std::vector<std::pair<Vec3, Fixed>>& placed, const CollisionWorld& world, const std::uint64_t frame,
    std::span<const EntityId> bucket_ids, const AvoidanceRules& rules, std::optional<core::Diagnostic>& failure,
    const std::uint8_t filter) {
    const Fixed r = member.occupation_radius;
    const Fixed step = std::max(min_line_step, calc.mul(r, quarter));
    const Vec3 advance{calc.mul(d.x, step), calc.mul(d.y, step), Fixed{}};
    Vec3 point = anchor;
    for (std::uint32_t candidate = 0; candidate < line_candidates && calc.ok(); ++candidate) {
        // FM-05: a point off the map or within an already-placed slot's occupation sum is not free (MV-52).
        bool free = on_map(point.x, point.y, world.map_bounds);
        for (const auto& [other, other_radius] : placed) {
            if (!free) break;
            const Fixed limit = calc.add(r, other_radius);
            if (member.parking) {
                const auto delta = minus3(calc, point, other);
                free = calc.abs(delta.x) >= limit || calc.abs(delta.y) >= limit || calc.length(delta.x, delta.y) >= limit;
            } else {
                free = !closer_than(calc, point, other, limit);
            }
        }
        if (free) {
            LinearQuery query;
            query.start = {point.x, point.y};
            query.end = query.start;
            query.start_frame = whole(static_cast<std::int64_t>(frame));
            query.end_frame = probe_end;
            query.facing = {whole(1), Fixed{}};
            query.x_extent = r;
            query.y_extent = r;
            query.ignore_group = bucket_ids;
            query.parking = member.parking;
            const auto hits = pathfind_detail::find_dual_collision(
                boxes, world, member.layer, query, rules.static_obstacle_bonus, filter);
            if (!hits) {
                failure = hits.error();
                return anchor;
            }
            free = (hits.value() & filter) == 0;
        }
        if (free) return point;
        point = {calc.add(point.x, advance.x), calc.add(point.y, advance.y), point.z};
    }
    return nearest_open(calc, boxes, member, anchor, world, frame, bucket_ids, placed, rules, failure, filter);
}

} // namespace

namespace {
Vec2 rotate_offset(Calc& calc, const Vec2 p, const Fixed angle) {
    const auto c = calc.cos_deg(angle);
    const auto s = calc.sin_deg(angle);
    return {calc.sub(calc.mul(p.x, c), calc.mul(p.y, s)), calc.add(calc.mul(p.x, s), calc.mul(p.y, c))};
}
} // namespace

Vec2 fleet_hull(const MotionTable& table, const Footprint& footprint) {
    const auto model = table.route_boxes.find(footprint.type_id);
    if (model == table.route_boxes.end()) return {footprint.x_extent, footprint.y_extent};
    return model->second[static_cast<std::size_t>(SpaceRouteBox::always)];
}

std::optional<Fixed> fleet_layout(const std::span<FormationMember> members, const Vec3 target,
    const std::optional<Fixed> heading, const std::optional<Fixed> final_yaw, const SpaceMovementRules& rules) {
    if (members.size() < 2 || members.size() > max_units_per_command) return {};
    Calc calc;
    const auto count = whole(static_cast<std::int64_t>(members.size()));
    Vec2 centre{}, facing{};
    Fixed largest{};
    for (const auto& member : members) {
        centre.x = calc.add(centre.x, member.position.x);
        centre.y = calc.add(centre.y, member.position.y);
        facing.x = calc.add(facing.x, calc.cos_deg(member.yaw));
        facing.y = calc.add(facing.y, calc.sin_deg(member.yaw));
        largest = std::max(largest, member.occupation_radius);
    }
    if (largest.raw() <= 0) return {};
    centre = {calc.div(centre.x, count), calc.div(centre.y, count)};
    const bool scattered = !heading && calc.length(facing.x, facing.y) < calc.mul(count, half);
    const auto old = heading ? *heading : scattered ? Fixed{} : calc.atan2_deg(facing.y, facing.x);
    Fixed radius{}, area{};
    for (auto& member : members) {
        if (!heading) member.offset = rotate_offset(calc,
            {calc.sub(member.position.x, centre.x), calc.sub(member.position.y, centre.y)}, calc.neg(old));
        radius = std::max(radius, calc.length(member.offset.x, member.offset.y));
        const auto relative = calc.div(member.occupation_radius, largest);
        area = calc.add(area, calc.mul(relative, relative));
    }
    // Compare radii to the disk of equal area. Normalizing first bounds the sum by the selection size.
    Fixed root{};
    if (!calc.ok() || !math::try_sqrt(area, root) || radius > calc.mul(rules.scatter_factor, calc.mul(largest, root))) return {};
    const auto dx = calc.sub(target.x, centre.x);
    const auto dy = calc.sub(target.y, centre.y);
    auto next = old;
    if (!scattered && rules.formation_turns) {
        if (final_yaw) next = *final_yaw;
        else if ((dx.raw() || dy.raw()) && calc.length(dx, dy) >= radius) next = calc.atan2_deg(dy, dx);
    }
    // All rectangles share the destination axes. Separating one axis suffices for
    // each pair, and the largest of the pair minima suffices for the whole fleet.
    Fixed scale = whole(1);
    for (std::size_t i = 0; i < members.size(); ++i) for (std::size_t j = 0; j < i; ++j) {
        const auto& a = members[i];
        const auto& b = members[j];
        if (a.layer != b.layer) continue;
        const auto x = calc.abs(calc.sub(a.offset.x, b.offset.x));
        const auto y = calc.abs(calc.sub(a.offset.y, b.offset.y));
        const auto along = calc.add(a.hull.x, b.hull.x);
        const auto across = calc.add(a.hull.y, b.hull.y);
        if (x >= along || y >= across) continue;
        if (!x.raw() && !y.raw()) return {};
        const auto ratio_x = x.raw() ? calc.div(along, x) : Fixed::from_raw(INT64_MAX);
        const auto ratio_y = y.raw() ? calc.div(across, y) : Fixed::from_raw(INT64_MAX);
        scale = std::max(scale, std::min(ratio_x, ratio_y));
    }
    const auto expanded = calc.mul(radius, scale);
    if (!calc.ok() || expanded > whole(max_motion_coordinate)) return {};
    for (auto& member : members) member.offset = {calc.mul(member.offset.x, scale), calc.mul(member.offset.y, scale)};
    return calc.ok() ? std::optional<Fixed>{clamp180(next)} : std::nullopt;
}

Vec3 fleet_destination(const Vec3 target, const Vec2 offset, const Fixed heading) {
    Calc calc;
    const auto d = rotate_offset(calc, offset, heading);
    return {calc.add(target.x, d.x), calc.add(target.y, d.y), target.z};
}

std::vector<PathNode> fleet_route_at_speed(const MotionState& path, const MotionProfile& limits, const Fixed cap) {
    if (path.kind != MotionKind::path || path.nodes.size() < 2 || cap.raw() <= 0 || cap > limits.max_speed) return {};
    Calc calc;
    const auto& route = path.nodes;
    std::vector<PathNode> nodes{route.front()};
    nodes.reserve(route.size() + 2);
    for (std::size_t i = 1; i < route.size();) {
        const auto& before = route[i - 1];
        const auto& after = route[i];
        if (before.yaw != after.yaw) {
            // MV-30: preserve each arc's speed * duration at both ends.
            // If already turning, brake only once the next straight begins.
            const auto duration = calc.sub(after.frame, before.frame);
            auto next = after;
            auto span = duration;
            if (before.speed.raw() > 0) {
                const auto speed = nodes.back().speed;
                if (speed.raw() <= 0 || speed > before.speed) return {};
                span = calc.div(calc.mul(duration, before.speed), speed);
                next.speed = after.speed == before.speed ? speed
                    : calc.div(calc.mul(after.speed, speed), before.speed);
            }
            next.frame = calc.add(nodes.back().frame, span);
            nodes.push_back(next);
            ++i;
            continue;
        }
        // Replace only collinear speed helpers. A moving ship may need the
        // entire lead-in to brake to the original arc speed.
        while (i + 1 < route.size() && route[i].yaw == route[i + 1].yaw) ++i;
        const auto& end = route[i];
        auto arrival = i + 1 == route.size() ? Fixed{} : std::min(cap, end.speed);
        auto leg = motion_detail::plan_straight(calc, limits, nodes.back(), end.position, cap, arrival);
        if (!leg.count && nodes.back().speed > cap && end.speed > cap && i + 1 < route.size()) {
            arrival = end.speed;
            leg = motion_detail::plan_straight(calc, limits, nodes.back(), end.position, arrival, arrival);
        }
        if (!leg.count) return {};
        nodes.insert(nodes.end(), leg.nodes, leg.nodes + leg.count);
        ++i;
    }
    if (!calc.ok() || nodes.back().speed.raw()) return {};
    return nodes;
}

void pace_fleet_path(MotionState& path, const MotionProfile& limits, const Fixed finish) {
    if (path.kind != MotionKind::path || path.nodes.empty() || finish <= path.nodes.back().frame) return;
    auto low = std::int64_t{1};
    auto high = limits.max_speed.raw();
    auto error = finish.raw() - path.nodes.back().frame.raw();
    std::vector<PathNode> best;
    // 10 integer bits plus 24 fractional bits in the admitted rate range.
    for (int step = 0; step < 35 && low <= high; ++step) {
        const auto mid = low + (high - low) / 2;
        auto trial = fleet_route_at_speed(path, limits, Fixed::from_raw(mid));
        if (trial.empty()) {
            low = mid + 1;
            continue;
        }
        const auto arrival = trial.back().frame.raw();
        const auto delta = arrival > finish.raw() ? arrival - finish.raw() : finish.raw() - arrival;
        if (delta < error) {
            best = std::move(trial);
            error = delta;
        }
        if (arrival > finish.raw()) low = mid + 1;
        else high = mid - 1;
    }
    if (!best.empty()) {
        Calc calc;
        motion_detail::split_long_legs(calc, best);
        if (calc.ok()) path.nodes = std::move(best);
    }
}

core::Result<Fixed> occupation_radius(
    const Footprint& footprint, const Fixed max_speed, const Fixed rate_of_turn, const AvoidanceRules& rules) {
    Calc calc;
    if (footprint.parking_room.raw() > 0) return core::Result<Fixed>::success(footprint.parking_room);
    const Fixed hard = calc.length(footprint.x_extent, footprint.y_extent);
    // (max speed / rate of turn) * 57.29578: the turn radius, degrees turned into radians.
    const Fixed turn = calc.div(calc.mul(max_speed, whole(360)), calc.mul(rate_of_turn, motion_detail::two_pi));
    const Fixed radius = calc.add(calc.mul(hard, rules.occupation_radius), calc.mul(turn, rules.wait_speed));
    if (!calc.ok()) return core::Result<Fixed>::failure(calc.error("occupation radius"));
    return core::Result<Fixed>::success(radius);
}

core::Result<Fixed> time_to_reach(const FormationMember& member, const Vec3 target) {
    Calc calc;
    const Vec3 offset = minus3(calc, target, member.position);
    const Fixed distance = length3(calc, offset);
    Fixed bearing{};
    if (offset.x.raw() != 0 || offset.y.raw() != 0) bearing = calc.atan2_deg(offset.y, offset.x);
    const Fixed turn = calc.abs(clamp180(calc.sub(bearing, member.yaw)));
    const Fixed time = calc.add(calc.div(calc.mul(turn, half), member.rate_of_turn), calc.div(distance, member.max_speed));
    if (!calc.ok()) return core::Result<Fixed>::failure(calc.error("group move time"));
    return core::Result<Fixed>::success(time);
}

core::Result<std::vector<FormationSlot>> map_group_move(const std::span<const FormationMember> members,
    const Vec3 target, const CollisionWorld& world, const std::uint64_t frame, const AvoidanceRules& rules) {
    using Slots = core::Result<std::vector<FormationSlot>>;
    Calc calc;
    // FM-02: one formation per ship, nearest to the target first.
    std::vector<std::size_t> created;
    created.reserve(members.size());
    std::vector<Fixed> to_target(members.size());
    std::vector<Fixed> times(members.size());
    std::vector<std::uint8_t> filters(members.size(), collision_all);
    // FM-05: every slot probes the same immutable tracking views. Reuse their
    // spatial indexes until this group is mapped, before any paths are submitted.
    pathfind_detail::Boxes boxes;
    Fixed slowest{};
    for (std::size_t index = 0; index < members.size(); ++index) {
        // FM-09a: a ship with no speed gets no formation and no time; the others still map.
        if (members[index].max_speed.raw() <= 0) continue;
        Footprint footprint;
        footprint.asteroid_damage = members[index].asteroid_damage;
        const auto filter = pathfind_detail::movement_collision_filter(boxes, world, footprint, members[index].entity, frame,
            members[index].position, target, members[index].through_hazards);
        if (!filter) return Slots::failure(filter.error());
        filters[index] = filter.value();
        created.push_back(index);
        to_target[index] = length3(calc, minus3(calc, target, members[index].position));
        auto time = time_to_reach(members[index], target);
        if (!time) return Slots::failure(time.error());
        times[index] = time.value();
        slowest = std::max(slowest, times[index]);
    }
    std::stable_sort(created.begin(), created.end(),
        [&](const std::size_t left, const std::size_t right) { return to_target[left] < to_target[right]; });

    std::vector<FormationSlot> slots;
    slots.reserve(members.size());
    std::optional<core::Diagnostic> failure;
    for (const auto layer : bucket_order) {
        std::vector<std::size_t> bucket;
        for (const auto index : created) {
            if (members[index].layer == layer) bucket.push_back(index);
        }
        if (bucket.empty()) continue;
        std::vector<EntityId> bucket_ids;
        for (const auto index : bucket) bucket_ids.push_back(members[index].entity);
        std::sort(bucket_ids.begin(), bucket_ids.end());

        // FM-03: the layer's centroid; the ships nearest to it map first.
        Vec3 sum{};
        for (const auto index : bucket) {
            sum = {calc.add(sum.x, members[index].position.x), calc.add(sum.y, members[index].position.y),
                calc.add(sum.z, members[index].position.z)};
        }
        const Fixed count = whole(static_cast<std::int64_t>(bucket.size()));
        const Vec3 centroid{calc.div(sum.x, count), calc.div(sum.y, count), calc.div(sum.z, count)};
        std::vector<Fixed> to_centroid(members.size());
        for (const auto index : bucket) to_centroid[index] = length3(calc, minus3(calc, members[index].position, centroid));
        std::stable_sort(bucket.begin(), bucket.end(),
            [&](const std::size_t left, const std::size_t right) { return to_centroid[left] < to_centroid[right]; });

        // FM-04, FM-05: each ship keeps its direction from the centroid; the first sits one
        // occupation radius out from the target, the others on their rays from there outward.
        std::vector<Vec3> destination(members.size(), target);
        std::vector<std::pair<Vec3, Fixed>> placed;
        Vec3 anchor = target;
        for (std::size_t order = 0; order < bucket.size() && calc.ok(); ++order) {
            const auto& member = members[bucket[order]];
            auto d = direction(calc, calc.sub(member.position.x, centroid.x), calc.sub(member.position.y, centroid.y));
            if (!d) d = direction(calc, calc.sub(member.position.x, target.x), calc.sub(member.position.y, target.y));
            if (!d && member.parking) d = Vec2{whole(1), {}};
            if (!d) continue; // on the centroid and the target: it keeps the group's target
            Vec3 slot = target;
            if (order == 0) {
                Vec3 base = target;
                if (bucket.size() > 1) {
                    base = {calc.add(target.x, calc.mul(d->x, member.occupation_radius)),
                        calc.add(target.y, calc.mul(d->y, member.occupation_radius)), target.z};
                }
                // The later slots line up from the target shifted as the first slot was.
                slot = nearest_open(calc, boxes, member, base, world, frame, bucket_ids, placed, rules, failure, filters[bucket[order]]);
                if (failure) return Slots::failure(*failure);
                anchor = {calc.add(target.x, calc.sub(slot.x, base.x)), calc.add(target.y, calc.sub(slot.y, base.y)),
                    calc.add(target.z, calc.sub(slot.z, base.z))};
            } else {
                slot = along_line(calc, boxes, member, anchor, *d, placed, world, frame, bucket_ids, rules, failure,
                    filters[bucket[order]]);
                if (failure) return Slots::failure(*failure);
            }
            destination[bucket[order]] = slot;
            placed.emplace_back(slot, member.occupation_radius);
        }

        // FM-07: the ships plan front first, along the group's shift from the centroid.
        const Vec3 shift = minus3(calc, anchor, centroid);
        Vec2 facing{};
        if (shift.x.raw() != 0 || shift.y.raw() != 0 || shift.z.raw() != 0) {
            const Fixed length = length3(calc, shift);
            if (length.raw() != 0) facing = {calc.div(shift.x, length), calc.div(shift.y, length)};
        }
        std::vector<Fixed> ahead(members.size());
        for (const auto index : bucket) {
            ahead[index] = calc.dot(calc.sub(members[index].position.x, centroid.x),
                calc.sub(members[index].position.y, centroid.y), facing.x, facing.y);
        }
        std::stable_sort(bucket.begin(), bucket.end(),
            [&](const std::size_t left, const std::size_t right) { return ahead[right] < ahead[left]; });

        // FM-08, FM-09: two frames apart per ship of the layer; speeds matched to the slowest.
        for (std::size_t order = 0; order < bucket.size(); ++order) {
            const auto index = bucket[order];
            Fixed speed = members[index].max_speed;
            if (slowest.raw() > 0 && times[index] < slowest) {
                speed = calc.mul(speed, std::clamp(calc.div(times[index], slowest), Fixed{}, whole(1)));
            }
            slots.push_back(FormationSlot{members[index].entity, destination[index], speed,
                static_cast<std::uint32_t>(order) * rules.pathfind_frame_delay});
        }
    }
    if (!calc.ok()) return Slots::failure(calc.error("group move"));
    return Slots::success(std::move(slots));
}

} // namespace eawr::sim::tactical
