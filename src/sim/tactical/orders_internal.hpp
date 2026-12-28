#pragma once

#include "eawr/sim/math/math.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstdint>
#include <optional>

namespace eawr::sim::tactical {
struct AvoidanceRules;
struct CollisionWorld;
struct Footprint;
}

// Orders that send a unit towards another unit (#452, docs/behaviour/space-orders.md): the
// approach distance, the in-range tests, the intercept prediction and the approach slot. Pure
// Q24 functions of their arguments: the session gathers the inputs and plans the moves.
namespace eawr::sim::tactical::detail {

// OR-03, OR-04, OR-14: the unit's Targeting_Max_Attack_Distance (zero without one) plus the
// target's extent, which is not loaded and counts as zero (space weapon fire P-04); a guard takes
// at most the guard range. It is both the approach distance and the range the in-range tests use.
[[nodiscard]] math::Fixed approach_distance(
    bool guard, const std::optional<math::Fixed>& attack_distance, math::Fixed guard_range) noexcept;

// OR-07: the frame at which the unit, flying straight at `max_speed` (> 0), meets a target at
// `target` that flies along its facing `target_yaw` (degrees) at `target_speed`, brought forward
// by the part of the way `minimum_range` covers; `frame` itself when there is no meeting or a
// value leaves Q24.
[[nodiscard]] std::uint64_t prediction_frame(std::uint64_t frame, const math::Vec3& unit, math::Fixed max_speed,
    const math::Vec3& target, math::Fixed target_yaw, math::Fixed target_speed, math::Fixed minimum_range);

// OR-05: the approach slot, 0.9 times `approach` from `predicted` on the XY line towards `unit`,
// at the predicted position's height; `predicted` itself when the unit stands on its XY.
[[nodiscard]] core::Result<math::Vec3> approach_slot(
    const math::Vec3& unit, const math::Vec3& predicted, math::Fixed approach);

// WMV-13: a unit's place from the unit its order names, and that place from another position of it.
[[nodiscard]] core::Result<math::Vec3> place_offset(const math::Vec3& place, const math::Vec3& target);
[[nodiscard]] core::Result<math::Vec3> offset_place(const math::Vec3& target, const math::Vec3& offset);
// WMV-13, FO-03: an order on a lost target ends where the unit stands strictly less than 40 units from its place, in the
// plane (debug build, code constant; ships and squadrons alike).
inline constexpr std::int64_t lost_sight_reach = 40;
[[nodiscard]] bool lost_target_reached(const math::Vec3& at, const math::Vec3& place) noexcept;

// OR-28: the open point for the unit on the rings around the target, or none (the unit then keeps its place). `slot` is
// the nominal point (OR-05) on the first ring, `centre` the target's predicted position the rings are drawn around,
// `target` where the target is now (the hazard filter reads it and `position`, the unit's own place), `occupation` the
// unit's occupation radius (FM-04). Each ring is searched in steps of 4 degrees to a quarter turn with 1.02 times the
// occupation radius, then in steps of 5 degrees in a narrower arc with the radius itself; a blocked ring gives way to one
// nearer the target by the radius plus 200, and on to its far side. `candidates` counts the collision tests.
[[nodiscard]] core::Result<std::optional<math::Vec3>> open_approach_slot(const math::Vec3& slot,
    const math::Vec3& centre, const math::Vec3& target, const math::Vec3& position, math::Fixed occupation,
    const AvoidanceRules& rules, const Footprint& footprint, const CollisionWorld& world, EntityId entity,
    std::uint64_t frame, bool through_hazards, std::uint32_t* candidates = nullptr);

} // namespace eawr::sim::tactical::detail
