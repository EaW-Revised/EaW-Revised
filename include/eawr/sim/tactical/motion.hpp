#pragma once

#include "eawr/core/result.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/sim/tactical/squadron_table.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

// Single-ship space movement (P2-07, #70; docs/behaviour/space-movement.md): move orders,
// acceleration, turning, turning in place and stopping. Everything here is a pure function of
// Q24 values: no clock, thread or host input.
namespace eawr::sim::tactical {

// One unit type's movement: content that the setup's content identity names (for M2 the #65
// unit tables, units::motion_table), neither replay data nor state. Speeds are per logical
// frame and already include Object_Max_Speed_Multiplier_Space (MV-01).
struct MotionProfile {
    TypeId type_id{};
    math::Fixed max_speed{};              // units per frame
    math::Fixed acceleration{};           // units per frame, per frame
    math::Fixed deceleration{};           // units per frame, per frame
    math::Fixed rate_of_turn{};           // degrees per frame
    math::Fixed turn_in_place_slowdown{}; // TurnInPlaceSlowdown* of the type's space layer; 1 otherwise
    // Banking in turns (#351, BK-01): Max_Rate_Of_Roll (degrees per frame, scaled like the rate
    // of turn) and Bank_Turn_Angle (degrees). A zero bank angle never rolls.
    math::Fixed roll_rate{};
    math::Fixed bank_angle{};
    math::Fixed turning_floor{}; // Battle share of top speed, zero for AV-17.
    friend constexpr bool operator==(const MotionProfile&, const MotionProfile&) noexcept = default;
};

// gameconstants.xml scalars of the path shape.
struct MotionRules {
    math::Fixed arc_degrees{};        // 360 / MaxRotationsSpace: the turn of one arc step
    math::Fixed expansion_distance{}; // XYExpansionDistanceSpace: the planner's cell scale
    // #452 (docs/behaviour/space-orders.md OR-06, OR-14): MovementReevaluationFrameCount, the
    // frames between approach checks, and Space_Guard_Range. The unit tables read both from
    // gameconstants.xml (units::motion_table); these defaults are retail's absent-tag values
    // (debug-build read WGC-01, docs/behaviour/walks/game-constants-defaults.md), kept for tables
    // built by hand.
    std::uint32_t reevaluation_frames{10};
    math::Fixed guard_range{math::Fixed::from_raw(1000 * math::Fixed::scale)};
    std::uint32_t max_waypoints{}; // HCB-58: MaxWaypointsPerPath, any 32-bit value (-1 wraps to unlimited); unset synthetic tables cannot queue.
    // SMS-01: Object_Max_Speed_Multiplier_Space, which scales a script's speed override as it scales every type's Max_Speed
    // in the profiles above (retail's absent-tag value is 1).
    math::Fixed speed_multiplier{math::Fixed::from_raw(math::Fixed::scale)};
    friend constexpr bool operator==(const MotionRules&, const MotionRules&) noexcept = default;
};

// The tracking system's layers (#71, AV-01, research E71-12): FoC's space layer bits.
enum class SpaceLayer : std::uint8_t {
    none = 0,
    capital = 1,
    frigate = 2,
    corvette = 4,
    static_object = 8,
    super_capital = 32,
};

// How the tracking system and the path finder see a type (AV-05, research E71-15, E71-17 to
// E71-19). A ship (a type with a motion profile) is tracked in `layer` with the rectangle of
// its hard half extents; a SPACE_OBSTACLE type is tracked from spawn in `layer` as a square of
// `radius`. `radius` is also the searching ship's soft radius.
struct Footprint {
    TypeId type_id{};
    SpaceLayer layer{SpaceLayer::none};
    math::Fixed x_extent{};
    math::Fixed y_extent{};
    math::Fixed radius{};
    bool obstacle{};
    bool asteroid_field{};
    bool ion_storm{};
    bool nebula{};
    bool impassable_asteroid{};
    math::Vec2 obstacle_offset{}; // WHZ-05: raw XY, rotated by yaw without scale
    bool asteroid_damage{}; // WHZ-10: behavior opt-in, independent of the layer
    bool locomotor{};
    math::Fixed hull_sweep{}; // Scaled distance from pivot to hull.
    math::Fixed parking_room{}; // Bound for this battle only. Zero selects legacy placement.
    math::Fixed hull_side{};
    math::Fixed parking_side{};
    std::optional<math::Fixed> parking_yaw{};
    friend constexpr bool operator==(const Footprint&, const Footprint&) noexcept = default;
};

// gameconstants.xml scalars of the path finder and the tracking system (#71).
struct AvoidanceRules {
    math::Fixed max_rotations{};         // MaxRotationsSpace
    math::Fixed wait_speed{};            // WaitOperatorSpeedCoefficient
    math::Fixed wait_frames{};           // WaitOperatorBaseFrameTime
    math::Fixed wait_cost{};             // WaitOperatorCostCoefficient
    math::Fixed min_obstacle_cost{};     // MinObstacleCostSpace
    math::Fixed path_cost_coefficient{}; // CurrentPathCostCoefficientSpace
    math::Fixed occupation_radius{};     // OccupationRadiusCoefficientSpace
    math::Fixed failure_cutoff{};        // SpacePathFailureDistanceCutoffCoefficient
    math::Fixed failure_expansions{};    // SpacePathFailureMaxExpansionsCoefficient
    math::Fixed failure_rotation{};      // SpacePathFailureRotationExpansionIncrement
    math::Fixed failure_forward{};       // SpacePathFailureForwardExpansionIncrement
    std::uint32_t max_expansions{};      // SpacePathfindMaxExpansions
    std::uint32_t tries{};               // SpacePathingTries
    std::uint32_t tracking_interval{};   // SpaceObjectTrackingInterval: frames per window
    std::uint32_t tracking_windows{};    // SpaceObjectTrackingTreeCount
    math::Fixed destination_search_increment{}; // DestinationSearchRadiusIncrementSpace (#266)
    // Not FoC data: the path-search expansions a dynamic layer may start in one tick
    // (space-movement PC-07, #520). At least 1.
    std::uint64_t search_budget{1000};
    // Not FoC data (PC-08, #520): the frames from a sliced search's start to its landing, and the
    // expansions each of its slices may count before that. At least 1 each.
    std::uint64_t search_delay{4};
    std::uint64_t search_slice{1500};
    // HC-01: absent GameConstants values initialized by the debug build.
    std::uint32_t pathfind_frame_delay{2};
    math::Fixed static_obstacle_bonus{math::Fixed::from_raw(50 * math::Fixed::scale)};
    math::Fixed off_map_penalty{math::Fixed::from_raw(5 * math::Fixed::scale)}; // AV-22
    friend constexpr bool operator==(const AvoidanceRules&, const AvoidanceRules&) noexcept = default;
};

enum class SpaceRouteBox : std::uint8_t { file, off, missing_only, always };

struct SpaceMovementRules {
    SpaceRouteBox route_box{};
    bool parking_room{};
    math::Fixed parking_hull_factor{};
    math::Fixed parking_turning_factor{};
    bool keep_formation{};
    bool no_group_dodging{};
    bool formation_turns{};
    bool arrive_together{};
    bool slow_only_while_turning{};
    math::Fixed minimum_turning_speed{math::Fixed::from_raw((math::Fixed::scale + 5) / 10)};
    math::Fixed scatter_factor{math::Fixed::from_raw(3 * math::Fixed::scale)};
    math::Fixed sides{math::Fixed::from_raw((2 * math::Fixed::scale + 1) / 3)};
    friend bool operator==(const SpaceMovementRules&, const SpaceMovementRules&) = default;
};

// Only journaled movement edits use these bounds. Reset copies the exact battle entry.
[[nodiscard]] inline std::optional<SpaceMovementRules> movement_change(SpaceMovementRules rules,
    const SpaceMovementRules& initial, const BattleCheatPayload& edit) {
    if (edit.kind != BattleCheatKind::movement || edit.type > 100U * math::Fixed::scale) return {};
    const auto number = math::Fixed::from_raw(static_cast<std::int64_t>(edit.type));
    const bool on = edit.type != 0;
    switch (static_cast<MovementPart>(edit.value)) {
    case MovementPart::reset: if (on) return {}; return initial;
    case MovementPart::routebox:
        if (edit.type > static_cast<TypeId>(SpaceRouteBox::always)) return {};
        rules.route_box = static_cast<SpaceRouteBox>(edit.type);
        return rules;
    case MovementPart::hullfactor:
        if (number.raw() > 10 * math::Fixed::scale) return {};
        rules.parking_hull_factor = number;
        return rules;
    case MovementPart::turnfactor:
        if (number.raw() > 10 * math::Fixed::scale) return {};
        rules.parking_turning_factor = number;
        return rules;
    case MovementPart::minturnspeed:
        if (number.raw() < (math::Fixed::scale + 10) / 20 || number.raw() > math::Fixed::scale) return {};
        rules.minimum_turning_speed = number;
        return rules;
    case MovementPart::sides:
        if (number.raw() < math::Fixed::scale / 2 || number.raw() > math::Fixed::scale) return {};
        rules.sides = number;
        return rules;
    case MovementPart::scatter:
        if (number.raw() < math::Fixed::scale) return {};
        rules.scatter_factor = number;
        return rules;
    case MovementPart::parking: rules.parking_room = on; break;
    case MovementPart::formation: rules.keep_formation = on; break;
    case MovementPart::groupdodge: rules.no_group_dodging = !on; break;
    case MovementPart::formationturn: rules.formation_turns = on; break;
    case MovementPart::together: rules.arrive_together = on; break;
    case MovementPart::slowturn: rules.slow_only_while_turning = on; break;
    default: return {};
    }
    if (edit.type > 1) return {};
    return rules;
}

struct PassingHull {
    math::Vec2 half{}, centre{}; // Scaled forward/side axes, relative to the model pivot.
    friend constexpr bool operator==(const PassingHull&, const PassingHull&) noexcept = default;
};

struct CompanyReturnRules {
    math::Fixed threshold{math::Fixed::from_raw(math::Fixed::scale / 2)};
    std::vector<TypeId> excluded{}; // original campaign types, including named heroes
    std::map<TypeId, TypeId> support_types{}; // company -> Ignore_For_Reoptimization
    friend bool operator==(const CompanyReturnRules&, const CompanyReturnRules&) = default;
};

// An empty table binds no movement: no unit moves or turns, as before #70. A table without
// avoidance rules plans every move without the path finder (MV-12 to MV-17), as before #71.
struct MotionTable {
    MotionRules rules;
    std::vector<MotionProfile> profiles; // strictly increasing type_id
    std::optional<AvoidanceRules> avoidance;
    std::vector<Footprint> footprints; // strictly increasing type_id
    // Craft flight and squadron launch (#75): a craft of a squadron flies by its CraftProfile,
    // never by a MotionProfile.
    SquadronTable squadrons;
    // WHZ-20: craft participate without joining the ship tracking layers.
    std::vector<TypeId> nebula_service_types{}; // ascending, behavior opt-ins
    math::Fixed nebula_disable_seconds{}; // Nebula_Ability_Disable_Time
    // PL-01: immutable content opt-in for presentation, never simulation state.
    bool prediction_paths{};
    std::vector<TypeId> hyperspace_cancel_types{}; // TL-17: fighter and simple space locomotors, sorted
    std::vector<TypeId> special_submit_types{}; // AV-24: Use_Special_Submit_Rules, sorted
    // Range fallbacks belong to content, outside the path search's saved footprint.
    std::map<TypeId, math::Vec2> original_extents{};
    // Load-time results of the shared resolver, indexed by SpaceRouteBox.
    std::map<TypeId, std::array<math::Vec2, 4>> route_boxes{};
    // Immutable campaign return content, like squadrons.refill_threshold.
    CompanyReturnRules companies{};
    std::map<TypeId, PassingHull> passing_hulls{}; // Derived from bind-pose hull geometry, outside saved searches.
    [[nodiscard]] math::Vec2 range_extents(const Footprint& box) const noexcept {
        const auto found = original_extents.find(box.type_id);
        return found == original_extents.end() ? math::Vec2{box.x_extent, box.y_extent} : found->second;
    }
    [[nodiscard]] const MotionProfile* find(TypeId type_id) const noexcept;
    // A simple space or fighter locomotor (TL-17's list). A speed and a turn rate alone give a motion profile without one.
    [[nodiscard]] bool space_locomotor(TypeId type_id) const noexcept;
    [[nodiscard]] const Footprint* footprint(TypeId type_id) const noexcept;
    // AV-24: a type the tracking system never holds in space; its own searches are unchanged.
    [[nodiscard]] bool special_submit(TypeId type_id) const noexcept;
    friend bool operator==(const MotionTable&, const MotionTable&) = default;
};

// Speed, acceleration and turn bounds in whole source units per frame.
inline constexpr std::int64_t max_motion_rate = std::int64_t{1} << 10;
// Positions and targets the planner accepts, in whole source units on each axis.
inline constexpr std::int64_t max_motion_coordinate = std::int64_t{1} << 18;
// Project support limits shared by loading, normalization and validation.
inline constexpr std::int64_t max_motion_arc_degrees = 180;
inline constexpr std::int64_t max_avoidance_rotations = 360;
inline constexpr std::uint32_t max_motion_reevaluation_frames = 1U << 16;
inline constexpr std::uint32_t max_avoidance_expansions = 1U << 20;
inline constexpr std::uint32_t max_avoidance_tries = 16;
inline constexpr std::uint32_t max_avoidance_tracking_interval = 1U << 16;
inline constexpr std::uint32_t max_avoidance_tracking_windows = 1024;
inline constexpr std::uint64_t max_avoidance_search_delay = 1024;


// Fails with EAWR-SIM-0305 unless type IDs strictly increase, every speed, acceleration,
// deceleration and rate of turn is in (0, max_motion_rate], every slowdown is in
// [1, max_motion_rate], every roll rate is in [0, max_motion_rate] and bank angle in [0, 90],
// the arc angle is in (0, 180] and the expansion distance in (0, max_motion_coordinate], the
// reevaluation interval is 1 to 2^16 frames and the guard range in [0, max_motion_coordinate];
// footprint type IDs strictly increase, extents and radii are in [0, max_motion_coordinate];
// avoidance rules, when present, have 1 to 360 rotations, a wait speed in (0, 1], positive wait
// frames and cost factors, 1 to 2^20 expansions, 1 to 16 tries, a window of 1 to 2^16 frames,
// 1 to 1024 windows and a destination search increment in (0, max_motion_rate]; the space speed
// multiplier is in (0, max_motion_rate].
[[nodiscard]] core::Result<void> validate_motion(const MotionTable& table);
void normalize_motion(MotionTable& table, core::LoadNoteBuffer& notes);
// Fails with EAWR-SIM-0305 unless the space speed multiplier is in (0, max_motion_rate]; validate_motion, the
// profile-empty table check and session creation all apply it.
[[nodiscard]] core::Result<void> validate_speed_multiplier(math::Fixed multiplier);
// A positive speed held to the planner's [1/16, max_motion_rate] interval, as normalize_motion holds a type's Max_Speed.
[[nodiscard]] math::Fixed normalized_max_speed(math::Fixed speed) noexcept;
[[nodiscard]] core::Result<MotionTable> prepare_motion(const MotionTable& source, core::LoadNoteBuffer& notes);

enum class MotionKind : std::uint8_t {
    none = 0, // at rest
    path = 1, // following a planned path (a move order)
    turn = 2, // turning in place (a face order)
};

// One node of a planned path: the frame it is reached (absolute, possibly fractional), where,
// the yaw in degrees in [-180, 180) and the speed there.
struct PathNode {
    math::Fixed frame{};
    math::Vec3 position{};
    math::Fixed yaw{};
    math::Fixed speed{};
    friend constexpr bool operator==(const PathNode&, const PathNode&) noexcept = default;
};

// A unit's movement: kind, the tick it starts, the position, yaw (degrees) and speed at that
// tick, the target and the planned nodes. With the path finder (#71) the nodes also depend on
// the other ships' predictions, so they are part of the state hash.
struct MotionState {
    MotionKind kind{MotionKind::none};
    std::uint64_t start_tick{};
    math::Vec3 start_position{};
    math::Fixed start_yaw{};
    math::Fixed start_speed{};
    math::Vec3 target{};
    std::vector<PathNode> nodes;
    friend bool operator==(const MotionState&, const MotionState&) = default;
};

// Movement limits of a profile after the durability speed factor (engines lost, HD-11): the
// maximum speed, acceleration and deceleration scale by `speed_factor`, the rate of turn does not.
[[nodiscard]] core::Result<MotionProfile> scaled_profile(const MotionProfile& profile, math::Fixed speed_factor);

// Plans a move (MV-10 to MV-19) that starts at `tick` from the given position, yaw and speed.
// Returns kind none (the unit stays) when the target is the start position or outside
// max_motion_coordinate, or the start is outside it.
[[nodiscard]] core::Result<MotionState> plan_move(const MotionProfile& profile, const MotionRules& rules,
    std::uint64_t tick, math::Vec3 position, math::Fixed yaw, math::Fixed speed, math::Vec3 target);

// Plans a turn in place towards `target` (MV-20, MV-21); kind none when there is nothing to turn.
[[nodiscard]] core::Result<MotionState> plan_face(const MotionProfile& profile, std::uint64_t tick,
    math::Vec3 position, math::Fixed yaw, math::Vec3 target);

// MV-40, MV-41: the same authored turn, with an exact degree heading instead of a target ray.
[[nodiscard]] core::Result<MotionState> plan_face_yaw(const MotionProfile& profile, std::uint64_t tick,
    math::Vec3 position, math::Fixed yaw, math::Fixed final_yaw);

struct MotionSample {
    math::Vec3 position{};
    math::Fixed yaw{};   // degrees
    math::Fixed speed{}; // units per frame
    bool finished{};     // the plan has ended; the unit is at rest from now on
};

// Where a unit following `state` is at completed tick `tick` (MV-30 to MV-33). `position` and
// `yaw` are the unit's current values, kept where the rules keep them.
[[nodiscard]] core::Result<MotionSample> sample_motion(
    const MotionState& state, std::uint64_t tick, math::Vec3 position, math::Fixed yaw);

// Banking (#351, docs/behaviour/space-movement.md BK-01 to BK-05). The roll is degrees about the
// unit's forward axis; negative lowers its left (+Y) side.
// One frame of a unit that follows a plan and turned from `yaw_before` to `yaw_after` (BK-02):
// the roll eases toward the bank of this frame's turn.
[[nodiscard]] core::Result<math::Fixed> bank_roll(
    const MotionProfile& profile, math::Fixed roll, math::Fixed yaw_before, math::Fixed yaw_after);
// One frame of a unit at rest (BK-04): the roll levels by the full roll rate.
[[nodiscard]] core::Result<math::Fixed> level_roll(const MotionProfile& profile, math::Fixed roll);
// The level `heading` rolled by `roll_degrees` about its forward axis (BK-05); `heading` itself
// when the roll is zero.
[[nodiscard]] core::Result<math::Quat> banked_rotation(math::Quat heading, math::Fixed roll_degrees);

// Yaw in degrees in [-180, 180) of a rotation's forward (+X) axis projected on XY, and the
// level rotation with that yaw (pitch and roll zero).
[[nodiscard]] core::Result<math::Fixed> yaw_degrees(math::Quat rotation);
[[nodiscard]] core::Result<math::Quat> yaw_rotation(math::Fixed yaw_degrees);

// The planar bearing in degrees, [-180, 180), from one point toward another; fails when the points share their XY.
[[nodiscard]] core::Result<math::Fixed> planar_bearing(math::Vec3 from, math::Vec3 to);
// A yaw difference wrapped into [-180, 180).
[[nodiscard]] math::Fixed wrap_degrees(math::Fixed degrees) noexcept;

[[nodiscard]] std::string_view to_string(MotionKind kind) noexcept;

} // namespace eawr::sim::tactical
