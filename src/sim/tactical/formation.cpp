#include "eawr/sim/tactical/formation.hpp"

#include "eawr/sim/math/math.hpp"
#include "../math/wide.hpp"
#include "motion_internal.hpp"
#include "pathfind_internal.hpp"
#include "eawr/sim/world.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <numeric>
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
    const std::vector<ParkingSlot>& placed, const AvoidanceRules& rules,
    std::optional<core::Diagnostic>& failure, const std::uint8_t filter) {
    if (!member.parking) for (const auto& slot : placed) {
        if (closer_than(calc, point, slot.position, calc.add(member.occupation_radius, slot.room))) return point;
    }
    Footprint footprint;
    footprint.layer = member.layer;
    footprint.radius = member.soft_radius;
    if (member.parking) {
        footprint.parking_room = member.occupation_radius;
        footprint.parking_side = member.parking_side;
        footprint.parking_yaw = member.parking_yaw;
    }
    const auto open = pathfind_detail::nearest_open_position(boxes, rules, footprint, world, member.entity, frame,
        {member.position.x, member.position.y}, {point.x, point.y}, bucket_ids, filter, placed, member.yaw);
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
    const std::vector<ParkingSlot>& placed, const CollisionWorld& world, const std::uint64_t frame,
    std::span<const EntityId> bucket_ids, const AvoidanceRules& rules, std::optional<core::Diagnostic>& failure,
    const std::uint8_t filter) {
    const Fixed r = member.occupation_radius;
    const Fixed original = std::max(min_line_step, calc.mul(r, quarter));
    const Fixed step = pathfind_detail::parking_step(calc, original, r, member.parking_side);
    Vec3 advance{calc.mul(d.x, step), calc.mul(d.y, step), Fixed{}};
    const auto count = step < original ? 2 * line_candidates : line_candidates;
    Vec3 point = anchor;
    pathfind_detail::Work ray;
    ray.stats.entity = member.entity;
    ray.stats.slot = true;
    for (std::uint32_t candidate = 0; candidate < count && calc.ok(); ++candidate) {
        ++ray.stats.endpoint_points;
        if (candidate == line_candidates) {
            point = anchor;
            advance = {calc.mul(d.x, original), calc.mul(d.y, original), Fixed{}};
        }
        // FM-05: a point off the map or within an already-placed slot's room is not free (MV-52).
        bool free = on_map(point.x, point.y, world.map_bounds);
        Vec2 parking_facing{};
        if (free && member.parking) {
            parking_facing = pathfind_detail::parking_heading(calc, {member.position.x, member.position.y},
                {point.x, point.y}, member.parking_yaw, member.yaw);
        }
        for (const auto& slot : placed) {
            if (!free) break;
            if (member.parking) {
                const auto delta = minus3(calc, point, slot.position);
                free = !pathfind_detail::parking_hit(calc, {delta.x, delta.y}, r, member.parking_side, parking_facing,
                    slot.room, slot.side, slot.facing);
            } else {
                free = !closer_than(calc, point, slot.position, calc.add(r, slot.room));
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
            if (member.parking) {
                query.parking_side = member.parking_side;
                query.parking_facing = parking_facing;
            }
            const auto hits = pathfind_detail::find_dual_collision(
                boxes, world, member.layer, query, rules.static_obstacle_bonus, filter);
            if (!hits) {
                failure = hits.error();
                return anchor;
            }
            free = (hits.value() & filter) == 0;
        }
        if (free) {
            if (ray.probe) ray.probe->searched(ray.stats);
            return point;
        }
        point = {calc.add(point.x, advance.x), calc.add(point.y, advance.y), point.z};
    }
    if (ray.probe) ray.probe->searched(ray.stats);
    return nearest_open(calc, boxes, member, anchor, world, frame, bucket_ids, placed, rules, failure, filter);
}

} // namespace

namespace {
Vec2 rotate_offset(Calc& calc, const Vec2 p, const Fixed angle) {
    const auto c = calc.cos_deg(angle);
    const auto s = calc.sin_deg(angle);
    return {calc.sub(calc.mul(p.x, c), calc.mul(p.y, s)), calc.add(calc.mul(p.x, s), calc.mul(p.y, c))};
}

// DEV-66: ships whose hulls share a corridor along the new heading form a column. When
// every column of two or more is of one type and top speed and stands in one line, each takes
// its places in the order its ships already have along that heading. No ship then has to
// pass another, and matching in order brings no column in later.
void exchange_columns(Calc& calc, const std::span<FormationMember> members, const Fixed heading) {
    std::vector<std::size_t> order(members.size());
    std::iota(order.begin(), order.end(), std::size_t{});
    const auto low = [&](std::size_t i) { return calc.sub(members[i].offset.y, members[i].hull.y); };
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return std::pair{low(a), members[a].entity} < std::pair{low(b), members[b].entity};
    });
    std::vector<std::pair<std::size_t, Vec2>> trades;
    for (std::size_t begin = 0, end = 0; begin < order.size(); begin = end) {
        const auto& first = members[order[begin]];
        auto edge = calc.add(first.offset.y, first.hull.y);
        auto bottom = first.offset.y, top = first.offset.y;
        bool equal = first.type_id != TypeId{};
        for (end = begin + 1; end < order.size() && low(order[end]) < edge; ++end) {
            const auto& m = members[order[end]];
            edge = std::max(edge, calc.add(m.offset.y, m.hull.y));
            bottom = std::min(bottom, m.offset.y);
            top = std::max(top, m.offset.y);
            equal = equal && m.type_id == first.type_id && m.max_speed == first.max_speed;
        }
        if (end - begin < 2) continue;
        // A mixed, staggered or slowed column has to pass itself. Beside exchanged columns
        // that pass can find no room or finish later, so the whole group exchanges or no
        // ship does.
        if (!equal || calc.sub(top, bottom) > calc.mul(first.hull.y, quarter)) return;
        std::vector<std::pair<Fixed, std::size_t>> ships;
        std::vector<Vec2> places;
        for (auto k = begin; k < end; ++k) {
            const auto& m = members[order[k]];
            ships.emplace_back(rotate_offset(calc, {m.position.x, m.position.y}, calc.neg(heading)).x, order[k]);
            places.push_back(m.offset);
        }
        std::sort(ships.begin(), ships.end(), [&](const auto& a, const auto& b) {
            return std::pair{a.first, members[a.second].entity} < std::pair{b.first, members[b.second].entity};
        });
        std::sort(places.begin(), places.end(), [](Vec2 a, Vec2 b) { return std::pair{a.x, a.y} < std::pair{b.x, b.y}; });
        for (std::size_t k = 0; k < ships.size(); ++k) trades.emplace_back(ships[k].second, places[k]);
    }
    for (const auto& [index, place] : trades) members[index].offset = place;
}
} // namespace

Vec2 fleet_hull(const MotionTable& table, const Footprint& footprint) {
    const auto model = table.route_boxes.find(footprint.type_id);
    if (model == table.route_boxes.end()) return {footprint.x_extent, footprint.y_extent};
    return model->second[static_cast<std::size_t>(SpaceRouteBox::always)];
}

PassingHull passing_hull(const MotionTable& table, const Footprint& footprint) {
    const auto hull = table.passing_hulls.find(footprint.type_id);
    if (hull != table.passing_hulls.end()) return hull->second;
    return {fleet_hull(table, footprint), {}};
}

std::optional<Fixed> fleet_layout(const std::span<FormationMember> members, const Vec3 target,
    const std::optional<Fixed> heading, const std::optional<Fixed> final_yaw, const SpaceMovementRules& rules, bool* mirrored, const bool allow_mirror) {
    if (mirrored) *mirrored = false;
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
    // DEV-66: compare wrapped Q24 degrees directly so exactly 135 always
    // wheels. Beyond it mirror only the lateral offset, keeping leaders ahead.
    const auto turn = clamp180(calc.sub(clamp180(next), clamp180(old)));
    const bool reverse = allow_mirror && calc.abs(turn) > whole(135);
    if (mirrored) *mirrored = reverse;
    const auto lateral = reverse ? calc.neg(scale) : scale;
    for (auto& member : members) member.offset = {calc.mul(member.offset.x, scale), calc.mul(member.offset.y, lateral)};
    if (reverse) exchange_columns(calc, members, next);
    return calc.ok() ? std::optional<Fixed>{clamp180(next)} : std::nullopt;
}

Vec3 fleet_destination(const Vec3 target, const Vec2 offset, const Fixed heading) {
    Calc calc;
    const auto d = rotate_offset(calc, offset, heading);
    return {calc.add(target.x, d.x), calc.add(target.y, d.y), target.z};
}

// A wheel or reversal can put ships on intersecting tracks. Check the searched,
// paced paths. Do not disturb an unrelated ship or overwrite a reserved slot.
core::Result<bool> fleet_pass(const PartitionExecutor& executor,
    const std::span<const FleetPass> ships, const CollisionWorld& world, const Fixed static_bonus, FleetPassBudget* budget, const FleetCorridor corridor) {
    using Result = core::Result<bool>;
    constexpr int steps = 128;
    const auto count = ships.size();
    FleetPassBudget local_budget;
    auto& work = budget ? *budget : local_budget;
    if (count < 2 || count > FleetPassBudget::member_limit || !work.remaining) return Result::success(false);
    math::TrigCache trig;
    Calc calc(&trig);
    std::vector<Fixed> room(count), shift(count);
    std::vector<std::size_t> order;
    std::vector<EntityId> ids;
    Fixed finish{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto& ship = ships[i];
        if (!ship.path || ship.path->nodes.size() < 2) return Result::success(false);
        // Enclose the farthest corner about the pivot at every heading,
        // including through the last moving sample and the hold.
        room[i] = std::max(ship.sweep, calc.length(calc.add(ship.hull.x, calc.abs(ship.centre.x)),
            calc.add(ship.hull.y, calc.abs(ship.centre.y))));
        if (room[i].raw() <= 0) return Result::success(false);
        finish = std::max(finish, ship.path->nodes.back().frame);
        ids.push_back(ship.id);
        order.push_back(i);
    }
    const auto start = ships.front().path->nodes.front().frame;
    const auto duration = calc.sub(finish, start);
    if (!calc.ok() || duration < whole(steps) || duration > whole(1 << 24)) return Result::success(false);
    std::sort(ids.begin(), ids.end());
    std::stable_sort(order.begin(), order.end(), [&](auto i, auto j) { return room[i] > room[j]; });
    const auto at = [](const MotionState& path, std::uint64_t tick) -> std::optional<PathNode> {
        const auto& last = path.nodes.back();
        // MV-32 keeps the previous tick's pose when the path completes.
        // The last leg may lie entirely between two simulation ticks.
        if (last.frame.raw() <= 0) return path.nodes.front();
        const auto moving = static_cast<std::uint64_t>((last.frame.raw() - 1) / Fixed::scale);
        const auto sample = sample_motion(path, std::min(tick, moving), path.start_position, path.start_yaw);
        if (!sample) return {};
        const auto& s = sample.value();
        return PathNode{whole(static_cast<std::int64_t>(tick)), s.position, s.yaw, s.speed};
    };
    const auto tick_at = [&](Fixed span, int k, int divisions) {
        return static_cast<std::uint64_t>((start.raw() + span.raw() * k / divisions) / Fixed::scale);
    };
    // A Hermite leg's velocity lies in the convex hull of its three
    // quadratic Bezier controls. Bound travel to the nearest sample even
    // where a checking interval straddles two different legs.
    const auto leg_speed = [&](const PathNode& a, const PathNode& b, motion_detail::Heading ha, motion_detail::Heading hb) {
        const auto dt = calc.sub(b.frame, a.frame);
        const auto control = [&](Fixed delta, Fixed u, Fixed v) {
            return calc.sub(calc.div(calc.mul(whole(3), delta), dt),
                calc.add(calc.mul(a.speed, u), calc.mul(b.speed, v)));
        };
        const auto x = control(calc.sub(b.position.x, a.position.x), ha.x, hb.x);
        const auto y = control(calc.sub(b.position.y, a.position.y), ha.y, hb.y);
        return std::max({a.speed, b.speed, calc.length(x, y)});
    };
    const auto speed_bound = [&](const MotionState& path) {
        Fixed peak{};
        auto hb = motion_detail::heading(calc, path.nodes.front().yaw);
        for (std::size_t k = 1; k < path.nodes.size(); ++k) {
            const auto& a = path.nodes[k - 1];
            const auto& b = path.nodes[k];
            const auto ha = hb;
            if (b.yaw != a.yaw) hb = motion_detail::heading(calc, b.yaw);
            peak = std::max(peak, leg_speed(a, b, ha, hb));
        }
        return peak;
    };
    // A cubic lies inside the box of its four Bezier controls. Discard
    // disjoint legs before sampling any rotations.
    struct Slice { Fixed from, to, left, right, bottom, top; };
    const auto bounds = [&](const MotionState& path, Fixed radius) {
        std::vector<Slice> slices;
        for (std::size_t k = 1; k < path.nodes.size(); ++k) {
            const auto& a = path.nodes[k - 1];
            const auto& b = path.nodes[k];
            const auto dt = calc.div(calc.sub(b.frame, a.frame), whole(3));
            const auto ha = motion_detail::heading(calc, a.yaw);
            const auto hb = motion_detail::heading(calc, b.yaw);
            const auto u = calc.mul(dt, a.speed), v = calc.mul(dt, b.speed);
            const auto x = std::minmax({a.position.x, b.position.x, calc.add(a.position.x, calc.mul(ha.x, u)),
                calc.sub(b.position.x, calc.mul(hb.x, v))});
            const auto y = std::minmax({a.position.y, b.position.y, calc.add(a.position.y, calc.mul(ha.y, u)),
                calc.sub(b.position.y, calc.mul(hb.y, v))});
            slices.push_back({a.frame, b.frame, calc.sub(x.first, radius), calc.add(x.second, radius),
                calc.sub(y.first, radius), calc.add(y.second, radius)});
        }
        if (path.nodes.back().frame < finish) {
            if (!work.reserve(1)) return slices;
            const auto pose = at(path, static_cast<std::uint64_t>(finish.raw() / Fixed::scale + 1));
            if (!pose) { work.remaining = 0; return slices; }
            const auto& p = pose->position;
            slices.push_back({path.nodes.back().frame, finish, calc.sub(p.x, radius), calc.add(p.x, radius),
                calc.sub(p.y, radius), calc.add(p.y, radius)});
        }
        return slices;
    };
    const auto inside = [&](const std::vector<MotionState>& paths) {
        if (!corridor.lower && !corridor.upper) return true;
        const auto axis = corridor.normal;
        for (std::size_t i = 0; i < count; ++i) {
            if (paths[i].nodes == ships[i].path->nodes) continue;
            const auto margin = calc.add(room[i], whole(2));
            for (const auto& box : bounds(paths[i], {})) {
                if (!work.reserve(1)) return false;
                const auto low = calc.dot(axis.x, axis.y, axis.x.raw() < 0 ? box.right : box.left,
                    axis.y.raw() < 0 ? box.top : box.bottom);
                const auto high = calc.dot(axis.x, axis.y, axis.x.raw() < 0 ? box.left : box.right,
                    axis.y.raw() < 0 ? box.bottom : box.top);
                if ((corridor.lower && calc.sub(low, margin) <= *corridor.lower)
                    || (corridor.upper && calc.add(high, margin) >= *corridor.upper)) return false;
            }
        }
        return calc.ok();
    };
    const auto reuse = [&]() -> std::vector<MotionState> {
        if (work.previous.size() != count) return {};
        const auto delta = minus3(calc, ships[0].path->nodes.front().position, work.previous[0].original.front().position);
        const auto translate = [&](PathNode node) {
            node.position.x = calc.add(node.position.x, delta.x);
            node.position.y = calc.add(node.position.y, delta.y);
            return node;
        };
        std::vector<MotionState> paths;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& old = work.previous[i];
            const auto& ship = ships[i];
            const auto& nodes = ship.path->nodes;
            if (old.limits != ship.limits || old.hull != ship.hull || old.centre != ship.centre || old.sweep != ship.sweep
                || old.offset != ship.offset || old.original.size() != nodes.size()) return {};
            for (std::size_t k = 0; k < nodes.size(); ++k)
                if (translate(old.original[k]) != nodes[k]) return {};
            paths.push_back(*ship.path);
            paths.back().nodes.clear();
            for (const auto& node : old.adjusted) paths.back().nodes.push_back(translate(node));
        }
        return paths;
    };
    auto best = reuse();
    if (!best.empty() && !inside(best)) best.clear();
    const bool reused = !best.empty();
    std::vector<std::vector<Slice>> boxes;
    if (!reused) for (std::size_t i = 0; i < count; ++i)
        boxes.push_back(bounds(*ships[i].path, calc.add(room[i], whole(1))));
    const auto gap = [&](Calc& c, std::size_t i, const PathNode& a, std::size_t j, const PathNode& b) {
        auto d = minus3(c, a.position, b.position);
        const auto ca = rotate_offset(c, ships[i].centre, a.yaw);
        const auto cb = rotate_offset(c, ships[j].centre, b.yaw);
        d.x = c.add(d.x, c.sub(ca.x, cb.x));
        d.y = c.add(d.y, c.sub(ca.y, cb.y));
        const auto axis = [&](Fixed yaw) { return Vec2{c.cos_deg(yaw), c.sin_deg(yaw)}; };
        const auto u = axis(a.yaw), v = axis(b.yaw);
        const auto side = [&](Vec2 h) { return Vec2{c.neg(h.y), h.x}; };
        const auto project = [&](Vec2 h, Vec2 p) { return c.abs(c.dot(h.x, h.y, p.x, p.y)); };
        const auto extent = [&](Vec2 h, Vec2 p, Vec2 box) {
            return c.add(c.mul(box.x, project(h, p)), c.mul(box.y, project(h, side(p))));
        };
        Fixed separation{};
        for (const auto h : {u, v, side(u), side(v)}) {
            const auto need = c.add(extent(h, u, ships[i].hull), extent(h, v, ships[j].hull));
            separation = std::max(separation, c.sub(project(h, {d.x, d.y}), need));
        }
        return separation;
    };
    // Cheap bound for a candidate's pivot before sample_motion computes
    // exact wide Hermite derivatives and headings. Use the same Q24
    // tangents as MV-30. With |delta|, |m0|, |m1| <= 2^18, rounding t to
    // Q24 shifts either coordinate by at most 5 * 2^18 / 2^24 (bound on
    // the cubic derivative in Bernstein form), plus three rounded products.
    // Allow one unit per axis. Longer legs always use the exact sample.
    struct Curve { Fixed from, to; Vec2 origin, linear, quadratic, cubic; bool bounded; };
    const auto curves = [&](const auto& route, std::vector<Fixed>* maxima = nullptr) {
        std::vector<std::vector<Curve>> result(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& nodes = route(i).nodes;
            result[i].reserve(nodes.size());
            auto hb = motion_detail::heading(calc, nodes.front().yaw);
            Fixed peak{};
            for (std::size_t k = 1; k < nodes.size(); ++k) {
                const auto& a = nodes[k - 1];
                const auto& b = nodes[k];
                const auto dt = calc.sub(b.frame, a.frame);
                Curve c{a.frame, b.frame, {a.position.x, a.position.y}, {}, {}, {}, dt.raw() > 0};
                const auto ha = hb;
                if (b.yaw != a.yaw) hb = motion_detail::heading(calc, b.yaw);
                if (maxima) peak = std::max(peak, leg_speed(a, b, ha, hb));
                const auto coefficients = [&](Fixed delta, Fixed u, Fixed v, Fixed& m, Fixed& q, Fixed& r) {
                    const auto n = calc.mul(v, calc.mul(b.speed, dt));
                    m = calc.mul(u, calc.mul(a.speed, dt));
                    if (std::max({calc.abs(delta), calc.abs(m), calc.abs(n)}) > whole(max_motion_coordinate)) {
                        c.bounded = false;
                        return;
                    }
                    q = calc.sub(calc.mul(whole(3), delta), calc.add(calc.add(m, m), n));
                    r = calc.sub(calc.add(m, n), calc.add(delta, delta));
                };
                if (a.position.x != b.position.x || a.position.y != b.position.y) {
                    coefficients(calc.sub(b.position.x, a.position.x), ha.x, hb.x, c.linear.x, c.quadratic.x, c.cubic.x);
                    coefficients(calc.sub(b.position.y, a.position.y), ha.y, hb.y, c.linear.y, c.quadratic.y, c.cubic.y);
                }
                result[i].push_back(c);
            }
            if (maxima) maxima->push_back(peak);
        }
        return result;
    };
    const auto estimate = [](Calc& c, const std::vector<Curve>& legs, std::uint64_t tick) -> std::optional<Vec2> {
        const auto now = whole(static_cast<std::int64_t>(tick));
        const auto leg = std::find_if(legs.begin(), legs.end(), [&](const Curve& l) { return l.to > now; });
        if (leg == legs.end() || !leg->bounded || now < leg->from) return {};
        const auto t = c.div(c.sub(now, leg->from), c.sub(leg->to, leg->from));
        const auto axis = [&](Fixed a, Fixed b, Fixed d, Fixed e) {
            return c.add(a, c.mul(t, c.add(b, c.mul(t, c.add(d, c.mul(t, e))))));
        };
        return Vec2{axis(leg->origin.x, leg->linear.x, leg->quadratic.x, leg->cubic.x),
                    axis(leg->origin.y, leg->linear.y, leg->quadratic.y, leg->cubic.y)};
    };
    const auto disjoint = [](Calc& c, const std::optional<Vec2>& a, const std::optional<Vec2>& b, Fixed radius) {
        const auto margin = c.add(radius, whole(2));
        return a && b && (c.abs(c.sub(a->x, b->x)) > margin || c.abs(c.sub(a->y, b->y)) > margin);
    };
    // A disk around each centre contains the hull at every heading. Skip
    // only ticks the two disks cannot reach, even moving straight towards
    // each other at the Hermite velocity bounds. Inside that interval use
    // the actual heading on every possible contact tick.
    std::vector<Fixed> speeds;
    const auto original = curves([&](std::size_t i) -> const MotionState& { return *ships[i].path; }, &speeds);
    const auto contact = [&](std::size_t i, std::size_t j) {
        const auto sum = calc.add(whole(1), calc.add(room[i], room[j]));
        const auto closing = calc.add(ratio(1, 1000), calc.add(speeds[i], speeds[j]));
        std::size_t left = 0, right = 0;
        auto tick = tick_at(duration, 0, steps);
        while (left < boxes[i].size() && right < boxes[j].size() && calc.ok()) {
            if (!work.reserve(1)) return false;
            const auto& x = boxes[i][left];
            const auto& y = boxes[j][right];
            if (x.to <= y.to) ++left;
            if (y.to <= x.to) ++right;
            if (x.left > y.right || y.left > x.right || x.bottom > y.top || y.bottom > x.top) continue;
            tick = std::max(tick, static_cast<std::uint64_t>(std::max(x.from, y.from).raw() / Fixed::scale));
            const auto end = static_cast<std::uint64_t>(std::min({finish, x.to, y.to}).raw() / Fixed::scale + 1);
            while (tick <= end && calc.ok()) {
                if (!work.reserve(3)) return false;
                const auto u = estimate(calc, original[i], tick);
                const auto v = estimate(calc, original[j], tick);
                if (u && v && closing.raw() > 0) {
                    const auto distance = calc.length(calc.sub(u->x, v->x), calc.sub(u->y, v->y));
                    // Two one-unit errors per axis cost less than three
                    // units of distance. Near the disk use exact MV-30.
                    const auto lower = calc.sub(distance, calc.add(sum, whole(3)));
                    if (lower.raw() > 0) {
                        tick += static_cast<std::uint64_t>(std::max<std::int64_t>(1, lower.raw() / closing.raw()));
                        continue;
                    }
                }
                const auto a = at(*ships[i].path, tick);
                const auto b = at(*ships[j].path, tick);
                if (!a || !b) { work.remaining = 0; return false; }
                const auto d = minus3(calc, a->position, b->position);
                const auto free = calc.sub(calc.length(d.x, d.y), sum);
                if (free.raw() <= 0 && !gap(calc, i, *a, j, *b).raw()) return true;
                const auto skip = free.raw() > 0 && closing.raw() > 0 ? free.raw() / closing.raw() : 0;
                tick += static_cast<std::uint64_t>(std::max<std::int64_t>(1, skip));
            }
        }
        return false;
    };
    std::vector<bool> touched(count);
    std::vector<std::pair<std::size_t, std::size_t>> contacts;
    if (!reused) for (const auto i : order) for (const auto j : order) {
        if (i == j) break;
        if (!contact(i, j)) continue;
        touched[i] = touched[j] = true;
        contacts.emplace_back(i, j);
    }
    work.contacts += contacts.size();
    if ((!reused && contacts.empty()) || !calc.ok() || !work.remaining) return Result::success(false);
    // Two escorts passing the same ship must also clear one another even
    // when the original searches missed each other. Keep columns independent.
    const auto assign_lanes = [&] {
        for (const auto i : order) {
            shift[i] = {};
            if (!touched[i]) continue;
            for (const auto j : order) {
                if (i == j) break;
                const auto across = calc.abs(calc.sub(ships[i].offset.y, ships[j].offset.y));
                const auto width = calc.add(room[i], room[j]);
                if (touched[j] && across < width)
                    shift[i] = std::max(shift[i], calc.add(shift[j], width));
            }
        }
    };
    assign_lanes();

    // Keep the search endpoints and the exact launch pose. Fly a tangent
    // from a constant-rate circle to a passing point, then another tangent
    // home. Neither join requires stopping. Reserve a little speed and yaw
    // rate for the cubic interpolation between successive arc samples.
    const auto bend_point = [&](std::size_t i, Fixed amount, Fixed fraction) -> std::optional<Vec3> {
        const auto& initial = ships[i].path->nodes.front();
        const auto& goal = ships[i].path->nodes.back().position;
        const auto d = minus3(calc, goal, initial.position);
        const auto length = calc.length(d.x, d.y);
        if (!length.raw()) return std::nullopt;
        const auto side = calc.div(ships[i].offset.y.raw() < 0 ? calc.neg(amount) : amount, length);
        return Vec3{calc.add(initial.position.x, calc.sub(calc.mul(d.x, fraction), calc.mul(d.y, side))),
            calc.add(initial.position.y, calc.add(calc.mul(d.y, fraction), calc.mul(d.x, side))), initial.position.z};
    };
    const auto bend = [&](std::size_t i, Fixed amount, Fixed fraction, Fixed pace, bool spread = false) -> std::optional<MotionState> {
        auto path = *ships[i].path;
        const auto goal = path.nodes.back().position;
        const auto initial = path.nodes.front();
        auto& nodes = path.nodes;
        nodes.resize(1);
        const auto& limits = ships[i].limits;
        const auto cap = calc.mul(limits.max_speed, ratio(49, 50));
        const auto turn = calc.mul(limits.rate_of_turn, ratio(99, 100));
        const auto floor = limits.turning_floor.raw() ? limits.turning_floor : ratio(1, 10);
        const auto speed = calc.mul(limits.max_speed, std::max(floor, pace));
        if (turn.raw() <= 0 || speed.raw() <= 0 || speed > cap) return {};
        const auto radius = calc.div(calc.mul(speed, whole(360)), calc.mul(motion_detail::two_pi, turn));
        if (initial.speed != speed) {
            const auto dt = calc.div(calc.abs(calc.sub(initial.speed, speed)),
                initial.speed < speed ? limits.acceleration : limits.deceleration);
            const auto distance = calc.mul(dt, calc.mul(half, calc.add(initial.speed, speed)));
            const auto h = motion_detail::heading(calc, initial.yaw);
            auto p = initial.position;
            p.x = calc.add(p.x, calc.mul(distance, h.x));
            p.y = calc.add(p.y, calc.mul(distance, h.y));
            if (dt.raw() > 0) nodes.push_back({calc.add(initial.frame, dt), p, initial.yaw, speed});
        }
        const auto leg = [&](Vec3 target, Fixed exit_speed) {
            const auto from = nodes.back();
            const auto d = minus3(calc, target, from.position);
            if (!d.x.raw() && !d.y.raw()) return false;
            const auto bearing = calc.atan2_deg(d.y, d.x);
            const auto diff = clamp180(calc.sub(bearing, from.yaw));
            if (calc.abs(diff) > ratio(1, 1000)) {
                // On an exact reversal prefer the searched side of approach.
                // Flipping the tangent can send a slow ship back through the
                // neighbouring column on its very next order.
                const auto arrival = clamp180(calc.sub(ships[i].path->nodes.back().yaw, from.yaw));
                const bool clockwise = spread && calc.abs(diff) >= whole(170) ? ships[i].offset.y.raw() > 0
                    : !amount.raw() && calc.abs(diff) >= whole(179) ? arrival.raw() > 0 : diff.raw() < 0;
                const auto r = clockwise ? calc.neg(radius) : radius;
                const auto h = motion_detail::heading(calc, from.yaw);
                const auto cx = calc.sub(from.position.x, calc.mul(r, h.y));
                const auto cy = calc.add(from.position.y, calc.mul(r, h.x));
                const auto x = calc.sub(target.x, cx), y = calc.sub(target.y, cy);
                const auto square = calc.sub(calc.dot(x, y, x, y), calc.mul(r, r));
                if (square.raw() <= 0) return false;
                const auto tangent = calc.add(calc.atan2_deg(y, x), calc.atan2_deg(r, calc.sqrt(square)));
                auto angle = clamp180(calc.sub(tangent, from.yaw));
                if (r.raw() < 0 && angle.raw() > 0) angle = calc.sub(angle, whole(360));
                if (r.raw() > 0 && angle.raw() < 0) angle = calc.add(angle, whole(360));
                if (calc.abs(angle) > whole(270)) return false;
                const auto pieces = 1 + calc.abs(angle).raw() / (8 * Fixed::scale);
                for (std::int64_t n = 1; n <= pieces; ++n) {
                    const auto step = calc.mul(angle, ratio(n, pieces));
                    const auto yaw = clamp180(calc.add(from.yaw, step));
                    const auto axis = motion_detail::heading(calc, yaw);
                    const auto frame = calc.add(from.frame, calc.div(calc.abs(step), turn));
                    if (frame <= nodes.back().frame) return false;
                    nodes.push_back({frame, {calc.add(cx, calc.mul(r, axis.y)), calc.sub(cy, calc.mul(r, axis.x)),
                        from.position.z}, yaw, speed});
                }
            }
            const auto straight = motion_detail::plan_straight(calc, limits, nodes.back(), target, cap, exit_speed);
            if (!straight.count) return false;
            nodes.insert(nodes.end(), straight.nodes, straight.nodes + straight.count);
            return calc.ok();
        };
        if (amount.raw()) {
            const auto point = bend_point(i, amount, fraction);
            if (!point || !leg(*point, speed)) return {};
        }
        if (!leg(goal, {})) return {};
        motion_detail::split_long_legs(calc, nodes);
        if (!calc.ok()) return {};
        return path;
    };

    // When just two tracks touch, a slower traversal of the shorter
    // searched path can be enough. Scaling time and inverse speed preserves
    // every Hermite tangent. A rolling launch must keep its initial speed.
    std::size_t shorter = count;
    const auto first_pair = touched;
    if (std::count(touched.begin(), touched.end(), true) == 2) {
        Fixed shortest{};
        for (auto i : order) if (touched[i] && !ships[i].path->nodes.front().speed.raw()) {
            const auto& nodes = ships[i].path->nodes;
            const auto distance = length3(calc, minus3(calc, nodes.back().position, nodes.front().position));
            if (shorter == count || distance < shortest) {
                shortest = distance;
                shorter = i;
            }
        }
    }
    // If a pair in separate columns cuts across the inside of a wheel,
    // a faster, wider arc on the longer route can clear the other ship.
    // Keep the rate of turn fixed and the other route untouched.
    struct Trial { Fixed scale, fraction, pace; bool both; Fixed stretch{}; bool shorten{}; };
    const auto one = whole(1);
    const auto fast = ratio(19, 20);
    const auto medium = ratio(3, 5);
    const auto third = ratio(1, 3);
    Trial trials[] = {
        {quarter, half, medium, false}, {calc.neg(quarter), half, medium, false},
        {half, third, fast, false}, {one, third, fast, false}, {ratio(5, 4), third, fast, false},
        {ratio(3, 2), third, fast, false}, {whole(2), third, fast, false},
        {one, third, medium, false}, {ratio(3, 2), third, medium, false},
        {one, third, fast, true}, {ratio(5, 4), third, fast, true},
        {one, half, fast, true}, {ratio(5, 4), half, fast, true},
        {ratio(3, 2), third, fast, true}, {whole(2), third, fast, true},
        {ratio(5, 2), third, fast, true}, {whole(2), quarter, medium, true},
        {ratio(3, 2), half, medium, true}, {whole(2), half, medium, true},
        // If clearance cost more than a quarter of the trip, try a later
        // bend for a steep approach past the leader's bow on a shorter path.
        {ratio(4, 3), half, fast, false, {}, true}, {ratio(7, 5), half, fast, false, {}, true},
        {ratio(3, 2), half, fast, false, {}, true}, {ratio(8, 5), half, fast, false, {}, true},
        {ratio(7, 5), half, fast, true, {}, true}, {ratio(3, 2), half, fast, true, {}, true},
        {ratio(8, 5), half, fast, true, {}, true}, {ratio(9, 5), third, fast, true, {}, true},
        {{}, {}, ratio(7, 50), false}, {{}, {}, ratio(9, 50), false},
        {{}, {}, ratio(11, 50), false}, {{}, {}, quarter, false},
        {{}, {}, ratio(3, 10), false}, {{}, {}, third, false},
        {{}, {}, {}, false, ratio(21, 20)}, {{}, {}, {}, false, ratio(11, 10)},
        {{}, {}, {}, false, ratio(6, 5)}, {{}, {}, {}, false, ratio(5, 4)},
        {{}, {}, {}, false, ratio(3, 2)}, {{}, {}, {}, false, whole(2)}};
    // If just one pair crosses between columns, try the six one-ship
    // arcs first. They leave every other trajectory unchanged. Only a
    // failed arc search needs to open up the neighbouring columns.
    const bool across_columns = shorter != count
        && std::none_of(shift.begin(), shift.end(), [](Fixed s) { return s.raw() != 0; });
    if (across_columns) {
        const auto arcs = std::find_if(std::begin(trials), std::end(trials), [](Trial t) { return !t.scale.raw(); });
        const auto delays = std::find_if(arcs, std::end(trials), [](Trial t) { return t.stretch.raw(); });
        std::rotate(std::begin(trials), arcs, delays);
    }
    // A compact column of identical ships can spread about its centre
    // instead of pushing the last ship out by several full diameters.
    const bool uniform = !reused && count >= 3 && std::all_of(ships.begin(), ships.end(), [&](const auto& ship) {
        return ship.limits == ships.front().limits && ship.hull == ships.front().hull
            && !ship.path->nodes.front().speed.raw() && ship.offset.y.raw();
    });
    if (uniform) {
        std::vector<MotionState> paths;
        Fixed last{};
        for (std::size_t i = 0; i < count; ++i) {
            if (touched[i]) {
                const auto rank = calc.div(shift[i], calc.add(room[i], room[i]));
                const auto lane = calc.mul(calc.add(rank, half), calc.mul(ships[i].hull.y, ratio(11, 4)));
                const auto amount = calc.sub(lane, calc.abs(ships[i].offset.y));
                auto path = bend(i, amount, half, {}, true);
                if (!path) break;
                paths.push_back(std::move(*path));
            } else paths.push_back(*ships[i].path);
            last = std::max(last, paths.back().nodes.back().frame);
        }
        const auto ticks = (last.raw() - start.raw()) / Fixed::scale + 2;
        if (paths.size() == count && ticks > 0 && ticks <= 2048 && calc.ok()) {
            for (std::size_t i = 0; i < count; ++i) if (touched[i]) {
                const auto scale = calc.div(calc.sub(last, start), calc.sub(paths[i].nodes.back().frame, start));
                for (auto& node : paths[i].nodes) {
                    node.frame = calc.add(start, calc.mul(calc.sub(node.frame, start), scale));
                    node.speed = calc.div(node.speed, scale);
                }
            }
            // Tight lanes need the actual boxes, including on the ticks
            // between padded samples. Stop at the first contact.
            const auto model = curves([&](std::size_t i) -> const MotionState& { return paths[i]; });
            bool clear = inside(paths);
            for (std::int64_t k = 0; k < ticks && clear && calc.ok(); ++k) {
                // Check the crossing first, then alternate out to both ends.
                if (!work.reserve(count + count * (count - 1) / 2)) return Result::success(false);
                const auto n = ticks / 2 + (k % 2 ? -(k + 1) / 2 : k / 2);
                const auto tick = static_cast<std::uint64_t>(start.raw() / Fixed::scale + n);
                std::array<std::optional<Vec2>, FleetPassBudget::member_limit> approx{};
                std::array<std::optional<PathNode>, FleetPassBudget::member_limit> poses{};
                for (std::size_t i = 0; i < count && clear; ++i) {
                    approx[i] = estimate(calc, model[i], tick);
                    for (std::size_t j = 0; j < i; ++j) {
                        const auto radius = calc.add(room[i], room[j]);
                        if (disjoint(calc, approx[i], approx[j], radius)) continue;
                        if (!poses[i]) poses[i] = at(paths[i], tick);
                        if (!poses[j]) poses[j] = at(paths[j], tick);
                        if (!poses[i] || !poses[j]) { clear = false; break; }
                        const auto d = minus3(calc, poses[i]->position, poses[j]->position);
                        if (calc.abs(d.x) > radius || calc.abs(d.y) > radius) continue;
                        if (gap(calc, i, *poses[i], j, *poses[j]) < whole(1)) { clear = false; break; }
                    }
                }
            }
            if (clear && calc.ok()) best = std::move(paths);
        }
    }
    // Bound the candidate grid separately from work actually performed.
    // Early rejection saves time but must not unlock extra shortening
    // attempts that would change the chosen path on the following order.
    auto grid = work.remaining;
    std::vector<bool> tried_straight;
    Fixed earliest{};
    if (best.empty()) for (const auto trial : trials) {
        if (trial.shorten && (best.empty() || calc.sub(earliest, start) <= calc.mul(duration, ratio(5, 4)))) continue;
        const bool widen = !trial.scale.raw() && !trial.stretch.raw();
        if (widen && shorter == count) continue;
        if (across_columns && !widen && !best.empty()) break;
        // With no lateral shift the two-sided trials all use the same
        // speed and ignore the fraction. Retry only after membership changes.
        if (trial.both && std::none_of(shift.begin(), shift.end(), [](Fixed s) { return s.raw() != 0; })) {
            if (tried_straight == touched) continue;
            tried_straight = touched;
        }
        if (trial.stretch.raw() && (shorter == count || !best.empty())) break;
        std::vector<MotionState> paths;
        if ((corridor.lower || corridor.upper) && trial.scale.raw()) {
            bool outside = false;
            for (std::size_t i = 0; i < count; ++i) if (shift[i].raw()) {
                if (!work.reserve(1)) return Result::success(false);
                const auto point = bend_point(i, calc.mul(shift[i], trial.scale), trial.fraction);
                if (!point) { outside = true; break; }
                const auto across = calc.dot(point->x, point->y, corridor.normal.x, corridor.normal.y);
                if ((corridor.lower && calc.sub(across, room[i]) <= *corridor.lower)
                    || (corridor.upper && calc.add(across, room[i]) >= *corridor.upper)) {
                    outside = true;
                    break;
                }
            }
            if (outside) continue;
        }
        std::vector<unsigned char> changed(count);
        Fixed last{};
        for (std::size_t i = 0; i < count; ++i) {
            changed[i] = widen ? first_pair[i] && i != shorter : touched[i] && (shift[i].raw() || trial.both);
            if (trial.stretch.raw()) {
                paths.push_back(*ships[i].path);
                changed[i] = i == shorter;
                if (changed[i]) for (auto& node : paths.back().nodes) {
                    node.frame = calc.add(start, calc.mul(calc.sub(node.frame, start), trial.stretch));
                    node.speed = calc.div(node.speed, trial.stretch);
                }
            } else if (changed[i]) {
                const auto pace = widen || shift[i].raw() ? trial.pace : Fixed{};
                auto path = bend(i, calc.mul(shift[i], trial.scale), trial.fraction, pace);
                if (!path) break;
                paths.push_back(std::move(*path));
            } else paths.push_back(*ships[i].path);
            last = std::max(last, paths.back().nodes.back().frame);
        }
        if (paths.size() != count) continue;
        // The clearance pass skips unchanged pairs. A wheel can cut across
        // another column even when no within-column shift was assigned.
        if (std::any_of(contacts.begin(), contacts.end(), [&](const auto& pair) {
                return !changed[pair.first] && !changed[pair.second];
            })) continue;
        if (!calc.ok()) return Result::success(false);
        if (!best.empty() && last >= earliest) continue;
        if (!inside(paths)) continue;
        const auto span = calc.sub(last, start);
        constexpr int checks = steps * 4;
        const auto window = whole(span.raw() / Fixed::scale / checks + 2);
        std::vector<Fixed> padding, motion, peaks;
        const auto model = curves([&](std::size_t i) -> const MotionState& { return paths[i]; }, &peaks);
        for (std::size_t i = 0; i < count; ++i) {
            const auto travel = calc.mul(peaks[i], calc.mul(window, half));
            padding.push_back(calc.add(calc.add(room[i], whole(1)), travel));
            const auto sweep = calc.div(calc.mul(calc.mul(room[i], ships[i].limits.rate_of_turn),
                motion_detail::two_pi), whole(360));
            motion.push_back(calc.add(calc.add(whole(1), travel), calc.mul(sweep, calc.mul(window, half))));
        }
        if (!calc.ok()) return Result::success(false);
        std::array<bool, checks + 1> clear{};
        std::array<std::size_t, checks + 1> additional{};
        const auto per_sample = count + count * (count - 1) / 2;
        auto batch = clear.size() * per_sample;
        // Keep enough room to check the winner against the world before
        // spending the rest on optional attempts to shorten the trip.
        if (trial.shorten && std::min(work.remaining, grid) < batch + count * clear.size()) break;
        if (batch > grid) break;
        grid -= batch;
        const auto sample = [&](std::size_t index) {
            const auto tick = tick_at(span, static_cast<int>(index), checks);
            math::TrigCache headings;
            Calc local(&headings);
            std::array<std::optional<Vec2>, FleetPassBudget::member_limit> approx{};
            std::array<std::optional<PathNode>, FleetPassBudget::member_limit> positions{};
            for (std::size_t i = 0; i < count; ++i) {
                approx[i] = estimate(local, model[i], tick);
                if (!approx[i] || local.abs(paths[i].start_position.z) > whole(max_motion_coordinate)
                    || local.abs(approx[i]->x) >= whole(max_motion_coordinate - 1)
                    || local.abs(approx[i]->y) >= whole(max_motion_coordinate - 1)) {
                    positions[i] = at(paths[i], tick);
                    if (!positions[i] || !motion_detail::within_coordinates(positions[i]->position)) return;
                }
                for (std::size_t j = 0; j < i; ++j) {
                    if (!changed[i] && !changed[j]) continue;
                    const auto reach = local.add(padding[i], padding[j]);
                    if (disjoint(local, approx[i], approx[j], reach)) continue;
                    if (!positions[i]) positions[i] = at(paths[i], tick);
                    if (!positions[j]) positions[j] = at(paths[j], tick);
                    if (!positions[i] || !positions[j]) return;
                    const auto& p = positions[i]->position;
                    const auto& q = positions[j]->position;
                    const auto dx = local.abs(local.sub(p.x, q.x)), dy = local.abs(local.sub(p.y, q.y));
                    if (dx > reach || dy > reach || local.length(dx, dy) > reach) continue;
                    const auto separation = gap(local, i, *positions[i], j, *positions[j]);
                    if (separation > local.add(motion[i], motion[j])) continue;
                    if (!separation.raw() && touched[i] != touched[j]) additional[index] = 1 + (touched[i] ? j : i);
                    return;
                }
            }
            clear[index] = local.ok();
        };
        // A single witness rejects a bend unless we still need the full
        // set of newly touched ships. Visit the middle and then dyadic
        // subdivisions first. Charge each serial sample as it runs, then
        // reserve the rest of the batch before launching any workers.
        if (!trial.both || !best.empty() || std::find(touched.begin(), touched.end(), false) == touched.end()) {
            bool rejected = false;
            for (int stride = checks / 2; stride >= 8 && !rejected; stride /= 2) {
                for (int k = stride; k < checks; k += 2 * stride) {
                    const auto index = static_cast<std::size_t>(k);
                    if (!work.reserve(per_sample)) return Result::success(false);
                    batch -= per_sample;
                    sample(index);
                    if (!clear[index]) { rejected = true; break; }
                }
            }
            if (rejected) continue;
        }
        if (!work.reserve(batch)) break;
        const auto checked = executor.execute_phase("fleet-passing", clear.size(), [&](std::size_t index) {
            if (!clear[index]) sample(index);
        });
        if (!checked) return Result::failure(checked.error());
        if (std::find(clear.begin(), clear.end(), false) != clear.end()) {
            // A proposed pass can create a new contact with a third ship.
            // Include it only after witnessing an actual box overlap.
            if (best.empty() && trial.both) {
                for (auto id : additional) if (id) touched[id - 1] = true;
                assign_lanes();
            }
            continue;
        }
        best = std::move(paths);
        earliest = last;
        if (last <= finish) break;
    }
    if (best.empty() || !calc.ok()) return Result::success(false);

    // Check only the winning candidate against outsiders. Reuse the same
    // window index for all samples in an unchanged view. A later group
    // gets a fresh view after the updated predictions are submitted.
    pathfind_detail::Boxes index;
    index.pair_budget = &work.remaining;
    auto box = bounds(best.front(), calc.add(room.front(), whole(2))).front();
    for (std::size_t i = 0; i < count; ++i) {
        for (const auto& piece : bounds(best[i], calc.add(room[i], whole(2)))) {
            box.left = std::min(box.left, piece.left);
            box.right = std::max(box.right, piece.right);
            box.bottom = std::min(box.bottom, piece.bottom);
            box.top = std::max(box.top, piece.top);
        }
    }
    if (!work.remaining || !calc.ok() || !motion_detail::within_coordinates({box.left, box.bottom, {}})
        || !motion_detail::within_coordinates({box.right, box.top, {}})) return Result::success(false);
    const auto nearby = [&](const TrackedLeaf& leaf) {
        const auto r = calc.add(whole(1), std::max(leaf.x_extent, leaf.y_extent));
        if (calc.add(std::max(leaf.start.y, leaf.end.y), r) < box.bottom
            || calc.sub(std::min(leaf.start.y, leaf.end.y), r) > box.top
            || calc.add(std::max(leaf.start.x, leaf.end.x), r) < box.left
            || calc.sub(std::min(leaf.start.x, leaf.end.x), r) > box.right) return false;
        return !std::binary_search(ids.begin(), ids.end(), leaf.entity);
    };
    bool query = world.statics && !world.statics->empty();
    if (world.map_bounds && (box.left < world.map_bounds->min_x || box.right > world.map_bounds->max_x
        || box.bottom < world.map_bounds->min_y || box.top > world.map_bounds->max_y)) query = true;
    for (const auto* layer : world.layers) {
        if (!layer || query) continue;
        for (const auto& window : layer->windows) {
            if (!work.reserve(window.size())) return Result::success(false);
            if (std::any_of(window.begin(), window.end(), nearby)) { query = true; break; }
        }
    }
    if (!calc.ok()) return Result::success(false);
    if (query) for (std::size_t i = 0; i < count; ++i) {
        if (best[i].nodes == ships[i].path->nodes) continue;
        constexpr int checks = steps * 4;
        if (!work.reserve(checks + 1)) return Result::success(false);
        const auto span = calc.sub(best[i].nodes.back().frame, start);
        const auto margin = calc.mul(whole(span.raw() / Fixed::scale / checks + 2), half);
        const auto error = calc.add(whole(1), calc.mul(speed_bound(best[i]), margin));
        const auto padding = calc.add(room[i], error);
        for (int k = 0; k <= checks; ++k) {
            const auto tick = tick_at(span, k, checks);
            const auto pose = at(best[i], tick);
            if (!pose) return Result::success(false);
            const auto now = whole(static_cast<std::int64_t>(tick));
            const Vec2 p{pose->position.x, pose->position.y};
            if (world.map_bounds && (calc.sub(p.x, error) < world.map_bounds->min_x
                || calc.add(p.x, error) > world.map_bounds->max_x || calc.sub(p.y, error) < world.map_bounds->min_y
                || calc.add(p.y, error) > world.map_bounds->max_y)) return Result::success(false);
            LinearQuery path_query{p, p, std::max(start, calc.sub(now, margin)), calc.add(now, margin),
                {one, {}}, padding, padding, ships[i].id, ids};
            const auto hits = pathfind_detail::find_dual_collision(index, world, ships[i].layer, path_query, static_bonus);
            if (!hits || hits.value() || !calc.ok()) return Result::success(false);
        }
    }
    if (!reused) {
        work.previous.clear();
        for (std::size_t i = 0; i < count; ++i) {
            const auto& ship = ships[i];
            work.previous.push_back({ship.limits, ship.offset, ship.hull, ship.sweep, ship.centre, ship.path->nodes, best[i].nodes});
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (best[i].nodes == ships[i].path->nodes) continue;
        if (auto* probe = pathfind_detail::installed_probe.load(std::memory_order_acquire))
            probe->fleet_passed(ships[i].id, best[i].nodes.front().frame, best[i].nodes.back().frame);
        ships[i].path->nodes = std::move(best[i].nodes);
    }
    return Result::success(true);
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
        std::vector<ParkingSlot> placed;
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
            const auto axis = member.parking ? pathfind_detail::parking_heading(calc,
                {member.position.x, member.position.y}, {slot.x, slot.y}, member.parking_yaw, member.yaw) : Vec2{};
            placed.push_back({slot, member.occupation_radius, member.parking_side, axis});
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
