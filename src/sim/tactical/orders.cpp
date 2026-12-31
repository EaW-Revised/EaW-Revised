#include "orders_internal.hpp"

#include "pathfind_internal.hpp"
#include "eawr/sim/tactical/space.hpp"

#include <algorithm>

namespace eawr::sim::tactical::detail {

namespace {

using math::Fixed;
using motion_detail::whole;

// OR-05: the slot radius is 0.9 times the approach distance, rounded once to Q24.
constexpr Fixed slot_fraction = Fixed::from_raw(15099494);
// OR-07: FoC treats a quadratic coefficient below 0.0001 (units per frame, squared) as zero.
constexpr Fixed linear_threshold = Fixed::from_raw(1678);
// OR-28 (debug build, code constants): pi, the spacing factor 1.02, the distance the first ring is clipped from and the
// extra step between rings.
constexpr Fixed half_turn = Fixed::from_raw(52707179);
constexpr Fixed slot_spacing = Fixed::from_raw(17112760);
constexpr Fixed first_ring = whole(100000);
constexpr Fixed ring_step = whole(200);

} // namespace

Fixed approach_distance(const bool guard, const std::optional<Fixed>& attack_distance, const Fixed guard_range) noexcept {
    const auto distance = attack_distance && attack_distance->raw() > 0 ? *attack_distance : Fixed{};
    return guard ? std::min(distance, guard_range) : distance;
}

std::uint64_t prediction_frame(const std::uint64_t frame, const math::Vec3& unit, const Fixed max_speed,
    const math::Vec3& target, const Fixed target_yaw, const Fixed target_speed, const Fixed minimum_range) {
    if (max_speed.raw() <= 0) return frame;
    motion_detail::Calc calc;
    // D, the target's offset, and V, its velocity along its facing (OR-07). FoC's quadratic in the
    // meeting time t, |D + V t| = s t, is solved here in units of the distance: with u = D / s,
    // w = V / s, L = |u| and t = L tau, (|w|^2 - 1) tau^2 + 2 (u / L . w) tau + 1 = 0, so no term
    // grows with the square of the distance.
    const math::Vec3 offset{calc.sub(target.x, unit.x), calc.sub(target.y, unit.y), calc.sub(target.z, unit.z)};
    const math::Vec3 velocity{calc.mul(calc.cos_deg(target_yaw), target_speed),
                              calc.mul(calc.sin_deg(target_yaw), target_speed), Fixed{}};
    const auto quadratic_real = calc.sub(calc.add(calc.mul(velocity.x, velocity.x), calc.mul(velocity.y, velocity.y)),
                                         calc.mul(max_speed, max_speed));
    const math::Vec3 u{calc.div(offset.x, max_speed), calc.div(offset.y, max_speed), calc.div(offset.z, max_speed)};
    const auto length = calc.length(u);
    if (!calc.ok() || length.raw() <= 0) return frame;
    const auto wx = calc.div(velocity.x, max_speed);
    const auto wy = calc.div(velocity.y, max_speed);
    const auto a = calc.sub(calc.add(calc.mul(wx, wx), calc.mul(wy, wy)), whole(1));
    const auto b = calc.mul(whole(2), calc.add(calc.mul(calc.div(u.x, length), wx), calc.mul(calc.div(u.y, length), wy)));
    if (!calc.ok()) return frame;
    std::optional<Fixed> tau;
    if (calc.abs(quadratic_real) >= linear_threshold) {
        const auto discriminant = calc.sub(calc.mul(b, b), calc.mul(whole(4), a));
        if (!calc.ok() || discriminant.raw() < 0) return frame;
        const auto twice_a = calc.mul(whole(2), a);
        if (discriminant.raw() == 0) {
            tau = calc.div(calc.neg(b), twice_a);
        } else {
            const auto root = calc.sqrt(discriminant);
            const auto first = calc.div(calc.add(calc.neg(b), root), twice_a);
            const auto second = calc.div(calc.sub(calc.neg(b), root), twice_a);
            const auto larger = std::max(first, second);
            const auto smaller = std::min(first, second);
            if (larger.raw() < 0) return frame;
            tau = smaller.raw() > 0 ? smaller : larger;
        }
    } else if (b.raw() != 0) {
        tau = calc.div(whole(-1), b);
    }
    if (!tau || !calc.ok() || tau->raw() < 0) return frame;
    auto meet = calc.mul(*tau, length);
    if (meet.raw() > 0) {
        // Brought forward by the fraction of the distance the approach does not need to fly.
        const auto distance = calc.length(offset);
        if (distance.raw() <= 0 || minimum_range > distance) {
            meet = Fixed{};
        } else {
            meet = std::max(Fixed{}, calc.sub(meet, calc.div(calc.mul(meet, minimum_range), distance)));
        }
    }
    if (!calc.ok()) return frame;
    return frame + static_cast<std::uint64_t>(meet.raw() / Fixed::scale);
}

core::Result<math::Vec3> approach_slot(const math::Vec3& unit, const math::Vec3& predicted, const Fixed approach) {
    motion_detail::Calc calc;
    const auto dx = calc.sub(unit.x, predicted.x);
    const auto dy = calc.sub(unit.y, predicted.y);
    const auto length = calc.length(dx, dy);
    if (!calc.ok()) return core::Result<math::Vec3>::failure(calc.error("approach slot"));
    if (length.raw() == 0) return core::Result<math::Vec3>::success(predicted);
    const auto radius = calc.mul(approach, slot_fraction);
    math::Vec3 slot{calc.add(predicted.x, calc.div(calc.mul(dx, radius), length)),
                    calc.add(predicted.y, calc.div(calc.mul(dy, radius), length)), predicted.z};
    if (!calc.ok()) return core::Result<math::Vec3>::failure(calc.error("approach slot"));
    return core::Result<math::Vec3>::success(slot);
}

core::Result<math::Vec3> place_offset(const math::Vec3& place, const math::Vec3& target) {
    motion_detail::Calc calc;
    const math::Vec3 offset{calc.sub(place.x, target.x), calc.sub(place.y, target.y), calc.sub(place.z, target.z)};
    if (!calc.ok()) return core::Result<math::Vec3>::failure(calc.error("approach place"));
    return core::Result<math::Vec3>::success(offset);
}

core::Result<math::Vec3> offset_place(const math::Vec3& target, const math::Vec3& offset) {
    motion_detail::Calc calc;
    const math::Vec3 place{calc.add(target.x, offset.x), calc.add(target.y, offset.y), calc.add(target.z, offset.z)};
    if (!calc.ok()) return core::Result<math::Vec3>::failure(calc.error("approach place"));
    return core::Result<math::Vec3>::success(place);
}

bool lost_target_reached(const math::Vec3& at, const math::Vec3& place) noexcept {
    return strictly_within_range(at, place, math::Fixed::from_raw(lost_sight_reach * math::Fixed::scale), RangeMetric::planar);
}

core::Result<std::optional<math::Vec3>> open_approach_slot(const math::Vec3& slot, const math::Vec3& centre,
    const math::Vec3& target, const math::Vec3& position, const Fixed occupation, const AvoidanceRules& rules,
    const Footprint& footprint, const CollisionWorld& world, const EntityId entity, const std::uint64_t frame,
    const bool through_hazards, std::uint32_t* const candidates) {
    using Result = core::Result<std::optional<math::Vec3>>;
    if (candidates != nullptr) *candidates = 0;
    if (frame > max_ticks) return Result::success(std::nullopt);
    motion_detail::Calc calc;
    const auto dx = calc.sub(slot.x, centre.x);
    const auto dy = calc.sub(slot.y, centre.y);
    const auto reach = calc.length(dx, dy);
    if (!calc.ok()) return Result::failure(calc.error("open approach slot"));
    // A ring whose half circumference is shorter than the occupation radius holds no slot, and no later ring is wider.
    if (reach.raw() <= 0 || occupation > calc.mul(reach, half_turn)) return Result::success(std::nullopt);
    const math::Vec2 direction{calc.div(dx, reach), calc.div(dy, reach)};
    // OR-28: the endpoint filter and every arc see the same tracking views for this search.
    pathfind_detail::Boxes boxes;
    const auto filter = pathfind_detail::movement_collision_filter(
        boxes, world, footprint, entity, frame, position, target, through_hazards);
    if (!filter) return Result::failure(filter.error());

    LinearQuery query;
    query.start_frame = whole(static_cast<std::int64_t>(frame));
    query.end_frame = whole(std::int64_t{1} << 32);
    query.facing = {whole(1), Fixed{}};
    query.ignore = entity;
    std::optional<core::Diagnostic> failed;
    // One arc of the ring at the signed distance `ring` (positive on the unit's side): the direct line, then alternately
    // left and right of it in growing steps while the angle stays under `limit` degrees.
    const auto arc = [&](const Fixed ring, const Fixed extent, const std::int64_t step, const Fixed limit) -> std::optional<math::Vec3> {
        query.parking = footprint.parking_room.raw() > 0;
        query.x_extent = query.y_extent = query.parking ? footprint.parking_room : extent;
        const auto rx = calc.mul(direction.x, ring);
        const auto ry = calc.mul(direction.y, ring);
        for (std::int64_t index = 0; calc.ok(); ++index) {
            const auto offset = whole((index + 1) / 2 * step);
            if (offset >= limit) break;
            const auto degrees = index % 2 == 0 ? calc.neg(offset) : offset;
            const auto cosine = calc.cos_deg(degrees);
            const auto sine = calc.sin_deg(degrees);
            // The first ring's direct point is the nominal slot itself, free of the rounding of its rotation.
            const math::Vec3 candidate = index == 0 && ring == reach ? slot : math::Vec3{
                calc.add(centre.x, calc.sub(calc.mul(rx, cosine), calc.mul(ry, sine))),
                calc.add(centre.y, calc.add(calc.mul(rx, sine), calc.mul(ry, cosine))), slot.z};
            if (!calc.ok()) break;
            // Only pass destinations the motion planner can represent.
            constexpr auto bound = motion_detail::coordinate_limit_raw;
            if (candidate.x.raw() < -bound || candidate.x.raw() > bound
                || candidate.y.raw() < -bound || candidate.y.raw() > bound) continue;
            query.start = query.end = {candidate.x, candidate.y};
            if (query.parking) {
                query.parking_side = footprint.parking_side;
                query.parking_facing = pathfind_detail::parking_heading(calc, {position.x, position.y}, query.start, {});
            }
            if (candidates != nullptr) ++*candidates;
            const auto collision = pathfind_detail::find_dual_collision(
                boxes, world, footprint.layer, query, rules.static_obstacle_bonus);
            if (!collision) { failed = collision.error(); return std::nullopt; }
            // A clear candidate off the map is not taken (MV-52).
            if ((collision.value() & filter.value()) == 0 && on_map(candidate.x, candidate.y, world.map_bounds)) return candidate;
        }
        return std::nullopt;
    };
    // The next ring inwards: one occupation radius nearer, or that far beyond the target once nothing nearer is left.
    const auto inward = [&](const Fixed ring) {
        const auto next = calc.sub(ring, occupation);
        return calc.abs(next) < occupation ? calc.neg(occupation) : next;
    };
    const auto degrees_step = [&](std::int64_t degrees) {
        return std::max<std::int64_t>(2, pathfind_detail::parking_step(calc, whole(degrees),
            footprint.parking_room, footprint.parking_side).trunc_to_integer());
    };
    auto ring = first_ring;
    Fixed widest{};
    while (calc.ok()) {
        auto next = ring;
        if (occupation <= calc.mul(std::min(reach, calc.abs(ring)), half_turn)) {
            const auto tried = std::min(inward(ring), reach);
            if (tried >= calc.neg(reach)) {
                const auto wide = calc.mul(occupation, slot_spacing);
                const auto limit = std::min(calc.atan2_deg(occupation, calc.abs(tried)), whole(90));
                const auto outer_step = degrees_step(4), inner_step = degrees_step(5);
                auto found = arc(tried, wide, outer_step, whole(90));
                if (!found && !failed) found = arc(tried, occupation, inner_step, limit);
                // The finer grid need not include an old angle. Finish this radius first.
                if (!found && !failed && outer_step != 4) found = arc(tried, wide, 4, whole(90));
                if (!found && !failed && inner_step != 5) found = arc(tried, occupation, 5, limit);
                if (failed) return Result::failure(*failed);
                if (!calc.ok()) break;
                if (found) return Result::success(found);
                next = inward(tried);
            }
        }
        ring = calc.sub(next, ring_step);
        widest = std::max(widest, ring);
        if (ring < calc.neg(widest)) return Result::success(std::nullopt);
    }
    return Result::failure(calc.error("open approach slot"));
}

} // namespace eawr::sim::tactical::detail
