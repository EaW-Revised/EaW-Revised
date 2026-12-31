#pragma once

#include "eawr/sim/tactical/land_placement.hpp"
#include "eawr/sim/tactical/land_contacts.hpp"
#include "eawr/sim/tactical/land_neighbours.hpp"
#include "eawr/units/land_companies.hpp"

#include <cstddef>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace eawr::sim::tactical {

struct LandFormationSettings;
struct LandFireDeployment;

inline constexpr std::uint8_t land_straggler_wait_visits = 30; // WLPA-93

enum class LandMoveOrder : std::uint8_t { idle, following, yielded, recovering, dropped, reached };
enum class LandWalkState : std::uint8_t { stopped, starting, moving, turning, stopping, deploying, deployed, undeploying };

// Physical values are instance inputs, in world units/second (turns/second for turn_rate).
// The adapter supplies effective data/modifier values; no stock-unit defaults live here.
struct LandLocomotionProfile {
    math::Fixed maximum_speed{}, acceleration{}, deceleration{}, turn_rate{}, radius{};
    bool walk_transition{};
    // WLPA-73: authored collision class; the contact selector reads it for generic-team members and single objects (a formation
    // squad's container carries its own class, WLPA-82).
    units::LandCollisionGroup collision_class{units::LandCollisionGroup::none};
    // WLPA-90/91: `Min_Speed_Fraction_For_Turn` (a corner slower than this fraction of the top speed stops to turn; the
    // type default 0 never does) and the effective `Close_Enough_Angle_For_Move_Start` in turns. The retail type value
    // falls back to the game constant when unauthored. HC-01: the debug build initializes it to 45 degrees.
    math::Fixed min_speed_fraction_for_turn{};
    math::Fixed close_enough_angle{math::Fixed::from_raw(math::Fixed::scale / 8)};
    // LR13-17 (#6115): the start transition clock. A `Walk_Transition` member plays its MOVESTART clip from standing and
    // a walker accelerates during that clip. `start_clock` says the land content adapter has read the clip
    // (or found none), so the movement opens the start gate itself; false (a hand-built profile) leaves the gate to
    // `LandMotionGates::start_almost_finished` alone. `start_clip_ticks` is the wait in whole logical frames, worked out at
    // load from the clip's frame count, frame rate and `Max_Speed / Movement_Animation_Speed` (no float reaches the
    // simulation); zero is no clip: the gate is open at once. The member's `transition_frame` counts the frames waited.
    bool start_clock{};
    std::uint32_t start_clip_ticks{};
    // WLPA-102: positive reference angle in turns enables independent hull yaw.
    math::Fixed secondary_angle{}, secondary_min{}, secondary_max{}, secondary_in_place{};
    std::uint32_t occupation_width{}; // immutable terrain grid selection, rebound on restore
    friend bool operator==(const LandLocomotionProfile&, const LandLocomotionProfile&) = default;
};

// WLPA-90: what limits a squad at a corner. The speed is per second, the rate in turns per second (the slowest member),
// the deceleration is the smallest authored member value (the maximum speed per logical frame when none is authored:
// a one-frame stop).
struct LandTurnLimits {
    math::Fixed maximum_speed{}, turn_rate{}, deceleration{}, minimum_fraction{}, close_enough{};
    bool turns{}; // false: a member does not turn (or the squad has no speed): heading and speed are never limited
    bool walking{}; // WLPA-90: fit a single walker's bend to its full-speed turning chord
};
// WLPA-90: the fraction of the top speed a body may carry onto `segment` after turning from the unit heading `heading`.
// With w the turn rate in radians per second, d the segment length and theta the corner angle: the smaller of
// `w d / (2 sin theta)` and `clamp(d / 2, 20, 100) w / (1 - cos theta)`, over the top speed; zero when it is below
// `minimum_fraction`. One for a straight continuation, a body that does not turn or a zero-length segment.
[[nodiscard]] math::Fixed land_corner_fraction(math::Vec2 heading, math::Vec2 segment, const LandTurnLimits& limits);

// WLPA-82: the authored UnitCollisionClass (WLPA-73), never the object kind, makes a moving/stopped pair
// repulse: Infantry and Bike are soft. Every other class keeps the hard pair guard and the path-around.
[[nodiscard]] constexpr bool land_soft_collision_class(units::LandCollisionGroup group) noexcept {
    return group == units::LandCollisionGroup::infantry || group == units::LandCollisionGroup::bike;
}

// Authoritative animation admission, distinct from presentation playback. R13-16..21:
// callers publish clip completion/stop-point and attack/deploy gates, never a guessed tick delay.
struct LandMotionGates {
    bool start_almost_finished{}, stop_point{}, stop_almost_finished{}, turn_almost_finished{true};
    bool animation_prevents_movement{}, deployment_almost_finished{}, turret_aligned{true};
    friend bool operator==(const LandMotionGates&, const LandMotionGates&) = default;
};

// Transient per-member outputs of the last successful movement step; not checkpoint state.
struct LandMemberMotionInput {
    math::Fixed heading_error{}, turn_fraction{}; // turns, fraction of turn budget used
    bool valid{};
    bool turn_fraction_valid{}; // only members whose moving path consumes the LR13-24 turn budget publish it
    bool recovering{}, recovery_started{}; // LR6-18: independent flight, and the tick a new waypoint was requested.
    bool flight_path_started{}; // SND-46: a move, a redirect or an attack leg
    friend bool operator==(const LandMemberMotionInput&, const LandMemberMotionInput&) = default;
};

struct LandMovingSquad;
// LC-112: a speed limit times the fleeing factor; the plain limit when the product leaves the fixed-point range.
[[nodiscard]] inline math::Fixed land_fleeing_limit(math::Fixed limit, math::Fixed factor) noexcept {
    math::Fixed scaled;
    return factor != math::Fixed::from_raw(math::Fixed::scale) && math::try_multiply(limit, factor, scaled) ? scaled : limit;
}
struct LandPivotStep {
    // One based, left then right, in begin/full/half/quarter/end order. Zero releases the pivot.
    std::uint8_t clip{};
    std::uint32_t elapsed{};
    math::Fixed rate{};
    bool exit_after_step{};
    friend bool operator==(const LandPivotStep&, const LandPivotStep&) = default;
};
// LR13-18: slot zero is MOVE. Subsequent slots are the contiguous end clips.
// Keep the playback cursor in clip frames so a stop can retain a partial step.
struct LandWalkerMotion {
    std::array<std::uint32_t, 5> frames{};
    std::array<math::Fixed, 5> steps{}; // clip frames per logical tick at full speed
    math::Fixed pivot_rate{}; // turns per second at rest
    std::array<std::uint32_t, 10> pivot_ticks{};
    LandPivotStep pivot{};
    math::Fixed cursor{};
    std::uint8_t variant{};
    bool turn_only{}; // LC-31: the chase heading has no travel leg.
    math::Vec2 prior_step{}; // actual displacement, including world-coordinate rounding
    math::Fixed move_step{}; // active MOVE playback rate in frames per tick, including yaw
    friend bool operator==(const LandWalkerMotion&, const LandWalkerMotion&) = default;
};

enum class LandStrafeLeg : std::uint8_t { none, inbound, outbound };

struct LandMovingMember {
    EntityId object{};
    std::size_t squad{};
    units::LandCompanyMember source; // L2 kind, locomotor and movement-class identity, retained verbatim
    LandLocomotionProfile profile;
    std::uint32_t mask{};
    math::Vec2 position{}, slot{}; // slot is forward/side in parent-facing coordinates
    math::Fixed facing{}, speed{}, stop_velocity{}, transition_frame{}, deployment_frame{};
    LandWalkState state{LandWalkState::stopped};
    LandMotionGates gates;
    // Copied pair-policy/lock inputs; crush/flee and attack producers remain separate adapters.
    std::uint32_t collision_class{};
    // WLPA-69: only a generic-team member has a terrain record of its own; a formation soldier has none (the
    // container tests its centre point). For a formation squad the first member carries the squad's lock inputs.
    bool pass_admitted{}, path_around_admitted{true}, offset_compatible{true}, terrain_blocked{};
    math::Fixed assigned_speed{}, collision_speed{};
    EntityId collision_lock{};
    math::Vec2 terrain_target{}; // Non-team flyers retain the current flight waypoint between orders.
    bool escape_aligned_admitted{true}, escape_opposed_admitted{true};
    std::uint64_t progress{};
    // LC-83: generic teams share path nodes, but each locomotor owns its trackers.
    std::size_t next_node{}, temporary_next{};
    // WLPA-84: authored hard extents and spacing gap (formation spacing x 20) of the member's cell in the rows layout.
    // A member with no hard_y keeps the slot it was placed with and never re-maps.
    math::Fixed hard_x{}, hard_y{}, gap{};
    math::Fixed straggler_best_lag{math::Fixed::from_raw(-1)};
    // LC-14: derived from the live unit's completed research. The archive keeps the base and the bonus separately.
    std::optional<math::Fixed> research_maximum{};
    // LC-112: Fleeing_Infantry_Speed_Bonus while the squad runs from a crusher, else one. Derived from the contacts, never saved.
    math::Fixed fleeing{math::Fixed::from_raw(math::Fixed::scale)};
    math::Fixed secondary_facing{};
    LandWalkerMotion walker{};
    // LR13-26: how far a walker with a Hover_Height is off the ground, and whether it is on its way down.
    math::Fixed hover{};
    bool settling{};
    // LDA-02. Derived afresh from the order and deployment phase before motion.
    math::Fixed deployed_walk_speed{};
    LandStrafeLeg strafe_leg{};
    math::Fixed strafe_height{}; // current target Z inbound, committed waypoint Z outbound
    math::Fixed strafe_length{}; // planar distance at leg start, independent of remaining distance
    [[nodiscard]] bool flying() const noexcept;
    [[nodiscard]] bool walker_needs_start_turn(math::Fixed heading_error, math::Fixed frame_turn) const noexcept;
    [[nodiscard]] math::Fixed hull_facing() const noexcept {
        return profile.secondary_angle > math::Fixed{} ? secondary_facing : facing;
    }
    [[nodiscard]] math::Fixed speed_limit() const noexcept { return land_fleeing_limit(research_maximum.value_or(profile.maximum_speed), fleeing); }
    // Reconstruct limits before checking saved velocities. Only one member needs to bind the parent.
    [[nodiscard]] bool bind_speed_bonus(math::Fixed bonus, LandMovingSquad* parent, math::Fixed team_bonus,
        std::optional<math::Fixed> rush = {}) noexcept;
    friend bool operator==(const LandMovingMember&, const LandMovingMember&) = default;
};

struct LandMovingSquad {
    EntityId object{};
    math::Vec2 position{};
    math::Fixed facing{}, maximum_speed{}, speed{}, rear_extent{};
    LandPath path; // exactly one L4 result shared by the whole squad
    std::size_t next_node{};
    LandMoveOrder order{LandMoveOrder::idle};
    std::uint64_t following_start{}, progress{};
    EntityId yielding_to{};
    std::uint64_t blocker_progress{};
    bool has_formation{true};
    math::Fixed formation_length{};
    LandPath temporary_path;
    std::size_t temporary_next{};
    EntityId temporary_first{}, temporary_second{};
    bool generic_team{};
    // WLPA-82/95: the container's own collision class and MaxJiggleDistance. A formation squad is one collision body
    // read from these; class None means the squad has no body. Generic teams are never bodies (their members are).
    units::LandCollisionGroup collision_class{units::LandCollisionGroup::none};
    math::Fixed jiggle{};
    // The container's own refused step (WLPA-36) and its contact speeds (deadlock qualification of its contacts).
    bool terrain_blocked{};
    math::Vec2 terrain_target{};
    math::Fixed assigned_speed{}, collision_speed{};
    bool turning{}; // WLPA-68: squad walk-turning state after a path starts; members mirror it (WLPA-79)
    // WLPA-84: the heading (turns) the slots were last mapped for; slots re-map when the path heading leaves it by more
    // than dot 0.99. has_mapped is false for slots that were only placed.
    math::Fixed mapped_axis{};
    bool has_mapped{};
    std::uint8_t straggler_wait_remaining{land_straggler_wait_visits};
    // WLPA-90: the heading the first corner of `path` is measured from (the squad's facing when the path was installed),
    // including the last steering correction on a direct walking redirect. Once a walking departure aligns,
    // the first leg itself becomes the reference so later steering cannot reinstate the departure limit.
    math::Fixed turn_start_heading{};
    // The path ends at a splice anchor that a new path will continue (no end-point slowdown there).
    bool awaiting_splice{};
    // LMF-01: the lead squad of the formation this squad was last ordered into by a group move (zero: none) and its slot
    // there (forward, side from the formation destination). Retained so a restored session knows its formations.
    EntityId formation{};
    math::Vec2 formation_slot{};
    std::optional<math::Fixed> research_maximum{};
    math::Fixed fleeing{math::Fixed::from_raw(math::Fixed::scale)}; // LC-112: as in LandMovingMember; derived, never saved
    [[nodiscard]] math::Fixed speed_limit() const noexcept { return land_fleeing_limit(research_maximum.value_or(maximum_speed), fleeing); }
    std::uint32_t occupation_width{}; // container or single object's terrain grid
    friend bool operator==(const LandMovingSquad&, const LandMovingSquad&) = default;
};

// Logging only (11-04 owner pathing diagnosis): one event per rows re-map and per walk-turning state change of a squad.
// Events go to an optional process-wide sink that nothing in the simulation reads; they never touch state, hash or replay.
// `reason` is meaningful for turn_enter (new_order_from_standing) and turn_retarget (re_order_while_turning).
struct LandMoveTrace {
    enum class Kind : std::uint8_t { remap, turn_enter, turn_retarget, turn_exit };
    Kind kind{Kind::remap};
    std::uint64_t tick{};
    EntityId squad{};
    bool has_old_heading{};
    math::Fixed old_heading{}, new_heading{}; // turns
};
using LandMoveTraceSink = void (*)(const LandMoveTrace&);
// Null removes the sink. The sink runs on the simulation thread inside the ordered commit; it must be thread-safe and quick.
void set_land_move_trace_sink(LandMoveTraceSink sink) noexcept;

// LR3-14/15: exposed for exact boundary tests; turning requests zero before acceleration.
[[nodiscard]] math::Fixed land_member_desired_speed(math::Fixed parent_speed, math::Fixed maximum,
    math::Fixed longitudinal_error, bool turning) noexcept;

// WLPA-84: one member of a rows layout. forward/side are its current offset from the container in the new heading frame
// (used for the order only); hard_x/hard_y/gap are the member's cell, id is the total-order tiebreak.
struct LandRowsInput {
    EntityId id{};
    math::Fixed forward{}, side{}, hard_x{}, hard_y{}, gap{};
};
// Rows layout: members sorted by forward offset (front first, id tiebreak) form consecutive rows of ceil(sqrt N), each row
// sorted by side offset (id tiebreak) and centred laterally on the container; row r stands behind row r-1 by the mean of
// their depths. Returns slots (forward, side) in input order, or nullopt on overflow. Pure and deterministic.
[[nodiscard]] std::optional<std::vector<math::Vec2>> land_rows_layout(std::span<const LandRowsInput> members);

// LR5-12, LC-80: one member's slot in company axes (forward, side). `unturned` is the slot before its squad's turn;
// `bearing` (turns) is the squad's bearing from the drop point, zero for independent bodies and for a squad on the point.
// `centre` is the squad's centre; an independent body is its own.
struct LandRolloutSlot {
    math::Vec2 local{}, unturned{};
    math::Fixed bearing{};
    math::Vec2 centre{};
};
// Local company slots before rotation. A zero team size means independent bodies. Squad centres form a block whose
// cell is `pitch_scale` times the squad box's half extents; each squad's members turn by its bearing.
[[nodiscard]] std::optional<std::vector<LandRolloutSlot>> land_rollout_layout(
    LandRowsInput first, std::size_t count, std::size_t team_size, bool container, math::Fixed pitch_scale);

// LE-OCCUPY (WLPA-66): a non-obstacle build pad's authored hard footprint is a dynamic collision body, not a terrain raster.
// Derived input, never saved: the session rebuilds the list from its static roots and the content each tick and on restore.
// A pad is a body that never moves, never yields and is never pushed. `half_x`/`half_y` are the authored hard extents
// (the same half-extent reading as a member's hard extents); `group` is the authored collision class.
struct LandPadBody {
    EntityId object{};
    math::Vec2 position{};
    math::Fixed facing{}, half_x{}, half_y{};
    units::LandCollisionGroup group{units::LandCollisionGroup::build_pad};
    friend bool operator==(const LandPadBody&, const LandPadBody&) = default;
};

// MV-13, LR6-18. A speed change covers the area under the velocity curve.
// Keep terminal speed distinct from distance travelled during this frame.
struct LandFlightStep {
    math::Fixed speed, distance;
};
[[nodiscard]] std::optional<LandFlightStep> land_flight_step(const LandMovingMember& member, math::Fixed speed,
    math::Fixed path_length);

// LR6-18. The current formation destination after the attack or extension decision.
struct LandAttackRun {
    math::Vec3 destination;
    bool turn_back{};
    LandStrafeLeg leg{};
    bool started{};
    math::Fixed speed{};
    math::Fixed length{};
    math::Vec2 target_centre{}; // LR6-15: depression angle to the object, independent of path length
};

// Land-only service seam beside L4, deliberately free of space containers and session bytes.
// LR1-03/D5: caller runs ordinary motion once, before late contact/coordinator publication.
class LandMovement final {
public:
    // Deterministic work counts of the last ordinary step (scratch, never serialized or hashed): retained
    // contact rows, contact-row visits made by the squad and member proposal phases, and pair-sweep candidates.
    struct StepWork {
        std::uint64_t contact_rows{}, contact_visits{}, pair_candidates{}, bodies{};
    };
    struct Checkpoint {
        std::uint64_t tick{};
        std::vector<LandMovingSquad> squads;
        std::vector<LandMovingMember> members;
        LandContactSettings contact_settings;
        std::vector<LandContact> contacts;
        std::uint64_t contact_complexity{}, last_contact_frame{};
        bool contacts_serviced{};
        friend bool operator==(const Checkpoint&, const Checkpoint&) = default;
    };
    // Invalid IDs, squad indices, geometry, profiles or trackers are refused. Scratch is rebuilt.
    // `pads` (LE-OCCUPY) is derived input, strictly ascending by object id and disjoint from every squad and member id. A
    // retained contact may still name one participant that is no longer a body (a pad that reached final lifetime since the
    // last contact service, FD-82); the next service resolves that row. No pad bytes are saved.
    [[nodiscard]] static std::optional<LandMovement> from_checkpoint(Checkpoint saved, std::span<const LandPadBody> pads = {});
    // Replaces the pad list (same rules as from_checkpoint); false leaves it unchanged. An unchanged list costs a compare.
    // A pad missing from the new list leaves discovery and the swept pair guard at once; rows already retained keep the
    // pad as a participant until the next service_contacts resolves them (FD-82).
    [[nodiscard]] bool set_pads(std::span<const LandPadBody> pads);
    [[nodiscard]] std::span<const LandPadBody> pads() const noexcept { return pads_; }
    [[nodiscard]] Checkpoint checkpoint() const { return state_; }
    // Borrowed view for encoders that must not deep-copy the retained state each tick.
    [[nodiscard]] const Checkpoint& state() const noexcept { return state_; }
    [[nodiscard]] const StepWork& last_step_work() const noexcept { return work_; }
    // WLPA-82/95: the number of collision bodies (formation containers with a class plus generic-team members).
    [[nodiscard]] std::size_t body_count() const noexcept;
    // Diagnostics only (#12420), for the viewer's collision overlay: the collision bodies as the last contact service or step
    // measured them, ascending object ID. The swept pair guard and the contact prediction test the disc of `radius`; two idle
    // bodies of which one is a container test the box of half extents `half_x` along and `half_y` across `facing` (turns).
    struct BodyShape {
        EntityId object{};
        math::Vec2 position{};
        math::Fixed facing{}, radius{}, half_x{}, half_y{};
        bool container{}, pad{};
    };
    [[nodiscard]] std::vector<BodyShape> body_shapes() const;
    [[nodiscard]] std::span<const LandMovingSquad> squads() const noexcept { return state_.squads; }
    [[nodiscard]] std::span<const LandMovingMember> members() const noexcept { return state_.members; }
    [[nodiscard]] std::size_t member_count(std::size_t squad) const noexcept { return squad_members_[squad].size(); }
    // Distinct member indices can be updated in parallel. Each squad has one writer for its own limit.
    [[nodiscard]] bool set_speed_bonus(std::size_t member, math::Fixed bonus, math::Fixed team_bonus,
        std::optional<math::Fixed> rush = {}) noexcept;
    // LR13-26: one frame of a hovering walker's rise or descent. True while it has to stand still for it.
    // Distinct member indices can be updated in parallel.
    [[nodiscard]] bool service_hover(std::size_t member, math::Fixed height, math::Fixed seconds) noexcept;
    // LR13-26, LR8-08: an accepted boarding or unload order sends the hovering bodies of this object down, once.
    void lower_hover(EntityId object) noexcept;
    [[nodiscard]] std::span<const LandMemberMotionInput> member_motion_inputs() const noexcept { return member_motion_inputs_; }
    [[nodiscard]] math::Fixed formation_deceleration(std::size_t squad) const { return turn_limits(squad).deceleration; }
    [[nodiscard]] bool install_path(std::size_t squad, LandPath path, std::uint64_t following_start,
        const LandFormationSettings* formation = nullptr);
    // LC-31: turn a standing single body on the spot towards `point`, at the rate and with the clips of a standing start
    // (WLPA-68). False for a squad that moves, cannot turn or has more than one body.
    [[nodiscard]] bool turn_towards(std::size_t squad, math::Vec2 point, std::uint64_t following_start);
    // True from an accepted turn_towards until its order ends: the route is the heading marker, not a walk.
    [[nodiscard]] bool turning_on_spot(std::size_t squad) const;
    // LC-31: align the path anchor with the standing body. A replacement keeps the
    // peer's contact route just as drop_order does for a replacement Move (WLPA-105).
    void settle(std::size_t squad, bool replaced = false);
    // WLPA-88: the node a walking container finishes its current segment at. Present only for a squad that is
    // translating on its own path (non-generic, following, no contact route, not turning, a node left to walk).
    // A re-order searches from this node and splices the result in, so the squad never stops for the search.
    [[nodiscard]] std::optional<math::Vec2> splice_anchor(std::size_t squad) const;
    [[nodiscard]] std::optional<math::Vec2> bounded_splice_anchor(std::size_t squad) const;
    void cut_splice_anchor(std::size_t squad, math::Vec2 anchor);
    // WLPA-88/89: install a path that starts at splice_anchor() behind the squad's current position, keeping the walk.
    // `sharp` leaves everything untouched: the corner at the anchor has no turn speed (WLPA-89, or a single object's
    // heading error is beyond its start gate) and the caller falls back to the standing start. `rejected` is a stale anchor (the squad moved on, ended or yielded).
    enum class SpliceResult : std::uint8_t { installed, sharp, rejected };
    [[nodiscard]] SpliceResult splice_path(std::size_t squad, LandPath path);
    [[nodiscard]] bool yield(std::size_t squad, EntityId blocker, std::uint64_t blocker_progress);
    // Explicit coordinator recovery uses observed blocker progress; pair service qualifies deadlock separately.
    [[nodiscard]] bool observe_progress(std::size_t squad, EntityId blocker, std::uint64_t progress);
    [[nodiscard]] bool single_body(std::size_t squad) const {
        return squad < squad_members_.size() && squad_members_[squad].size() == 1;
    }
    void begin_duel_frame() { duel_members_.clear(); }
    void align_duelist(std::size_t squad, math::Vec2 destination, math::Fixed facing, math::Fixed speed);
    // WLPA-105: `replaced` says a new order path follows (a Move or a re-plan), so the contacts are told when it is installed;
    // a squad that walks a contact route still drops it, since that route was planned to the old order's end.
    [[nodiscard]] bool drop_order(std::size_t squad, bool replaced = false, bool anchor_flight = false);
    // WLPA-105: the squad walks a contact route, which holds it until the route ends.
    [[nodiscard]] bool held_by_contact(std::size_t squad) const {
        return squad < state_.squads.size() && state_.squads[squad].temporary_first != 0;
    }
    // WLPA-105: a held squad's new order path to the same end goes under its contact route. The route, its row and the locks
    // stay; the squad walks the new path when the route ends. False for a squad that is not held or a path not found.
    [[nodiscard]] bool place_under_route(std::size_t squad, LandPath path);
    [[nodiscard]] const LandMovingMember* single_flyer(std::size_t squad) const;
    // LC-29: ends the path where the squad's own braking brings it to rest and returns that point. Empty when it does not
    // walk a path of its own; the caller then drops the order.
    [[nodiscard]] std::optional<math::Vec2> brake(std::size_t squad);
    // Standalone body, no path. Reuse the walk pivot until the heading is met.
    [[nodiscard]] bool turn_in_place(std::size_t squad, math::Vec2 point, math::Fixed turret_yaw_degrees);
    // WLAB-35: the opening can play out without committing the body to a step.
    enum class PivotStop { none, opening, committed };
    [[nodiscard]] PivotStop finish_turn_step(std::size_t squad, math::Fixed seconds);
    // WLAB-35: end the walk to a stationary mark on the first sample in range.
    void finish_point_approach(std::size_t squad, math::Vec2 point, math::Fixed turret_yaw_degrees);
    // FC-44, WLAB-35: a replacement path interrupts the first stop pose.
    void restart_point_approach(std::size_t squad);
    // LMF-01: records (or, with a zero lead, clears) the formation membership of a squad. False for an unknown squad.
    // WLAB-12/13: rebuild in place on a stance change. Never scale the saved base gaps.
    [[nodiscard]] bool rebuild_rows(std::size_t squad, math::Fixed spacing);
    [[nodiscard]] bool set_formation(std::size_t squad, EntityId lead, math::Vec2 slot);
    // Sparse death commit: preserves surviving slots, removes contacts, and erases an empty squad.
    [[nodiscard]] bool remove_member(EntityId member);
    struct DetachedSquad {
        LandMovingSquad squad;
        std::vector<LandMovingMember> members;
    };
    // WLPA-25: the hard radius a squad searches an open place with. A team's is the diagonal of its container's box (WLPA-95),
    // a single object's that of its own extents. The members of a generic team walk for themselves: the widest of theirs.
    [[nodiscard]] std::optional<math::Fixed> hard_radius(std::size_t squad) const;
    [[nodiscard]] static std::optional<math::Fixed> hard_radius(const DetachedSquad& detached);
    // Ordered lifecycle operations: detached squads do not participate in movement or contacts.
    [[nodiscard]] std::optional<DetachedSquad> detach_squad(EntityId squad);
    [[nodiscard]] bool restore_squad(DetachedSquad detached, math::Vec2 position);
    // Shift a held rider by the attachment's travel in model coordinates.
    [[nodiscard]] std::optional<math::Vec2> release_rider(EntityId member, math::Vec2 start, math::Vec2 end);
    [[nodiscard]] bool set_gates(EntityId member, LandMotionGates gates);
    [[nodiscard]] bool set_walk_state(EntityId member, LandWalkState state);
    // WLAB-17: only the independent member's command wrapper is held. Publication
    // services disjoint member indices after the ordered movement commit.
    [[nodiscard]] bool builder_locked(std::size_t squad) const noexcept;
    void begin_builder_transition(std::size_t squad, bool deploying);
    void advance_automatic(std::size_t member, const LandFireDeployment& policy);
    void advance_builder(std::size_t member, bool first_visit, std::uint64_t almost, std::uint64_t held);
    [[nodiscard]] bool set_animation_progress(EntityId member, math::Fixed transition_frame, math::Fixed deployment_frame);
    [[nodiscard]] bool configure_contacts(LandContactSettings settings);
    // LR1-09: invoke once in the late service, after ordinary motion. Does not move objects.
    // `squad_sides` (empty, or one entry per squad in squad order) is each squad's side for the contact rules: the team of a
    // non-neutral owner, or a negative value for none. Two squads on different non-negative sides are hostile (WHZ-51): a
    // moving body never pushes a hostile idle body (WLPA-57). `team_gaps` (empty, or one entry per squad) is 20 times the
    // formation spacing of a team's container type, which pads its open spot (WLPA-25). Push predictions
    // are indexed by member, with the team interval for container bodies. All are derived every tick.
    [[nodiscard]] core::Result<void> service_contacts(const LandOccupancy& occupancy,
        const PartitionExecutor& executor, std::uint64_t synchronization_frame,
        std::span<const std::int64_t> squad_sides = {}, std::span<const math::Fixed> team_gaps = {},
        std::span<const LandPushPrediction> push_predictions = {});
    [[nodiscard]] std::span<const LandContact> contacts() const noexcept { return state_.contacts; }
    // Preserves nonmember occupations. Dynamic members keep zero static restriction bits;
    // swept pair admission and the late retained-contact service own their local restrictions.
    struct RowSpacing {
        virtual ~RowSpacing() = default;
        [[nodiscard]] virtual math::Fixed factor(EntityId id) const = 0;
    };
    // `left_behind`: members, strictly ascending, that no longer move with their squad (LR11-41). They keep their pose
    // and count for neither its pace, its waiting nor its rows. A squad with nobody else left stays where it is.
    [[nodiscard]] core::Result<void> step(LandOccupancy& occupancy, const PartitionExecutor& executor,
        math::Fixed seconds, bool defer_occupancy = false,
        std::span<const std::optional<math::Fixed>> formation_speeds = {},
        std::span<const math::Fixed> loiter_steps = {},
        std::span<const std::optional<LandAttackRun>> attack_runs = {},
        const RowSpacing* row_spacing = nullptr, math::Fixed flight_expansion = {},
        std::span<const std::optional<math::Fixed>> aim_headings = {},
        std::span<const EntityId> left_behind = {}, const LandFormationSettings* formation = nullptr,
        std::span<const math::Fixed> point_clips = {});
    [[nodiscard]] bool predict_recovery(const LandTerrain& terrain, const LandMovingMember& member,
        math::Fixed stride, math::Fixed expansion, std::span<math::Vec2> samples) const;
    [[nodiscard]] static bool predict_approach(const LandMovingMember& member, std::span<math::Vec2> samples);
    // Session LR1-03/D5 barrier: motion once, late contacts, then occupancy publication.
    [[nodiscard]] core::Result<void> commit_occupancy(LandOccupancy& occupancy, const PartitionExecutor& executor);
    // Debug/reference oracle; scratch policy only, never serialized or hashed.
    void set_reference_pair_scans(bool enabled) noexcept { reference_pair_scans_ = enabled; }
    // WLPA-23: copied from live combat types before the sweep, indexed by member. Never saved.
    struct CrushPolicy {
        std::int64_t side{-1};
        bool crusher{}, supercrusher{}, squashable{}, by_supercrusher{};
        bool scatters{}; // LC-110: the owner's faction authors Scatters_From_Crushers
    };
    void set_crush_policy(std::vector<CrushPolicy> policy) { crush_policy_ = std::move(policy); }
    // LC-110: the look-ahead of a crusher and whoever runs from it, never shorter than the ordinary contact settings. Never saved.
    void set_crusher_prediction(math::Fixed distance) noexcept { crusher_prediction_distance_ = distance; }
    // LC-112: the authored speed factor of fleeing infantry. Rebinds the derived limits of squads that flee now.
    void set_fleeing_speed(math::Fixed factor);
    // The same for a saved state, before from_checkpoint checks its speeds against the limits.
    static void bind_fleeing(Checkpoint& state, math::Fixed factor);
    void face_crusher(EntityId object, math::Fixed facing);
    // WLAB-42/67/68: a cast turns its caster at once. A lone body's container follows, or idle steering would turn it back.
    void face(EntityId object, math::Fixed facing);
    // LC-38/WLPA-48: an entrant walks into its garrison host's body, so that pair meets no contact rule. The session
    // derives the (entrant squad, host squad or body) pairs from its saved entries before every step; not saved here.
    void set_boarding(std::span<const std::pair<EntityId, EntityId>> pairs);
    // WLAB-16: squads whose members are all in the air. Their body waits at the landing place and meets nobody until they are
    // down. Derived by the session before every step; not saved here.
    void set_airborne(std::span<const EntityId> squads);
    // WLAB-16: whether a body of this squad stands on another one: their oriented boxes meet. `ignored` names squads to skip.
    [[nodiscard]] bool body_overlapped(std::size_t squad, std::span<const EntityId> ignored);
    // Test-only A/B policy for #4840; not authoritative state or checkpoint identity.
    void set_straggler_repulsion(bool enabled) noexcept { straggler_repulsion_ = enabled; }
private:
    bool reference_pair_scans_{};
    bool straggler_repulsion_{true};
    // WLPA-82/95 collision bodies, scratch rebuilt from the checkpoint, ascending object id. A formation squad with a
    // class is one body (the container, `member == no_body`); a single object (a squad without a formation: a hero, a
    // bike, a lone vehicle) is one body by its own member's class; every generic-team member is a body; a formation
    // soldier is none. Contacts name bodies, so a container contact is keyed by the squad's object id.
    static constexpr std::size_t no_body = static_cast<std::size_t>(-1);
    struct Body {
        EntityId object{};
        std::size_t squad{}, member{no_body};
        std::size_t holder{}; // member index that carries the lock and admission inputs (first member for a container)
        math::Vec2 position{};
        math::Fixed facing{}, speed{}, radius{}, half_x{}, half_y{}, maximum_speed{}, acceleration{};
        math::Fixed assigned_speed{}, collision_speed{};
        units::LandCollisionGroup group{units::LandCollisionGroup::none};
        std::uint32_t rank{};
        std::uint64_t progress{};
        bool container{}, single{}, generic{}, active{}, moving{}, valid{true};
        // #6061: a formation squad without a class is no collision body (WLPA-82). It is listed only to own the terrain
        // contact of its refused step (WLPA-36): no radius, no pair, and body_of_squad_ does not name it.
        bool terrain_only{};
        // LE-OCCUPY: a pad body has no squad and no member (both are no_body); `pad_slot` indexes pads_.
        bool pad{};
        std::size_t pad_slot{};
    };
    std::vector<EntityId> duel_members_; // transient poses supplied by this frame's duel prefix
    std::vector<std::pair<std::size_t, std::size_t>> boarding_; // (entrant squad, host squad) indexes
    std::vector<std::size_t> airborne_; // squad indexes, ascending
    [[nodiscard]] bool airborne(const Body& body) const noexcept;
    std::vector<CrushPolicy> crush_policy_;
    math::Fixed fleeing_speed_{math::Fixed::from_raw(math::Fixed::scale)};
    math::Fixed crusher_prediction_distance_{};
    [[nodiscard]] bool passes_through(const Body& x, const Body& y) const noexcept;
    // LC-23/24: `x` walks and may crush `y`, a body of another side.
    [[nodiscard]] bool crushes(const Body& x, const Body& y) const noexcept;
    // LC-110: `x` crushes `y` and `y` gets out of its way. The pair keeps a contact row, but neither body is ever held by it.
    [[nodiscard]] bool scatters_from(const Body& x, const Body& y) const noexcept;
    // Retail's categoriser calls two headings the same direction when their dot exceeds 0.5 (about 60 degrees); every other
    // pair is opposed or crossing. One threshold for soft_opposed, leads and the contact observation.
    [[nodiscard]] static bool same_heading(math::Fixed x_facing, math::Fixed y_facing) noexcept;
    // WLPA-83: two moving soft bodies of different squads that are opposed or crossing (not the same heading), or whose
    // pair is stalled (either assigned speed is zero). The contact layer and the movement pair guard share this predicate.
    [[nodiscard]] static bool soft_opposed(const Body& x, const Body& y, bool enabled) noexcept;
    // Which of two bodies is ahead along the pair's mean heading (a tie goes to the lower object id). Retail's slave-speed
    // branch compares the two signed plane distances; their difference is exactly this sign, so the choice of leader is
    // retail's own. Exactly one of the two is ahead.
    [[nodiscard]] static bool ahead_of(const Body& x, const Body& y) noexcept;
    // Two moving soft containers of different squads heading the same way: the one ahead keeps its move; the pair sweep
    // holds only the other one. (Retail never vetoes: it lowers the follower's speed from the closing rate and the box
    // distance; the hard hold at disc contact is the parallel sweep's stand-in for that.)
    [[nodiscard]] static bool leads(const Body& x, const Body& y, bool enabled) noexcept;
    // WLPA-95 / stopped-pair overlap: the oriented-box intersection coefficient of two bodies (zero when separated).
    [[nodiscard]] static math::Fixed box_overlap(const Body& x, const Body& y);
    // A vehicle can end inside a parked vehicle's disc if its swept box stays clear.
    [[nodiscard]] bool clear_vehicle_approach(const Body& mover, const Body& parked, math::Vec2 from, math::Vec2 to) const;
    [[nodiscard]] bool idle_team_push(const LandContact& row, const Body& actor) const;
    std::vector<Body> bodies_;
    std::vector<LandPadBody> pads_;
    [[nodiscard]] static bool valid_pads(std::span<const LandPadBody> pads) noexcept;
    std::vector<std::size_t> body_of_member_, body_of_squad_;
    void build_bodies();
    void refresh_bodies();
    [[nodiscard]] std::size_t body_index(EntityId id) const;
    LandNeighbours neighbours_;
    std::vector<std::vector<std::size_t>> neighbour_candidates_;
    // Scratch rebuilt every step. Contact adjacency is a CSR over body indices (rows touching a body); body_peers_
    // holds the member indices a body's soldiers steer against (WLPA-59/83): only while a qualifying contact exists.
    std::vector<std::uint32_t> adjacency_offset_, adjacency_cursor_, adjacency_row_;
    std::vector<std::vector<std::size_t>> body_peers_;
    std::vector<std::uint32_t> member_visits_, squad_visits_, pair_visits_;
    StepWork work_;
    void invalidate_contacts(std::size_t squad);
    void contact_path_changed(std::size_t squad);
    // WLPA-90/91: the squad's corner limits from its members (read only; safe inside a partition).
    [[nodiscard]] LandTurnLimits turn_limits(std::size_t squad) const;
    Checkpoint state_;
    // Only physical proposal fields are staged: no string/vector copies or allocations per member/tick.
    struct Proposal {
        bool valid{true};
        bool at_slot{};
        math::Vec2 position{};
        math::Fixed facing{}, speed{}, stop_velocity{};
        LandWalkState state{};
        math::Fixed transition_frame{};
        math::Fixed stride_cursor{}, move_step{};
        std::uint8_t stop_variant{};
        LandMemberMotionInput motion_input{};
        LandStrafeLeg strafe_leg{};
        math::Fixed strafe_height{};
        math::Fixed strafe_length{};
        math::Fixed secondary_facing{};
        math::Fixed assigned_speed{};
        bool terrain_blocked{};
        math::Vec2 terrain_target{};
        std::size_t next_node{}, temporary_next{};
    };
    struct SquadProposal {
        bool valid{true};
        math::Vec2 position{};
        math::Fixed facing{}, speed{};
        std::size_t next_node{};
        std::uint64_t progress{};
        std::size_t temporary_next{};
        bool terrain_blocked{};
        math::Vec2 terrain_target{};
        bool start_admitted{true};
        bool airborne{};
        bool braking_to_stop{}, walking_turn{}, routed_start{}, redirect_stop{}, finish_leg{}, point_end{}, awaiting_footfall{};
        std::optional<math::Fixed> aligned_course{};
        LandPivotStep pivot{};
        bool turning{};
        std::uint8_t straggler_wait_remaining{land_straggler_wait_visits};
        // WLPA-84: a re-map staged by this squad's partition; the member phase reads staged_slot_, the ordered commit
        // writes the slots, the axis and the new rear extent together (the gate reads them from the next step).
        bool remapped{}, has_mapped{};
        math::Fixed mapped_axis{}, rear_extent{}, assigned_speed{};
    };
    std::vector<Proposal> proposals_;
    std::vector<LandMemberMotionInput> member_motion_inputs_;
    std::vector<math::Vec2> staged_slot_;
    std::vector<math::Fixed> staged_straggler_lag_;
    std::vector<SquadProposal> squad_proposals_;
    std::vector<std::size_t> member_order_;
    std::vector<std::vector<std::size_t>> squad_members_;
    std::vector<math::Vec2> body_proposed_;
    std::vector<LandOccupation> occupations_;
    std::vector<std::vector<LandContact>> discovered_;
    struct ContactObservation {
        bool valid{true}, predicts{}, same_direction{}, first_behind{}, maneuver{true};
        EntityId primary{};
        math::Fixed score{};
        LandContactKind kind{LandContactKind::terrain};
    };
    std::vector<ContactObservation> contact_observations_;
    std::vector<std::size_t> contact_order_;
    std::vector<std::uint8_t> discovery_valid_;
    std::vector<std::uint8_t> pair_blocked_;
    // WLPA-97: the body whose pair sweep held each body in the latest step (the lowest object id among its blockers, zero:
    // none). Scratch of one tick, read by the late contact service of the same tick: every veto owns a contact row.
    std::vector<EntityId> pair_blocker_;
    std::unique_ptr<LandPathArena> contact_arena_;
    LandZoneCache contact_zones_; // derived from occupancy, for the open-position search of a push
};

} // namespace eawr::sim::tactical
