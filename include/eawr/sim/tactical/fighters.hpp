#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/tactical/squadron_table.hpp"
#include "eawr/sim/math/trig.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>
#include <map>

// Fighter squadrons (P2-12, #75; docs/behaviour/space-fighters.md): launch and replenishment
// from carriers and stations (FL rules), the retail fighter locomotor (FM rules), attack runs
// (FA rules) and the squadron's target (FT rules). Everything here is a pure function of Q24
// values and keyed draws: no clock, thread or host input.
namespace eawr::sim::tactical {

// WMV-48: the floor a squadron's pace slows toward (FO-11): the largest `Min_Speed` of its craft types. Without a
// squadron profile, `craft_minimum`.
[[nodiscard]] math::Fixed formation_member_minimum(const SquadronTable& table, const SquadronProfile* profile,
    math::Fixed craft_minimum) noexcept;

// WMV-44: resolve this member's override using its live team's base-speed limit and its
// own speed modifier. Neither a child's deceleration nor a child's modifier is substituted.
[[nodiscard]] core::Result<math::Fixed> formation_member_deceleration(const SquadronProfile& profile,
    math::Fixed team_base_max_speed, math::Fixed speed_factor);

// The longest Spin_Away_On_Death_Time a table may give (FoC's M2 craft give 2 s).
inline constexpr std::int64_t max_spin_seconds = 60;

// Fails with EAWR-SIM-0305 unless type IDs strictly increase in each list, speeds, rates and
// distances and the side errors are in [0, max_motion_rate] (max speed, turn and thrust positive), a spin-away
// chance is in [0, 1] and its time in [0, max_spin_seconds], a squadron lists
// at least one member with one normalized offset each, spawner entry/bay counts fit uint32, starting counts
// are nonnegative (any negative reserve is unlimited), finite starting plus reserve fits in int32,
// and points lie within max_motion_coordinate. The four leash scalars (the guard, idle and attack-move chase ranges and
// Autonomous_Move_Extension_Vs_Attacker) may also be negative (mods author -1.0), within the same coordinate bound.
[[nodiscard]] core::Result<void> validate_squadron_table(const SquadronTable& table);

// --- State ---------------------------------------------------------------------------------------

// The retail facing of a craft (FM-02): roll (X), pitch (Y, positive lowers the nose) and yaw
// (Z) in degrees, its velocity per frame, and whether it is flipping (FM-06). Hashed state.
struct CraftState {
    math::Fixed roll{};
    math::Fixed pitch{};
    math::Fixed yaw{};
    math::Vec3 velocity{};
    bool flipping{};
    // #457: the craft it chases (FD-05) and the frame its chase timer runs out (FD-06); zero for
    // none and for a timer that has run out.
    EntityId chase{};
    std::uint64_t chase_until{};
    // FD-10: frames the craft still flies straight on after steering away from a ship.
    std::uint32_t relaxation{};
    friend constexpr bool operator==(const CraftState&, const CraftState&) noexcept = default;
};

enum class SquadronMode : std::uint8_t {
    idle = 0,   // hold `anchor`
    escort = 1, // guard `escorted` (FL-07); holds its last position once that unit is gone
    move = 2,   // FO-01 (#424): a player move to `anchor` from `move_origin`, then idle there
};

// The player order a squadron's diversion range comes from (#452, FO-05, FO-06): FoC's escort
// and attack-on-path movement types. Independent of the flight mode above.
enum class SquadronDiversion : std::uint8_t {
    idle = 0,        // Idle_Chase_Range, or Guard_Chase_Range while escorting (FT-02)
    guard = 1,       // a guard: Guard_Chase_Range
    attack_move = 2, // an attack-move: Attack_Move_Response_Range, scanning on the move too
};

// A cell of the fighter combat grid (#457, FD-02; foc-battle-world-ui WU-25): 400-unit cells from
// the map box's low corner (WDF-05), every odd row shifted by half a cell along x.
struct CombatCell {
    std::int32_t x{};
    std::int32_t y{};
    friend constexpr bool operator==(const CombatCell&, const CombatCell&) noexcept = default;
};

inline constexpr std::int64_t combat_cell_size = 400;

// WU-25, WDF-05: the cell a point lies in, and a cell's point (its centre, odd rows half a cell
// further along x) at height `z`. A point's row is the truncated (y - min_y) / size; on an odd row
// x moves back half a cell and is clamped to min_x; the column is the truncated (x - min_x) /
// size. The cell's point is min + index x size + size / 2.
[[nodiscard]] CombatCell combat_cell_of(const math::Vec3& point, const MapBox& box) noexcept;
[[nodiscard]] math::Vec3 combat_cell_point(CombatCell cell, math::Fixed z, const MapBox& box) noexcept;
// FD-03: whether `point` lies within 400 / sqrt(2) of the cell point in the plane.
[[nodiscard]] bool within_combat_cell_reach(const math::Vec3& point, CombatCell cell, const MapBox& box) noexcept;

// FO-09, FO-10 (#599): a squadron's place in the formation of a group move. The formation flies
// one straight path from `origin` along `direction` (a unit vector in the plane); the squadron's
// slot lies `ahead` along it and `aside` to its left of the formation's centre line. `formation`
// is the team container of the squadron that started the formation (FO-07).
struct SquadronLane {
    EntityId formation{};
    math::Vec3 origin{};
    math::Vec3 direction{};
    math::Fixed ahead{};
    math::Fixed aside{};
    friend constexpr bool operator==(const SquadronLane&, const SquadronLane&) noexcept = default;
};

// FM-23 (#687, debug build; walk 1 WSQ-08): the idle grid, 120-unit cells laid out as the combat
// grid (from the map box's low corner, WDF-05, WU-27), each held by at most one squadron of any side.
inline constexpr std::int64_t idle_cell_size = 120;
// FM-24 (walk 1 WSQ-09): at most this many cells are examined for a free one.
inline constexpr std::uint32_t idle_cell_search_limit = 64;

[[nodiscard]] CombatCell idle_cell_of(const math::Vec3& point, const MapBox& box) noexcept;
[[nodiscard]] math::Vec3 idle_cell_point(CombatCell cell, math::Fixed z, const MapBox& box) noexcept;
// FM-24: the idle cell a squadron reverting to idle at `desired` claims when it holds none: the
// cell under `desired` when free, else the free cell nearest `desired` (squared, in the plane) in
// the first ring around it that has one, rings searched row by row from the low corner and the
// first strictly nearest kept. None after `idle_cell_search_limit` cells without a free one.
// `taken` lists the cells other squadrons hold.
[[nodiscard]] std::optional<CombatCell> idle_cell_claim(
    const math::Vec3& desired, std::span<const CombatCell> taken, const MapBox& box);

// FT-08: the squadron has lost its diversion and does not turn back yet.
struct SquadronReturnWait {
    std::uint64_t until{}; // the last frame of the wait: its craft have had their next target scan
    math::Vec3 point{};    // its idle cell's point once the path it was on is flown to its end
    friend bool operator==(const SquadronReturnWait&, const SquadronReturnWait&) = default;
};

// FT-09: the formation a diverted squadron flies in, named by when and by whom it was made. Squadrons with the
// same order that meet share one; the lowest place leads it.
struct SquadronFlight {
    std::uint64_t since{};
    EntityId founder{};
    std::uint32_t place{};
    [[nodiscard]] bool same(const SquadronFlight& other) const noexcept { return since == other.since && founder == other.founder; }
    friend bool operator==(const SquadronFlight&, const SquadronFlight&) = default;
};

// WMV-17/18: a team can retain a completed position formation before any player order.
// An autonomous split copies completion history and may replace that base position.
struct SquadronFormationState {
    math::Vec3 base_position{};
    EntityId base_target{};
    bool complete{};
    bool has_reached_done{};
    bool attack_override{};
    EntityId attack_target{}; // WDF-03: movement destination, independent of team sharing
    std::uint32_t attack_hardpoint{attack_hull}; // WSQ-15: retained destination attachment, including implicit attacks
    // WMV-17: while an attack-move is diverted, where it would be by now at the squadron's speed; its
    // chase is measured from here.
    std::optional<math::Vec3> route_point{};
    // FT-08: on the way back to base_position after a diversion. Such a move looks for targets.
    bool returning{};
    std::optional<SquadronReturnWait> wait{};
    std::optional<SquadronFlight> flight{}; // while diverted from a unit it escorts or guards, and in the wait after
    friend bool operator==(const SquadronFormationState&, const SquadronFormationState&) = default;
};

// FS-40/41: installed geometry and independent container/member progress. The
// accepted destination is retained separately in SquadronFormationState.
struct SquadronPathTracker {
    std::uint32_t segment{};
    bool started{};
    math::Fixed turn_scale{math::Fixed::from_raw(math::Fixed::scale)};
    math::Fixed speed_scale{math::Fixed::from_raw(math::Fixed::scale)};
    friend bool operator==(const SquadronPathTracker&, const SquadronPathTracker&) = default;
};

struct SquadronAttackRoute {
    std::uint64_t identity{};
    std::vector<math::Vec3> nodes;
    std::map<EntityId, SquadronPathTracker> trackers;
    math::Fixed aside{};
    math::Vec3 start_facing{};
    math::Fixed ahead{};
    std::vector<math::Fixed> node_speeds;
    friend bool operator==(const SquadronAttackRoute&, const SquadronAttackRoute&) = default;
};

struct SquadronAttackPath {
    EntityId target{};
    math::Vec3 cached_position{};
    std::uint64_t next_refresh_frame{}; // zero: drawn at the next service
    std::uint64_t collision_identity{};
    std::uint64_t stack_changed_frame{};
    EntityId escorted_destination{};
    bool initialization_pending{};
    std::optional<std::uint64_t> failure_frame{}; // FC-68; absent before any failed attempt
    std::vector<SquadronAttackRoute> stack; // active tracker is the last entry
    friend bool operator==(const SquadronAttackPath&, const SquadronAttackPath&) = default;
};

// FC-71/FSC-72: immutable observations supplied by the later formation turn.
// Exceptional movement producers keep their UFS-36 interface qualification.
struct SquadronAttackRefresh {
    math::Vec3 target_position{};
    math::Fixed effective_reach{};
    EntityId escorted_destination{};
    bool completed_or_stopping{};
    bool in_attack_reach{};
    bool pursuing{};
    bool shared_cell{};
    bool visible{true};
    bool repath_permitted{true};
    bool protected_destination{};
    bool attack_positioning{true};
    // WMV-17: only a diversion (a target the squadron took itself) is held to a chase range.
    bool diverted{};
    bool may_plan_on{true};      // the chase range still admits a new path to the target
    bool arrived{};              // the path has ended: the fight has begun
    bool holds_unit{};           // the destination under the diversion is a unit, not a point
    bool counts_in_reach{};      // a team that has completed a destination is never measured
    bool engaged_by_target{};    // a lone craft whose target squadron attacks it
};

// Due visits consume the interval before any retain/refusal gate.
[[nodiscard]] bool refresh_squadron_attack_path(SquadronAttackPath& path,
    std::uint64_t frame, const SquadronAttackRefresh& observation);
// WMV-17: whether the due visit gives the diversion up. Read before the refresh consumes the interval.
[[nodiscard]] bool squadron_diversion_ends(const SquadronAttackPath& path,
    std::uint64_t frame, const SquadronAttackRefresh& observation) noexcept;
[[nodiscard]] bool squadron_attack_initialization_due(const SquadronAttackPath& path,
    std::uint64_t frame) noexcept;
enum class SquadronPathAdmission : std::uint8_t { refused, inserted, active };
// FC-72: insertion has no result-age parameter; active and started remain separate.
[[nodiscard]] SquadronPathAdmission install_squadron_attack_path(SquadronAttackPath& path,
    SquadronAttackRoute route, std::uint64_t frame);

// A squadron's orders and target (FT rules). Hashed state.
// FM-28 (debug build): the order a squadron of a group order holding ships takes once the ship it was first sent to escort
// has stopped: the group's move (a point) or attack (a target and hardpoint).
struct SquadronGroupOrder {
    bool attack{};
    math::Vec3 destination{};
    EntityId target{};
    std::uint32_t hardpoint{attack_hull};
    friend constexpr bool operator==(const SquadronGroupOrder&, const SquadronGroupOrder&) noexcept = default;
};

struct SquadronState {
    EntityId container{};
    TypeId squadron_type{};
    EntityId spawner{};        // the unit that launched it; zero for a tick-zero squadron
    std::uint32_t entry{};     // the spawner entry it counts against (FL-08)
    std::vector<EntityId> roster; // launch history; the live roster determines formation slots
    SquadronMode mode{SquadronMode::idle};
    EntityId escorted{};
    math::Vec3 anchor{};       // idle: the point it holds
    EntityId target{};         // the shared team target, zero for none
    // #531: the hardpoint of `target` a player attack order named (attack_hull for none); hashed
    // only when set, so sessions without a hardpoint order keep their hashes.
    std::uint32_t target_hardpoint{attack_hull};
    std::uint64_t next_scan_frame{};
    // FO-01: where the move started; hashed only in move mode, so sessions without a squadron
    // move keep their hashes.
    math::Vec3 move_origin{};
    bool approach{};           // FA-07: still on the approach to `target`; ends once within strafe reach
    // FO-05, FO-06 (#452): hashed only when not idle, so sessions without a squadron attack-move
    // or guard keep their hashes.
    SquadronDiversion diversion{SquadronDiversion::idle};
    // #457 (FD-01 to FD-03, WU-25): the combat cell the squadron records, and whether it joined it.
    std::optional<CombatCell> cell{};
    bool joined{};
    // #687 (FM-23 to FM-26): the idle cell it holds, if any; its point is then `anchor`.
    std::optional<CombatCell> idle_cell{};
    // WSQ-10/WSQ-17, FO-10: the move's current straight segment and formation slot;
    // a squadron moved alone has zero slot offsets. Hashed only while set.
    std::optional<SquadronLane> lane{};
    std::optional<SquadronFormationState> formation{}; // WMV-17/18, independent of FA-07
    std::optional<SquadronAttackPath> attack_path{}; // SQAP v2, FS-40..42
    bool garrison_unit{}; // WU-37: birth provenance, retained independently of live members (GRSN).
    // FM-28: set while the squadron escorts a ship for a group order; hashed and saved only while set.
    std::optional<SquadronGroupOrder> group_order{};
    friend bool operator==(const SquadronState&, const SquadronState&) = default;
};

// FM-26: the point of the idle cell a squadron holds; during a wait (FT-08) its `anchor` is still its destination.
[[nodiscard]] inline const math::Vec3& idle_hold(const SquadronState& state) noexcept {
    return state.formation && state.formation->wait ? state.formation->wait->point : state.anchor;
}

struct SpawnEntryState {
    std::int32_t alive{};     // squadrons of this entry alive now
    std::int32_t remaining{}; // squadrons it may still launch; unlimited_reserve for no limit
    friend constexpr bool operator==(const SpawnEntryState&, const SpawnEntryState&) noexcept = default;
};

// FH-23b: an escort or guard is still on its way to its station until it holds an idle cell and its leader (null
// for a squadron without a live craft) is inside FM-20's 90-unit circle of the cell's point.
[[nodiscard]] bool escort_underway(const SquadronState& state, const math::Vec3* leader) noexcept;

// WSL-16/19: a single ship an authored entry launched; the hangar frees its slot when the ship is gone.
struct SpawnedShip {
    EntityId id{};
    std::uint32_t entry{};
    friend constexpr bool operator==(const SpawnedShip&, const SpawnedShip&) noexcept = default;
};

// A spawner's hangar (FL-01): hashed state.
struct SpawnerState {
    std::uint64_t next_service_frame{}; // the SPAWN_SQUADRON behaviour's next service
    std::uint64_t next_spawn_frame{};
    bool ready{};                       // the first service built the entries (FL-02)
    std::vector<SpawnEntryState> entries;
    std::vector<SpawnedShip> ships;     // single ships of ship entries alive now, ascending ID
    std::optional<std::uint32_t> selected_tech; // WSL-11: retained from first hangar setup
    std::uint64_t controller_output_ordinal{}; // ADR-020: successful shared-producer output rotation.
    bool ready_to_deploy{};             // FL-17: an eligible human hangar waits for its ability
    friend bool operator==(const SpawnerState&, const SpawnerState&) = default;
};

// The first service of a spawner entering the session at `frame` (FL-01): the frame plus a
// keyed draw of 0 to 29.
[[nodiscard]] SpawnerState initial_spawner(std::uint64_t seed, std::uint64_t frame, EntityId unit);

// What a service decided: the entry and bay of a squadron to launch, if any.
struct SpawnDecision {
    std::uint32_t entry{};
    std::uint32_t bay{}; // index in SpawnerProfile::bays
};

// One service of a spawner at `frame` (FL-02 to FL-06). `bay_intact` says, per bay, whether its
// hardpoint still stands. Updates the state; returns the launch, if any. Frames that are not the
// service frame change nothing.
[[nodiscard]] std::optional<SpawnDecision> service_spawner(const SpawnerProfile& profile, SpawnerState& state,
    std::uint64_t seed, std::uint64_t frame, EntityId unit, const std::vector<bool>& bay_intact,
    bool suspended = false, bool manual = false, std::optional<std::uint64_t> deploy_deadline = std::nullopt,
    bool garrison_enabled = true);

// FL-14: use the ordinary bay draw without changing authored reserve/alive counters.
[[nodiscard]] std::optional<std::uint32_t> free_garrison_bay(const SpawnerProfile& profile,
    std::uint64_t seed, std::uint64_t frame, EntityId unit, const std::vector<bool>& bay_intact);

// A launched squadron of `entry` left the session at `frame` (FL-08).
void squadron_lost(const SpawnerProfile& profile, SpawnerState& state, std::uint32_t entry, std::uint64_t frame);

// --- The fighter locomotor (FM, FA rules) --------------------------------------------------------

// Where a squadron member is and flies, as the craft phase reads it.
struct CraftView {
    EntityId id{};
    math::Vec3 position{};
    CraftState state{};
    const CraftProfile* profile{};
    math::TrigCache* trig_cache{}; // scratch owned by this craft
};

// FD-06 broad phase (#893): rows arrive in container/roster order after timer expiry.
// Rows with running chase timers cannot be chosen and are excluded. Spatial buckets
// only reject positions outside the attack-distance box; queries restore row order.
// The views must outlive the index and stay fixed while workers query it.
struct ChaseCandidate {
    CombatCell joined_cell{};
    TeamId team{};
    const CraftView* craft{};
};

// One phase partition owns these buffers. Clear between scanners, retain capacity
// between ticks; the returned span is valid until that partition's next query.
struct ChaseQueryScratch {
    std::vector<std::size_t> rows;
    std::vector<const CraftView*> result;
};

class ChaseCandidateIndex final {
public:
    explicit ChaseCandidateIndex(std::vector<ChaseCandidate> candidates);
    [[nodiscard]] std::span<const CraftView* const> query(const CraftView& self, CombatCell joined_cell,
        TeamId team, ChaseQueryScratch& scratch) const;

private:
    struct Cell {
        std::vector<std::size_t> rows;
        std::map<std::array<std::int64_t, 2>, std::vector<std::size_t>> positions;
    };
    std::vector<ChaseCandidate> candidates_;
    std::map<std::array<std::int32_t, 2>, Cell> cells_;
};

struct CombatProfile;
struct DurabilityProfile;
struct DurabilityState;

// FD-10: immutable start-of-frame model geometry and eligibility, behind a conservative sphere.
struct CraftObstacle {
    EntityId id{};
    math::Vec3 position{};
    math::Fixed radius{};
    const CombatProfile* geometry{};
    math::Mat3x4 transform{};
    const DurabilityProfile* durability_profile{};
    const DurabilityState* durability{};
    bool footprint_sphere{}; // FD-10: shapeless solid asteroid only; warned once when its type loads
};

// How a craft flies a dogfight this frame (#457, FD-01 to FD-07).
enum class DogfightFlight : std::uint8_t {
    none = 0,      // no dogfight: FA rules
    find_cell = 1, // FD-02: the target squadron records no cell yet
    cell = 2,      // FD-03 to FD-07: fight over `cell`
};

// FO-10 (#599): how a squadron of a group move flies this frame: along `direction` (a unit vector
// in the plane), its leader aiming `shift` units to the left of its look-ahead point, every craft
// forming up at `speed`.
struct LaneFlight {
    math::Vec3 direction{};
    math::Fixed shift{};
    math::Fixed speed{};
    bool individual_speed{}; // one member: use each craft's current maximum (AB-24)
};

// FD-65: current segment and mapped side correction, independent of target motion.
[[nodiscard]] core::Result<std::optional<LaneFlight>> squadron_attack_flight(
    const SquadronAttackPath& path, EntityId member, const math::Vec3& centre,
    math::Fixed speed, math::Fixed side_error_min, math::Fixed side_error_max);

// FD-68: half-plane progress is independent of current target/range. The leader
// advances all trackers; only admitted member movement marks each one started.
[[nodiscard]] std::uint32_t squadron_attack_segment(const SquadronAttackPath& path,
    EntityId leader, const math::Vec3& position) noexcept;
void advance_squadron_attack_path(SquadronAttackPath& path, EntityId leader,
    const math::Vec3& position, std::span<const EntityId> admitted);
void squadron_attack_combat_boundary(SquadronState& state, bool in_strafe_reach, bool shared_cell);

struct MotionRules;
// FS-40/FD-65: unobstructed squadron geometry retains the supplied legal end
// and current start facing. Prediction, obstacle mapping and clipping are UFS-34.
[[nodiscard]] core::Result<SquadronAttackRoute> plan_squadron_attack_route(
    const CraftProfile& craft, const MotionRules& rules, EntityId container,
    std::span<const EntityId> roster, std::uint64_t frame, const math::Vec3& centre,
    math::Fixed yaw, math::Fixed speed, const math::Vec3& destination,
    std::optional<math::Vec3> current_facing = std::nullopt);

// FM-20 (#6966): a squadron guarding a unit chases the unit's point. Outside `near_radius` of it
// the craft fly at their own maximum speed; inside, at most `speed_cap` (twice the guarded
// unit's maximum speed).
struct GuardChase {
    math::Fixed near_radius{};
    math::Fixed speed_cap{};
    friend constexpr bool operator==(const GuardChase&, const GuardChase&) noexcept = default;
};

// What one craft's frame reads (copied before the phase, never written by it).
struct CraftAvoidanceWork {
    std::uint64_t queries{}, triangles{};
};

struct CraftFrame {
    const CraftView* self{};
    const CraftView* leader{};        // the squadron's first live member (FM-10)
    math::Vec3 own_offset{};          // formation offsets of the craft and the leader
    math::Vec3 leader_offset{};
    math::Fixed formation_tolerance{};
    // The squadron's order: attack `target_position` (a unit of `target_radius`, `target_craft`
    // when it is a squadron, FA-06), or hold `hold` (FM-20, FM-21).
    bool attacking{};
    math::Vec3 target_position{};
    math::Fixed target_radius{};
    bool target_craft{};
    bool approach{};                  // FA-07: the squadron still flies its approach in formation
    math::Vec3 hold{};
    // WSQ-05: the craft is its own whole container (no team parent): it idles by itself, flying straight.
    bool teamless{};
    // WSQ-05: the speed a teamless craft idles toward (SquadronTable::space_idle_speed).
    math::Fixed idle_speed{math::Fixed::from_raw(math::Fixed::scale)};
    std::optional<GuardChase> guard{}; // FM-20: the hold is a guarded unit's moving point
    // AB-24: the craft's speed multiplier from its active abilities (1 without).
    math::Fixed speed_factor{math::Fixed::from_raw(math::Fixed::scale)};
    // FO-01: a player move toward `hold` (at full speed, in formation) instead of holding it.
    bool moving{};
    // WSQ-17, FO-10: the path direction, leader's sideways lane steer and the speed
    // every craft forms up at, including on a move alone.
    std::optional<LaneFlight> lane{};
    std::optional<LaneFlight> attack_lane{}; // FD-65: installed attack segment
    // #457: the squadron's dogfight, its combat cell, and the craft this one chases while its
    // chase timer runs (FD-05), null for none.
    DogfightFlight dogfight{DogfightFlight::none};
    CombatCell cell{};
    MapBox box{}; // WDF-05: the grids' low corner, for the cell point
    const CraftView* chase{};
    // FD-10: the ships to steer around, ascending ID.
    std::span<const CraftObstacle> obstacles{};
    math::TrigCache* trig_cache{}; // optional; the locomotor owns a local cache otherwise
    CraftAvoidanceWork* avoidance_work{}; // additive diagnostics; one writer per movement partition
};

struct CraftStep {
    math::Vec3 position{};
    CraftState state{};
    math::Quat rotation{};
    math::Fixed defense{}; // DG-26: the craft's defense adjustment this frame (out of combat), else 0
    bool closing{};        // FA-01: it closes on its target beyond the strafe reach (presentation, WU-25)
};

// The most an out-of-combat adjustment may lower a craft's defense: hits do at most 1 + this times
// their damage (FoC authors -1 on every craft that sets it; damage.cpp's Q24 bound assumes 1).
inline constexpr std::int64_t max_out_of_combat_defense = 1;

// FD-05: whether `self` can follow a craft at `target`: within its attack distance and within 90
// degrees of yaw and of pitch of its nose. Sets the yaw and pitch toward it (FM-02).
[[nodiscard]] core::Result<bool> in_follow_cone(const CraftView& self, const math::Vec3& target, math::Fixed& yaw,
    math::Fixed& pitch);

// FD-06: a chase lasts ten seconds.
inline constexpr std::uint64_t chase_frames = 300;

// FD-06/FD-25 (FSC-26): the serial chase-claim commit. `views` are in ascending ID; `scanners`
// index them in that order and `candidates[i]` lists scanner i's followable craft in cell/roster
// order. Claims run in object service rank, last-created craft first: each scanner whose timer
// has run out takes its first candidate whose timer has run out, and both timers restart.
void claim_chases(std::span<CraftView> views, std::span<const std::size_t> scanners,
    std::span<const std::vector<EntityId>> candidates, std::uint64_t frame_number);

// One frame of a craft's locomotor (FM-01 to FM-23, FA-01 to FA-06, FD-01 to FD-10).
[[nodiscard]] core::Result<CraftStep> step_craft(const CraftFrame& frame);

// FT-08: ends the formation's diversion. An idle squadron that held a point flies back to it from `from`;
// one that escorts or has a move left goes on with that.
void return_from_diversion(SquadronState& state, const math::Vec3& from, math::Fixed layer_z);
// FT-08: ends the formation's diversion, but first waits; a path it is still on is flown to its end.
void wait_to_return(SquadronState& state, const SquadronReturnWait& wait);
// A new diversion ends that wait and the rest of the old path.
void stop_waiting(SquadronState& state);
// WMV-17, FT-09: a squadron that diverts by itself does so in a formation of its own, with a new once-a-second clock;
// one on an attack-move keeps its clock.
void start_own_formation(SquadronState& state) noexcept;

// FT-09: a squadron's world box: its craft's boxes together.
struct FlightBox {
    math::Vec3 low{};
    math::Vec3 high{};
};
// FT-09: on every axis the centres are at most twice the boxes' summed half sizes apart.
[[nodiscard]] bool flight_boxes_meet(const FlightBox& left, const FlightBox& right) noexcept;
// One craft's world box; a craft without a model box is a point.
[[nodiscard]] core::Result<FlightBox> craft_world_box(const std::optional<CollisionBox>& box, const math::Mat3x4& placed);
// FO-07: each formation's minimum speed is at most 0.9 of the other's maximum.
[[nodiscard]] bool formation_speeds_suit(math::Fixed min_speed, math::Fixed max_speed,
    math::Fixed other_min, math::Fixed other_max) noexcept;

// `from` moved `distance` toward `to` in the plane, at most to it.
[[nodiscard]] core::Result<math::Vec3> step_toward(const math::Vec3& from, const math::Vec3& to, math::Fixed distance);

// FO-02 (#424): whether a squadron moving from `origin` to `destination` has arrived: its leader
// stands on or past the line through the destination square to the move in the plane (FoC's
// path-end half plane). Exact in raw Q24 units; a move of zero length has arrived.
[[nodiscard]] bool squadron_move_arrived(const math::Vec3& origin, const math::Vec3& destination,
    const math::Vec3& leader) noexcept;

// A squadron of a group move (#552, FO-07): its team container's position, its formation radius
// (FO-08: its farthest `Squadron_Offsets` slot plus its craft's soft radius), its craft's
// `Max_Speed` and `Min_Speed`, and its type with its craft's `Targeting_Max_Attack_Distance`
// (FO-09's row order).
struct GroupSquadron {
    math::Vec3 position{};
    math::Fixed radius{};
    math::Fixed max_speed{};
    math::Fixed min_speed{};
    TypeId type{};
    math::Fixed attack_distance{};
};

// Where one squadron of a group move flies: its slot, and its lane when it shares a formation
// with others (`formation` then holds the input index of the squadron that started it).
struct GroupSlot {
    math::Vec3 point{};
    std::optional<SquadronLane> lane{};
};

// FO-07 to FO-09 (#552, #599): where each squadron of one move to `destination` flies: squadrons
// moved together share a formation and take its rows' slots around the destination; a squadron
// alone flies to the destination. One slot per squadron, in input order, at the destination's
// height.
[[nodiscard]] core::Result<std::vector<GroupSlot>> squadron_group_slots(
    std::span<const GroupSquadron> squadrons, const math::Vec3& destination);

// A member of one formation on its move this frame (FO-10, FO-11, WMV-44): its container's
// or standalone object's position, lane, craft speeds, and member type's deceleration.
struct LaneMember {
    math::Vec3 position{};
    SquadronLane lane{};
    math::Fixed max_speed{};
    math::Fixed min_speed{};
    math::Fixed deceleration{}; // WMV-42/44: zero is the formation default, without flight fallback
    bool paced{}; // SMS-02: max_speed is the team's own speed override, which a lone squadron flies too
};

// FO-10, FO-11 (#599): how each squadron of one formation flies this frame: its leader's sideways
// steer toward its lane and the speed that keeps it level with its row, from every member's
// place along the path. One result per member, in input order.
[[nodiscard]] core::Result<std::vector<LaneFlight>> formation_lane_flight(std::span<const LaneMember> members,
    math::Fixed side_error_min, math::Fixed side_error_max);

// The facing of a unit launched along `direction` at `speed` (FL-06): yaw and pitch of the
// direction, no roll, velocity direction x speed.
[[nodiscard]] core::Result<CraftState> launch_state(math::Vec3 direction, math::Fixed speed);
// The rotation of a craft facing (FM-02).
[[nodiscard]] core::Result<math::Quat> craft_rotation(const CraftState& state);

// --- Spin-away deaths (#447, docs/behaviour/space-fighter-deaths.md SP rules) ---------------------

// A killed craft spinning away (SP-03 to SP-08). The craft itself left the session when it was
// killed; this is the dead copy that flies on until it explodes. Hashed state.
struct DeathSpin {
    EntityId unit{};           // the killed craft's ID
    TypeId type{};
    PlayerId owner{};          // the killed craft's owner (for visibility only)
    math::Vec3 position{};
    math::Fixed roll{};        // facing in degrees (FM-02)
    math::Fixed pitch{};
    math::Fixed yaw{};
    math::Vec3 velocity{};     // per frame, taken over from the craft (SP-03)
    math::Fixed spin_roll{};   // the accumulated roll; zero until a path is built (SP-04)
    bool path{};               // a path was built (a craft at rest builds none)
    std::array<math::Vec3, 4> points{}; // the path's control points (SP-05)
    std::array<math::Fixed, 3> lengths{}; // each segment's length
    math::Fixed travelled{};   // distance along the path
    friend bool operator==(const DeathSpin&, const DeathSpin&) = default;
};

// Whether a craft of `profile` killed at `frame` spins away (SP-02): one keyed draw in [0, 1]
// at most the chance.
[[nodiscard]] bool spins_away(const SpinAwayProfile& profile, std::uint64_t seed, std::uint64_t frame, EntityId unit) noexcept;

// The spin of a craft killed at `position` with flight `state` (SP-03): its pose and velocity,
// no path yet.
[[nodiscard]] DeathSpin start_spin(EntityId unit, TypeId type, PlayerId owner, math::Vec3 position, const CraftState& state);

// One service of a spin at `frame` (SP-04 to SP-08) for a craft type of `rate_of_turn` degrees
// per frame and `profile`. True when the spin ended this frame: the craft explodes where it is
// and leaves.
[[nodiscard]] core::Result<bool> step_spin(DeathSpin& spin, math::Fixed rate_of_turn, const SpinAwayProfile& profile,
    std::uint64_t seed, std::uint64_t frame);

// The rotation of a spin's facing (FM-02).
[[nodiscard]] core::Result<math::Quat> spin_rotation(const DeathSpin& spin);

} // namespace eawr::sim::tactical
