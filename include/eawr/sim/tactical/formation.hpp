#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/pathfind.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstdint>
#include <span>
#include <vector>

// Group moves (#344, docs/behaviour/space-movement.md FM-01 to FM-12): FoC's
// space movement coordinator turns one move order for several ships into a destination per
// ship (its slot), a planning speed per ship and a staggered planning frame per ship. Pure
// functions of Q24 values: no clock, thread or host input.
namespace eawr::sim { class PartitionExecutor; }
namespace eawr::sim::tactical {

// A ship of a group move as the mapping sees it at the order's frame.
struct FormationMember {
    EntityId entity{};
    math::Vec3 position{};
    math::Fixed yaw{};              // degrees
    SpaceLayer layer{SpaceLayer::none};
    math::Fixed occupation_radius{}; // FM-04
    math::Fixed max_speed{};         // after the durability factor (MV-33)
    math::Fixed rate_of_turn{};      // degrees per frame
    math::Fixed soft_radius{};       // the footprint's soft radius (AV-19's query square)
    bool asteroid_damage{};          // WHZ-08a: behavior opt-in selects field avoidance
    bool through_hazards{};
    bool parking{};
    math::Vec2 hull{};
    math::Vec2 offset{};
    math::Fixed parking_side{};
    std::optional<math::Fixed> parking_yaw{};
    TypeId type_id{};               // DEV-66: only ships of one type exchange places
};

// One ship's part of a group move: where it goes, the maximum speed it plans with and the
// frames after the order's frame at which it plans (0: at once).
struct FormationSlot {
    EntityId entity{};
    math::Vec3 destination{};
    math::Fixed max_speed{};
    std::uint32_t delay{};
    friend constexpr bool operator==(const FormationSlot&, const FormationSlot&) noexcept = default;
};

// Scaled model half extents in fleet axes, independent of the selected planning box.
[[nodiscard]] math::Vec2 fleet_hull(const MotionTable& table, const Footprint& footprint);

// DEV-66. Input offsets are reusable when heading is present. The result is a common
// heading and local offsets. An empty heading requests the ordinary parking mapper.
[[nodiscard]] std::optional<math::Fixed> fleet_layout(std::span<FormationMember> members, math::Vec3 target,
    std::optional<math::Fixed> heading, std::optional<math::Fixed> final_yaw, const SpaceMovementRules& rules,
    bool* mirrored = nullptr, bool allow_mirror = true);

[[nodiscard]] PassingHull passing_hull(const MotionTable& table, const Footprint& footprint);

struct FleetPass {
    EntityId id{};
    MotionState* path{};
    MotionProfile limits{};
    SpaceLayer layer{};
    math::Vec2 offset{}, hull{};
    math::Fixed sweep{};
    math::Vec2 centre{};
};

// Count one pose or one pair check as one unit. Reserve whole parallel
// batches before dispatch so the same groups win on every worker count.
struct FleetPassBudget {
    static constexpr std::size_t member_limit = 24;
    static constexpr std::size_t per_tick = 250000;
    std::size_t remaining{per_tick};
    // Consecutive groups may differ only by a translation. Reuse an
    // internal clearance check, never the surrounding collision world.
    struct Route {
        MotionProfile limits{};
        math::Vec2 offset{}, hull{};
        math::Fixed sweep{};
        math::Vec2 centre{};
        std::vector<PathNode> original, adjusted;
    };
    std::vector<Route> previous{};
    std::size_t contacts{};
    bool reserve(std::size_t cost) {
        if (cost > remaining) { remaining = 0; return false; }
        remaining -= cost;
        return true;
    }
};

// Shared limits between parallel fleets ordered together, in world
// coordinates projected onto the normal to the new heading.
struct FleetCorridor {
    math::Vec2 normal{};
    std::optional<math::Fixed> lower{}, upper{};
};

// Bend contacting routes only if the passing corridors clear one another and the world.
[[nodiscard]] core::Result<bool> fleet_pass(const PartitionExecutor& executor,
    std::span<const FleetPass> ships, const CollisionWorld& world, math::Fixed static_bonus, FleetPassBudget* budget = nullptr,
    FleetCorridor corridor = {});
[[nodiscard]] math::Vec3 fleet_destination(math::Vec3 target, math::Vec2 offset, math::Fixed heading);
// The last returned node carries the absolute arrival frame. An empty
// result means the cap is infeasible on this curve.
[[nodiscard]] std::vector<PathNode> fleet_route_at_speed(const MotionState& path,
    const MotionProfile& limits, math::Fixed cap);
void pace_fleet_path(MotionState& path, const MotionProfile& limits, math::Fixed finish);

// FM-04 (research E344-07): the hard radius (the diagonal of the hard half extents) times
// OccupationRadiusCoefficientSpace plus the turn radius at `max_speed` times
// WaitOperatorSpeedCoefficient.
[[nodiscard]] core::Result<math::Fixed> occupation_radius(
    const Footprint& footprint, math::Fixed max_speed, math::Fixed rate_of_turn, const AvoidanceRules& rules);

// FM-06 (research E344-03): the time a ship needs to face and reach `target`.
[[nodiscard]] core::Result<math::Fixed> time_to_reach(const FormationMember& member, math::Vec3 target);

// FM-02 to FM-09: the slots of a group move ordered at `frame` towards `target`. `members`
// are the ships in command order, each in a dynamic layer; `world` holds the tracking layers
// and the static layer as they stand before any member plans. The result lists every member
// once, in the order the ships plan: layer by layer (capital, frigate, corvette, super
// capital), the front ship of each layer first. `rules` supplies the nearest open position's
// constants (AV-19).
[[nodiscard]] core::Result<std::vector<FormationSlot>> map_group_move(std::span<const FormationMember> members,
    math::Vec3 target, const CollisionWorld& world, std::uint64_t frame, const AvoidanceRules& rules);

} // namespace eawr::sim::tactical
