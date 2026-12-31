#pragma once

#include "eawr/diagnostics/memory_capacity.hpp"

#include "eawr/core/diagnostic.hpp"
#include "eawr/core/result.hpp"
#include "eawr/sim/state_hash.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/admission.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/content.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/sim/tactical/fog_cells.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/sim/tactical/land_duel.hpp"
#include "eawr/sim/tactical/land_garrison_pointer.hpp"
#include "eawr/sim/tactical/land_notices.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/object_turn.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/sim/tactical/tsw.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/tactical/story_battle.hpp"
#include "eawr/sim/tactical/victory.hpp"
#include "eawr/sim/tactical/visibility.hpp"
#include "eawr/sim/world.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::sim::tactical {

struct CraftState;
struct SquadronState;
struct TrackedFootprint;
struct LandPathRequest;

// ADR-020: one load-time deal of final deployed roots, after entry ID remapping.
// Existing shared_structure classifications are retained; reserves are not setup units.
[[nodiscard]] core::Result<void> split_initial_controllers(TacticalSetup& setup, const EconomyRules& economy);

// SAE-10: requested point, then ten-angle rings, clamped to playable XY bounds.
[[nodiscard]] std::optional<math::Vec3> reinforcement_search_candidate(const math::Vec3& requested,
    std::uint32_t attempt, math::Fixed yaw = {},
    const std::optional<std::array<math::Fixed, 4>>& bounds = std::nullopt);

namespace session_detail { class Tick; }

// #8670: stands in for the final-blow owner of a TacticalTick::deaths entry that is a script despawn, not a death.
inline constexpr PlayerId despawned_marker = std::numeric_limits<PlayerId>::max();
// TL-22: the same for a unit that hyperspaced away after its galactic link was cut: its galactic object stays.
inline constexpr PlayerId unlinked_marker = std::numeric_limits<PlayerId>::max() - 1;
// TL-22: and for one that kept its galactic link: its galactic object is lost, with no final blow.
inline constexpr PlayerId departed_marker = std::numeric_limits<PlayerId>::max() - 2;
[[nodiscard]] constexpr bool is_leave_marker(const PlayerId killer) noexcept { return killer >= departed_marker; }

struct TacticalTick {
    std::uint64_t completed_tick{};
    // The completed tick's state hash; empty when the session hashes off the stepping thread
    // (set_state_hasher), and then `state_hash` has it.
    std::string state_sha256;
    std::shared_ptr<const TacticalSnapshot> snapshot;
    // Warnings for commands whose unit orders were rejected at execution.
    std::vector<core::Diagnostic> diagnostics;
    // #636: the projectile phase's work this tick, a performance budget's deterministic measure
    // (not state, never hashed): the units its broad phase took from the space index, and those
    // that reached the exact collision tests.
    std::uint64_t projectile_candidates{};
    std::uint64_t projectile_exact_tests{};
    // #893: follow-cone calls in chase pairing; deterministic work, never hashed.
    std::uint64_t dogfight_cone_tests{};
    // The same hash either way (#637): ready, or pending on the session's state hasher.
    sim::StateHash state_hash;
    // Deterministic commit work (#892), excluded from canonical state and replay hashes.
    std::uint64_t registry_emplacements{};
    std::uint64_t registry_component_writes{};
    std::uint64_t staged_map_copies{};
    // WPR-55: deterministic production budgets, presentation diagnostics only, never hashed.
    std::uint64_t production_census_visits{};
    std::uint64_t bonus_profile_evaluations{};
    std::uint64_t capture_candidates{}; // WBP-04 deterministic broad-phase work, never hashed
    std::uint64_t capture_index_bodies{}; // additional index entries built in worker partitions
    std::uint64_t capture_prepare_bodies{}; // immutable capture inputs filled in worker partitions
    std::uint64_t capture_serial_bodies{}; // whole-world capture preparation on the stepping thread
    std::uint64_t blast_detonations{};
    std::uint64_t blast_recipients_examined{}; // WAD work contract: copied candidates per detonation
    std::uint64_t reinforcement_collision_queries{}; // diagnostics only, excluded from hashes
    std::uint64_t reinforcement_placement_ns{};
    // WR-21..28: fog, prevention, bounds, moving collision, static collision (diagnostics only).
    std::array<std::uint64_t, 5> reinforcement_rejections_by_check{};
    std::vector<AsteroidImpact> asteroid_impacts; // ordered service diagnostics, never hashed
    std::uint64_t asteroid_queries{};
    std::uint64_t asteroid_candidates{};
    // GC return hand-off: ordered stable IDs with final-blow owners, opt-in shared allocator
    // sessions only. Tick output, never new tactical state or replay/snapshot bytes. A unit that
    // an object script removed with Object.Despawn (WGT-12) is listed after the deaths with
    // `despawned_marker` in place of a final-blow owner: it left the battle, it did not die; one that hyperspaced away keeping
    // its galactic link (TL-22) carries `departed_marker`, and one whose link was cut `unlinked_marker`.
    std::vector<std::pair<EntityId, PlayerId>> deaths;
    // #3644: what the object-turn seam did with each use of this tick, in (unit, sequence) order; empty
    // without a provider or when none was due. Diagnostics only: never hashed, never in a snapshot.
    std::vector<ObjectTurnOutcome> object_turn;
    std::vector<DamageChange> damage_changes{}; // WCC-54: delivery order, never hashed
    // #7556: the canonical state this tick's hash was computed from; null unless set_state_bytes_kept asked for it.
    std::shared_ptr<const std::vector<std::uint8_t>> state_bytes{};
    std::vector<LandNotice> land_notices{}; // BA-L-04: service order, never hashed
    std::vector<LandDuelWin> duel_wins{}; // LDU-04: in pair order, never hashed
};

// Deterministic home of one tactical session. Commands are queued by submit() in
// canonical (tick, player, sequence) order whatever order players submit them in, and
// execute atomically in step(). Rules v1 moves and turns units that have a motion profile
// (#70), chooses targets and fires the weapons of units that have a combat profile (#73; shots
// are events, projectiles are #74), records orders, applies scripted damage to durable units
// (#72), services their hull and hardpoints, removes dead units, keeps each squadron's container
// on its craft (#271), decides the battle's outcome (#77), and publishes per-player sensor
// visibility.

class TacticalSession final {
    friend struct checkpoint_detail::Access;
public:
    // Child-state v1: content is supplied by the factory; only mutable battle state is saved.
    [[nodiscard]] core::Result<std::vector<std::uint8_t>> save_checkpoint_state() const;
    // Apply to a freshly constructed inactive session, never directly to a running battle.
    [[nodiscard]] core::Result<void> load_checkpoint_state(std::span<const std::uint8_t> bytes);
    // Optional land section. Space returns empty bytes and refuses a land payload.
    [[nodiscard]] core::Result<std::vector<std::uint8_t>> save_land_checkpoint_state() const;
    [[nodiscard]] core::Result<void> load_land_checkpoint_state(std::span<const std::uint8_t> bytes);
    [[nodiscard]] std::optional<LandDuelPose> land_duel_pose(EntityId id) const;
    [[nodiscard]] const LandMovement* land_movement() const noexcept;
    // A squad or one of its members. The retained search footprint survives member losses.
    // Borrowed until the session next steps. Null outside land or for an object with no request.
    [[nodiscard]] const LandPathRequest* land_path_request(EntityId object) const noexcept;
    // Diagnostics only (#12420), for the viewer's collision overlay: what the space tracking layers hold for each live
    // object at the completed tick, built by the same tracking_leaf the path finder's layers use (AV-02, AV-05), and the
    // slot radius a group move or an attack position keeps free for it (FM-04, OR-28), ascending ID. The leaf spans
    // the layer window containing this tick (AV-03), including a published plan across its landing (PC-09).
    // Empty without space avoidance. Changes no state and is never hashed or saved.
    [[nodiscard]] std::vector<TrackedFootprint> tracked_footprints() const;
    // WLAB-77: what a targeted order of this kind names in this land battle. Neither an object nor a point for a kind that
    // takes no target, that this battle does not model, or in a space battle.
    [[nodiscard]] AbilityTargetRule land_ability_target_rule(AbilityKind kind) const;
    // WLEN-06..11: the weather after the last completed tick; empty when the environment names no known scenario.
    [[nodiscard]] std::optional<LandWeatherView> land_weather() const;
    // LC-97/98: read-only selection filter for a host. Returns entrant roots for boarding
    // or the host itself for a selected carrier/structure with residents available to unload.
    // LR8-09: a carrier is left out while one of its residents has no good exit spot. Only a player's click asks this:
    // a script's unload order is accepted and waits.
    [[nodiscard]] std::vector<EntityId> land_garrison_units(PlayerId player, EntityId host,
        OrderKind order, std::span<const EntityId> selected) const;
    // LC-98: a passenger card asks about just this resident's exit on the physical host.
    [[nodiscard]] bool land_passenger_exit_open(EntityId host, EntityId occupant) const;
    // LR8-20: what a click on this host would do for the selection: entry (an own or allied host with room for one of
    // the eligible entrants), release (the selected host has residents) or nothing. Read only.
    [[nodiscard]] LandGarrisonPointer land_garrison_pointer(PlayerId player, EntityId host,
        std::span<const EntityId> selected) const;
    // The read-only garrison facts the Lua queries answer from (docs/behaviour/walks/land-ai.md, WLAI-36, WLAI-49..51).
    // The garrison row of a type; null without one or outside land.
    [[nodiscard]] const units::LandGarrisonData* land_garrison_rule(TypeId type) const noexcept;
    // The object that holds the occupants of a named host: the object itself, or for a squad the member that is the host.
    // invalid_entity_id when the named object hosts nobody.
    [[nodiscard]] EntityId land_garrison_host(EntityId object) const;
    // LR8-18: the slots free after the committed occupants, minus one for each entrant still on its way (LR8-03: a count,
    // not their slot values; an entrant that fades in is no longer pending). None for an object that is no host.
    [[nodiscard]] std::optional<std::int64_t> land_garrison_room(EntityId host) const;
    // The committed occupants (squads), per host the last boarded first (LC-98).
    struct LandGarrisonResident {
        EntityId host{}, entrant{};
        TypeId type{};
        PlayerId owner{};
        math::Vec3 position{}; // where the squad went in
        std::vector<EntityId> members;
    };
    [[nodiscard]] std::vector<LandGarrisonResident> land_garrison_residents() const;
    [[nodiscard]] const LandOccupancy* land_occupancy() const noexcept;
    // LC-58..61: each bombing run row of a land battle, ascending player (empty outside land). A run under way lists its
    // bombers: where each flies, its pitch in degrees (climbing positive) on the run's heading (turns), its path end, its
    // marker and its state (0 approaching, 1 attacking, 2 leaving).
    struct LandBombingView {
        struct Bomber {
            math::Vec3 position{}, end{}, marker{};
            math::Fixed pitch{};
            std::uint8_t state{};
            EntityId object{invalid_entity_id}; // the live bomber
        };
        PlayerId player{};
        bool available{}, active{};
        std::uint64_t available_frame{};
        std::optional<std::uint64_t> last_run_frame;
        math::Fixed heading{};
        std::vector<Bomber> bombers;
    };
    [[nodiscard]] std::vector<LandBombingView> land_bombing_runs() const;
    // R-SEL-03: the map light this land battle started in (LandSessionContent::lights); 0 outside land. It never changes.
    [[nodiscard]] std::uint32_t land_light() const noexcept;
    // LC-51, LR5-05..19: the companies of a land battle that are on their way down, ascending landing number (empty outside
    // land). `phase` is 0 waiting, 1 landing, 2 unloading, 3 departing; `phase_frame` the frame it began; `phase_length` the
    // clip's length in logical frames for landing and departing (0 = no clip: the phase is skipped); `hold_until` the unload
    // timer's expiry; `groups_done` the group cursor; `deployed` the created objects still locked and unselectable (ascending).
    // `transport_z` is terrain height plus the transport's Hover_Offset at the landing point.
    struct LandLandingView {
        std::uint64_t sequence{};
        PlayerId owner{};
        TypeId company{};
        math::Vec3 position{};
        std::uint64_t created_frame{};
        std::uint8_t phase{};
        std::uint64_t phase_frame{}, hold_until{};
        std::uint32_t phase_length{}, groups_done{};
        math::Fixed yaw{}, transport_z{};
        std::vector<EntityId> deployed;
    };
    [[nodiscard]] std::vector<LandLandingView> land_landings() const;
    [[nodiscard]] std::vector<LandTroopDrop> land_troop_drops() const;
    // LR5-14..17: borrow the locked ids for one transport until the next step or restore.
    // Null past the last transport. Takeoff has an empty span and no pending purchase.
    [[nodiscard]] std::optional<std::span<const EntityId>> land_pending_deployment(std::size_t index) const noexcept;
    [[nodiscard]] bool land_purchase_pending(PlayerId owner, std::uint64_t token) const noexcept;
    [[nodiscard]] const LandCompanyBinding* land_company_binding(TypeId type) const noexcept;
    TacticalSession(TacticalSession&&) noexcept;
    TacticalSession& operator=(TacticalSession&&) noexcept;
    ~TacticalSession();

    TacticalSession(const TacticalSession&) = delete;
    TacticalSession& operator=(const TacticalSession&) = delete;

    // `sensors` is the sensor table of the content the setup's content identity names
    // (validate_sensors); without one no unit reveals anything beyond its own team.
    // `durability` is that content's durability table (validate_durability); a unit whose type
    // has no profile has no health, takes no damage and never dies. `motion` is its motion table
    // (validate_motion); a unit whose type has no profile never moves or turns. `fog` is the
    // map's fog grid (validate_fog_rules, #274); without it, visibility uses exact range tests.
    // `combat` is its combat table (validate_combat); a unit whose type has no profile never
    // targets or fires (#73). `victory` is its skirmish's victory rules (validate_victory); without
    // them the session never decides an outcome (#77). `abilities` is its ability table
    // (validate_abilities, #76); a unit whose type has no ability profile has no abilities.
    // `economy` is its skirmish's economy (validate_economy, #530): credits, income, the build
    // queues and hyperspace arrival; without it the session has no economy and every buy, cancel
    // or reinforce is rejected. `map_box` is the space map's box, whose low corner both fighter
    // grids start from (WDF-05); the default lays them from the world origin.
    [[nodiscard]] const std::optional<BattleControllerPolicy>& controller_policy() const noexcept;
    [[nodiscard]] const TacticalSetup& initial_setup() const noexcept;
    // Effective prebattle roles may change the roster while the child is held at tick zero.
    // Never used to restore a checkpoint or to redistribute a running battle.
    [[nodiscard]] core::Result<void> set_initial_controller_policy(BattleControllerPolicy policy);
    [[nodiscard]] static core::Result<TacticalSession> create(const TacticalSetup& setup,
        std::span<const SensorProfile> sensors = {}, const DurabilityTable& durability = DurabilityTable{},
        const MotionTable& motion = MotionTable{}, const std::optional<FogRules>& fog = std::nullopt,
        const CombatTable& combat = CombatTable{}, const VictoryRules& victory = VictoryRules{},
        const AbilityTable& abilities = AbilityTable{},
        const EconomyRules& economy = EconomyRules{}, const MapBox& map_box = MapBox{},
        core::LoadNoteBuffer* load_notes = nullptr);
    // Creates the setup session and submits every recorded command.
    [[nodiscard]] static core::Result<TacticalSession> from_replay(const TacticalReplay& replay,
        std::span<const SensorProfile> sensors = {}, const DurabilityTable& durability = DurabilityTable{},
        const MotionTable& motion = MotionTable{}, const std::optional<FogRules>& fog = std::nullopt,
        const CombatTable& combat = CombatTable{}, const VictoryRules& victory = VictoryRules{},
        const AbilityTable& abilities = AbilityTable{},
        const EconomyRules& economy = EconomyRules{}, const MapBox& map_box = MapBox{},
        core::LoadNoteBuffer* load_notes = nullptr);
    // The same two with the content as one value.
    [[nodiscard]] static core::Result<TacticalSession> create(const TacticalSetup& setup,
        const TacticalContent& content, core::LoadNoteBuffer* load_notes = nullptr);
    [[nodiscard]] static core::Result<TacticalSession> from_replay(const TacticalReplay& replay,
        const TacticalContent& content, core::LoadNoteBuffer* load_notes = nullptr);

    // Rejects, without changing the session, an unknown or non-commandable issuer, a
    // malformed payload, a command for a tick that has already executed, and a command
    // whose (tick, sequence) does not follow the issuer's previous submission.
    // #12483: a session takes max_commands orders. Half of them are reserved in equal parts for its players and controller
    // seats, so an issuer that floods is refused (resource_limit) while the others still have their part.
    [[nodiscard]] core::Result<void> submit(const PlayerCommand& command);
    // Lowers the order limit below max_commands (never raises it), for tests that need the limit reached without writing a
    // million orders. Not saved.
    void set_order_bound(std::uint64_t bound) noexcept;
    // #10201 (docs/behaviour/tactical-time-controls.md TM-10a): a solo purchase, cancellation or call-in runs at
    // once in the paused frame. Queue changes or births are visible immediately and no world service runs (nothing
    // moves, fires or earns; the completed tick stays). `command.key.tick` must be the completed tick. Success(true): it ran and is
    // recorded (record() lists it in `paused_frame`); success(false): nothing changed and the caller submits it as usual, so it
    // runs in the next tick (land battles, debug commands, a birth the paused frame cannot make). Replays, saves and lockstep
    // sessions never call it; a replay marks its recorded commands with mark_paused_frame().
    // Live keys must follow all previously executed paused keys. On deferral submit with
    // the issuer's next free sequence, just like any order overtaken by a paused command.
    [[nodiscard]] core::Result<bool> execute_in_paused_frame(const PlayerCommand& command);
    [[nodiscard]] core::Result<bool> reinforce_in_paused_frame(const PlayerCommand& command);
    // Marks the queued command `key` (already submitted) as one that ran in the paused frame before its tick; step() and
    // run_paused_frame() run it there, first, in key order.
    void mark_paused_frame(const CommandKey& key);
    // Runs the marked commands whose tick is the completed tick. step() does this itself; a restore calls it after the last tick.
    [[nodiscard]] core::Result<void> run_paused_frame();
    // CP-1/CP-2: trusted binding from agreed setup, never from the incoming payload.
    // A sealed seat router derives faction_sequence in canonical seat order (ADR-020).
    [[nodiscard]] core::Result<AdmittedSeatCommand> submit_human(const SeatBinding& binding,
        const SeatCommand& command, std::uint64_t faction_sequence);
    // Fails without changing the session at completed tick max_ticks, so record() always
    // stays within the replay tick limit.
    [[nodiscard]] core::Result<TacticalTick> step(const PartitionExecutor& executor);
    // #637: with a hasher, step() encodes the completed tick's canonical state and leaves its
    // SHA-256 to the hasher, off the stepping thread; TacticalTick::state_hash then resolves to
    // the digest the synchronous path returns in state_sha256. Null (the default) hashes on the
    // stepping thread. The hasher is not state: it never changes a hash or a replay.
    void set_state_hasher(std::shared_ptr<StateHasher> hasher) noexcept;
    // Whether step() encodes and hashes each completed tick (default always). With on_demand a
    // step skips both and the tick's state_sha256 / state_hash stay empty; state_sha256() and
    // canonical_state_bytes() still give the current state's hash on request. Applies from the
    // next step; call it between steps (the live session does, under its session lock). Not
    // state: it never changes a hash that is computed, a snapshot or a replay.
    void set_state_hash_policy(StateHashPolicy policy) noexcept;
    [[nodiscard]] StateHashPolicy state_hash_policy() const noexcept;
    // #7556: with true a step that hashes also hands its canonical encoding out in TacticalTick::state_bytes, so a
    // desync check of that tick does not encode the same state again. Off by default (the buffer is large). Not state.
    void set_state_bytes_kept(bool kept) noexcept;
    // Diagnostic publication only; changing it leaves canonical state/checkpoints identical.
    void set_damage_notifications(bool enabled) noexcept;
    struct PredictionPathWork {
        std::uint64_t units_visited{}, plans_copied{}, cached_plans{};
    };
    // PL-01: derived presentation work only; stock keeps all three counts zero.
    [[nodiscard]] PredictionPathWork prediction_path_work() const noexcept;
    // #3644: installs (or, with null, removes) the object-turn provider. Not state: a session with none
    // installed steps exactly as before. The provider is called from inside step(), at the seam after the
    // ability service and its special handlers and before tracking, late impacts and the commands (see
    // object_turn.hpp and docs/simulation.md). While either provider call runs, step(), submit(),
    // submit_human(), submit_object_turn(), set_object_turn_service(), load_checkpoint_state(),
    // stage_spawn(), stage_remove(), configure_retreat() and request_projectile_explosion() fail or
    // refuse (the re-entrancy guard); the void setters cannot, and a provider must not call them.
    [[nodiscard]] core::Result<void> set_object_turn_service(std::shared_ptr<ObjectTurnService> service);
    // Content admission at script binding (also after checkpoint reconstruction).
    // Sorted type IDs omit automatic decisions, preserving manually usable abilities.
    [[nodiscard]] core::Result<void> omit_object_script_decisions(std::span<const TypeId> types);
    // Replay input: a use the world applies at the seam of `record.tick` (no provider needed). Like
    // submit(), it refuses a tick that has already executed and keeps (tick, unit, sequence) strictly
    // increasing within the session. A tick that has a recorded use must not also have a due provider.
    [[nodiscard]] core::Result<void> submit_object_turn(const ObjectTurnRecord& record);
    // Optional caller-owned profiling clock: begin/end of serial commit sections, never state.
    void set_commit_observer(std::function<void(std::string_view, bool)> observer);

    // Diagnostics only: actual placement matrix builds, excluding yaw extraction and spin poses.
    struct TickWork {
        std::uint64_t level_matrix_builds{};
        std::uint64_t banked_matrix_builds{}; // BK-05 uses a distinct quaternion
        std::uint64_t pad_death_membership_work{}; // WBP-27: queries/comparisons, never hashed
        std::uint64_t concentrate_queries{}, concentrate_candidates{}, concentrate_batches{};
        std::uint64_t corrupt_queries{}, corrupt_candidates{}, corrupt_recipients{};
        std::uint64_t avoidance_queries{}, avoidance_triangles{}; // FD-10 narrow-query work, never hashed
    };
    [[nodiscard]] TickWork tick_work() const noexcept;
    [[nodiscard]] std::uint64_t completed_tick() const noexcept;
    // TSW-02: the super weapon record of `id`; none for an object without one. A read seam for tests and the later
    // switch presenter (whose snapshot view is its own ticket); the record is simulation state, never a published copy.
    [[nodiscard]] std::optional<TswState> tsw_state(EntityId id) const;
    // TSW-09/10: the victory hold, the destroyed targets and the planet fact. `tsw_planet_destroyed` is what the
    // galactic side reads into BattleResult::planet_destroyed.
    [[nodiscard]] TswWorld tsw_world() const;
    // WST-45: the story battle's victory waits, held tests and retreat blocks; empty outside a story battle.
    [[nodiscard]] const StoryWorld& story_world() const noexcept;
    [[nodiscard]] bool tsw_planet_destroyed() const noexcept;
    // TSW-04: the gate of both requests as it stands now (the conflict exists, its planet stands and may be destroyed, and
    // this battle has not destroyed it). False without a TSW setup. The script readiness call reads it with the phase.
    [[nodiscard]] bool tsw_gate_open() const noexcept;
    [[nodiscard]] BattleDomain domain() const noexcept;
    // DC-4 #8372: whether this battle permits debug commands (replay header tag 21), and what its debug commands so far
    // amount to (count 0: none, the battle is clean). The tally is read off the executed commands, not stored.
    [[nodiscard]] bool debug_permitted() const noexcept;
    [[nodiscard]] DebugUse debug_use() const noexcept;
    // DC-7 #8374: the debug commands executed from ordinal `from_ordinal` on (bounded by `limit`), for the per-cheat announcement.
    [[nodiscard]] std::vector<DebugUseRecord> debug_use_records(std::uint64_t from_ordinal, std::size_t limit = 64) const;
    [[nodiscard]] EntityId next_entity_id() const noexcept;
    [[nodiscard]] std::uint64_t rng_state() const noexcept;
    // Campaign-only policy. Entry content supplies authored times and actor qualifications.
    [[nodiscard]] core::Result<void> configure_retreat(RetreatConfig config);
    [[nodiscard]] std::vector<RetreatView> retreat_views() const;
    [[nodiscard]] const RetreatState& retreat_state() const noexcept;
    [[nodiscard]] std::span<const DepartureControl> departure_controls() const noexcept;
    [[nodiscard]] std::span<const PlayerId> basic_ai_players() const noexcept;
    [[nodiscard]] std::span<const Player> players() const noexcept;
    [[nodiscard]] std::span<const SensorProfile> sensors() const noexcept;
    [[nodiscard]] const DurabilityTable& durability() const noexcept;
    [[nodiscard]] const AbilityTable& abilities() const noexcept;
    [[nodiscard]] const SpaceMovementRules& space_movement_rules() const noexcept;
    [[nodiscard]] const SpaceMovementRules& initial_space_movement_rules() const noexcept;
    [[nodiscard]] const MotionTable& motion() const noexcept;
    [[nodiscard]] const CombatTable& combat() const noexcept;
    [[nodiscard]] const VictoryRules& victory() const noexcept;
    [[nodiscard]] const EconomyRules& economy() const noexcept;
    [[nodiscard]] const MapBox& map_box() const noexcept;
    // #530: each economy player's credits, queues and pool, ascending player ID; empty without
    // economy rules.
    [[nodiscard]] std::span<const PlayerEconomy> ledgers() const noexcept;
    // SAE-03: read-only admission uses the same menu, availability and requirements as buy.
    // Local pending buys project capture gains only. They never enter a ledger.
    [[nodiscard]] bool build_allowed(PlayerId player, EntityId producer, TypeId type,
        std::span<const TypeId> pending_buys = {}) const;
    [[nodiscard]] const BuildOption* build_option(PlayerId player, EntityId producer, TypeId type) const;
    [[nodiscard]] ProductionCounts production_counts(PlayerId player, TypeId type) const;
    [[nodiscard]] const std::map<EntityId, PadState>& pads() const noexcept;
    [[nodiscard]] const std::map<EntityId, ConstructionState>& construction() const noexcept;
    [[nodiscard]] bool pad_sale_allowed(PlayerId player, EntityId child, bool single_step = false) const;
    [[nodiscard]] core::Result<bool> pad_build_allowed(PlayerId player, EntityId pad) const;
    // #530: the arriving units (PU-35), by ID.
    [[nodiscard]] const std::map<EntityId, ArrivalState>& arrivals() const noexcept;
    // WR-13/15: read-only point verdict for a preview; the command rechecks before creation.
    struct PlacementWork {
        std::uint64_t predictions{}; // diagnostics only: samples materialized for this query
        std::uint64_t collision_queries{};
        std::uint64_t nanoseconds{};
        std::array<std::uint64_t, 5> rejections{};
    };
    // SAE-10: live AI search input; the replay records the resolved ordinary point only.
    struct ReinforcementSearch {
        std::uint64_t token{};
        std::uint32_t attempt{}; // 0 requested point, 1 + ten candidates per 500-unit ring
    };
    struct ReinforcementSearchResult {
        std::uint32_t next_attempt{};
        std::uint32_t candidates{};
        std::uint64_t predictions{}; // extra predictions materialized by the ring, diagnostics only
        std::uint64_t nanoseconds{}; // diagnostics only, never used by search decisions
        math::Vec3 position{};
        bool valid{};
    };
    [[nodiscard]] core::Result<void> submit_reinforcement_search(const PlayerCommand& command,
        ReinforcementSearch search);
    [[nodiscard]] std::optional<ReinforcementSearchResult> reinforcement_search_result(
        PlayerId player, std::uint64_t token) const;
    // WAS-07, WR-80: completed skirmish room, absent outside land or without reinforcement rules.
    [[nodiscard]] std::optional<std::int64_t> land_reinforcement_room(PlayerId player) const;
    [[nodiscard]] core::Result<bool> reinforcement_point(PlayerId player, TypeId type, const math::Vec3& point,
        PlacementWork* work = nullptr, std::optional<math::Fixed> facing_yaw = {}) const;
    // The decided battle (#77, docs/behaviour/space-victory.md), or nothing while undecided.
    [[nodiscard]] const std::optional<BattleOutcome>& outcome() const noexcept;
    // Live units in ascending ID; a unit leaves the list when its hull reaches zero.
    [[nodiscard]] std::vector<UnitState> units() const;
    // The same units in the same order, as entity, type and owner only: no component gathering or state copies.
    [[nodiscard]] std::vector<UnitIdentity> unit_identities() const;
    // Const completed-world read, safe during a worker phase with no world writes.
    // Copies only UnitState, without gathering unrelated service components.
    [[nodiscard]] std::optional<UnitState> unit_state(EntityId unit) const;
    // The finished child of every pad that holds one, ascending pad.
    [[nodiscard]] std::vector<StandingPadChild> pad_children() const;
    // The committed components of one live unit, for readers that need a field or two of each: the values durability_state,
    // combat_state, motion_state and ability_state would copy (weapons, hardpoints, path nodes), null where those return
    // nothing. One lookup, no copies. Valid until the session's next change; safe during a worker phase with no world writes.
    struct UnitComponents {
        const DurabilityState* durability{};
        const CombatState* combat{};
        const MotionState* motion{};
        const AbilityState* abilities{};
    };
    [[nodiscard]] UnitComponents unit_components(EntityId unit) const noexcept;
    // The script references (script_creation_namespace bit) of live objects a direct creation made, with the object's ID,
    // ascending by reference. Empty while no script has created a unit.
    [[nodiscard]] std::vector<std::pair<std::uint64_t, EntityId>> script_references() const;
    // TL-20: the owner of the script reinforcement with this base reference while it still waits to arrive, else nothing.
    [[nodiscard]] std::optional<PlayerId> waiting_creation_owner(std::uint64_t reference) const noexcept;
    // TL-20: whether `references` are exactly the creations made in the issuer's name that wait, in creation order, and no
    // command pending for the next step makes or polls one of the issuer's first.
    [[nodiscard]] bool polls_every_waiting_creation(PlayerId issuer, std::span<const EntityId> references) const noexcept;
    // Live squadrons in ascending container ID, each with its live craft (#271).
    [[nodiscard]] std::span<const Squadron> squadrons() const noexcept;
    // The retail fog cells of a session bound to fog rules (#274); null otherwise.
    [[nodiscard]] const FogCells* fog_cells() const noexcept;
    // Projectiles in flight, ascending ID; always empty without damage rules (#74).
    [[nodiscard]] std::span<const Projectile> projectiles() const noexcept;
    // WAD-05: a deterministic service request; processed once on the next step at current position.
    [[nodiscard]] bool request_projectile_explosion(std::uint64_t projectile_id);
    // The unit's health, or nothing when it is not live or its type has no durability profile.
    [[nodiscard]] std::optional<DurabilityState> durability_state(EntityId unit) const;
    // TL-09: one queued scripted-damage command (HD-30) on a unit: the amount, the target (a hardpoint index or the hull),
    // and the unit's Set_Cannot_Be_Killed flag as the same script left it before the call (nothing: the unit's own flag).
    struct ScriptedHit {
        math::Fixed amount{};
        std::uint32_t target{hull_target};
        std::optional<bool> cannot_be_killed{};
    };
    // TL-09: what `hits` leave of the unit, applied in order to a copy of its health the way the scripted-damage command
    // applies each (shields first under the damage rules, the unit's take-damage mode, the cannot-be-killed rescue), and
    // the profile they were applied under. The session is unchanged. Nothing when the unit is not live or has no durability
    // profile; a hit that kills the unit leaves its hull at zero and the hits after it are skipped.
    struct ScriptedDamagePreview {
        DurabilityProfile profile;
        DurabilityState state;
    };
    [[nodiscard]] std::optional<ScriptedDamagePreview> preview_scripted_damage(EntityId unit, std::span<const ScriptedHit> hits) const;
    // The unit's abilities (#76), or nothing when it is not live or its type has none.
    [[nodiscard]] std::optional<AbilityState> ability_state(EntityId unit) const;
    // WLAB-08 (land): the tick a Force-disabling carrier's scan last reached the unit, while the stamp is kept (a stamp older
    // than the window is dropped by the next scan). Nothing for a space session, a unit never reached, or a stamp already dropped.
    [[nodiscard]] std::optional<std::uint64_t> land_force_disable_stamp(EntityId unit) const;
    // LBS-02..04 (land): the base shields of the battle in ascending object order, with their committed state. `up` is the
    // raised dome; `upgraded` the owner's base shield cards when the state was last set. Empty for a space session.
    using LandBaseShieldView = tactical::LandBaseShieldView;
    [[nodiscard]] std::vector<LandBaseShieldView> land_base_shields() const;
    // LC-62/65 (land): whether a raised base shield of any owner with a positive radius holds the point, by 3D distance
    // strictly below that radius. The bombing run and bombardment target checks.
    [[nodiscard]] bool land_base_shield_covers(const math::Vec3& point) const;
    // LBS-07/09 (land): the units on the edge of a raised hostile base shield dome, ascending, with the shield and the point
    // where the unit's segment toward the shield centre met the dome (where its penetration particle stands).
    struct LandShieldCrossingView {
        EntityId unit{}, shield{};
        math::Vec3 contact{};
        friend bool operator==(const LandShieldCrossingView&, const LandShieldCrossingView&) = default;
    };
    [[nodiscard]] std::vector<LandShieldCrossingView> land_shield_crossings() const;
    // WLAB-12..15, 37 (land): what the active abilities of a unit supply to the land speed, formation and combat contexts
    // (#1451 and land combat read it; nothing in the land session applies it yet). The multipliers are the product over the
    // unit's active abilities (1 with none). `spacing` is Spread_Out_Spacing_Coefficient while the unit's company container
    // is spread out, else 1. Nothing when the unit is not live or the session is not a land battle.
    struct LandAbilityInputs {
        math::Fixed speed{math::Fixed::from_raw(math::Fixed::scale)};
        math::Fixed cause_damage{math::Fixed::from_raw(math::Fixed::scale)};
        math::Fixed take_damage{math::Fixed::from_raw(math::Fixed::scale)};
        math::Fixed weapon_delay{math::Fixed::from_raw(math::Fixed::scale)};
        math::Fixed spacing{math::Fixed::from_raw(math::Fixed::scale)};
        std::optional<bool> allow_target_diminishing_firepower{}; // the last active ability that authors the flag
    };
    [[nodiscard]] std::optional<LandAbilityInputs> land_ability_inputs(EntityId unit) const;
    // WLAB-16/17 (land): what JET_PACK and DEPLOY left on a unit: the locomotor in use (0 the primary, 1 the secondary), whether it
    // is deployed, and a jump that was ordered and not yet taken by the land movement (#7084) with its point. A live unit without
    // a record reads as the default; nothing for a unit that is not live or a session that is not a land battle.
    struct LandAbilityMotionView {
        std::uint8_t locomotor{};
        bool deployed{}, jump_pending{};
        math::Vec3 jump_point{};
        // WLAB-16 (#7084): the jump's phase (0 none, 1 waiting for the lift-off, 2 flying, 3 coming down) and, while flying, the
        // body's position (the movement body already stands at the landing point).
        std::uint8_t jump_phase{};
        math::Vec3 jump_position{};
        // WLAB-19, WLAB-71: the unit's current projectile index (0 the first projectile type, 1 the second). The land weapon fire
        // does not read it yet (#1451): that consumer takes it as its input.
        std::uint8_t projectile{};
    };
    [[nodiscard]] std::optional<LandAbilityMotionView> land_ability_motion(EntityId unit) const;
    // WLAB-17/WBP-13: world socket of a live independent builder at held DEPLOY.
    // A placement alone grants no permission to build.
    [[nodiscard]] std::optional<math::Vec3> land_builder_attachment(EntityId member) const;
    // Held, terrain-resolved physical member. Use pad_build_allowed for player and empty-site checks.
    [[nodiscard]] const LandSessionContent::BuilderSeller* land_builder_seller(EntityId member) const;
    // The unit's movement, or nothing when it is not live or its type has no motion profile.
    [[nodiscard]] std::optional<MotionState> motion_state(EntityId unit) const;
    // Diagnostic const query at a completed tick; caller excludes concurrent stepping.
    [[nodiscard]] diagnostics::MemoryCapacity memory_capacity() const;

    // PC-08 (#520): the path searches running in slices now, and the memory they hold (their
    // copied layer views and search scratch). Diagnostics only: not state.
    struct SlicedSearchUse {
        std::size_t searches{};
        std::size_t bytes{};
    };
    [[nodiscard]] SlicedSearchUse sliced_searches() const noexcept;
    // The unit's bank roll in degrees (#351), or nothing when it is not live or its type has no
    // motion profile.
    [[nodiscard]] std::optional<math::Fixed> roll_degrees(EntityId unit) const;
    // The unit's targets and fire cycle, or nothing when it is not live or its type has no combat profile.
    [[nodiscard]] std::optional<CombatState> combat_state(EntityId unit) const;
    // A squadron craft's flight (#457: its chase), or nothing when it is not a live craft.
    [[nodiscard]] std::optional<CraftState> craft_state(EntityId craft) const;
    // A squadron's orders (#457: its combat cell), by team container, or nothing.
    [[nodiscard]] std::optional<SquadronState> squadron_state(EntityId container) const;
    // The same squadron without the copy, null when there is none; valid as unit_components() is.
    [[nodiscard]] const SquadronState* find_squadron_state(EntityId container) const noexcept;
    [[nodiscard]] std::size_t pending_command_count() const noexcept;
    // Accepted commands awaiting execution, in canonical key order. Checkpoint capture uses
    // this copy to verify that the owner's command log contains the exact pending queue.
    [[nodiscard]] std::vector<PlayerCommand> pending_commands() const;
    [[nodiscard]] std::vector<std::uint8_t> canonical_state_bytes() const;
    // The same bytes through the parallel record phase the tick's own hash uses (#5519), with the serial encoder as the
    // fallback. For the lockstep exchange of a galactic session that holds a child battle.
    [[nodiscard]] std::vector<std::uint8_t> canonical_state_bytes(const PartitionExecutor& executor) const;
    [[nodiscard]] std::string state_sha256() const;
    [[nodiscard]] std::shared_ptr<const TacticalSnapshot> snapshot() const noexcept;

    // The replay of this session so far: its setup, final tick = completed tick, and
    // every executed command (accepted or rejected at execution) in canonical order.
    // Every use the object-turn provider issued at the seam, applied or refused, is in `object_turns`, in
    // (tick, unit, sequence) order; the record is empty only when no use was issued.
    [[nodiscard]] TacticalReplay record() const;
    // record()'s commands without copying the setup; valid until the next step or restore.
    [[nodiscard]] std::span<const PlayerCommand> executed_commands() const noexcept;
    // The setup and commands from the most recently completed tick, in replay order.
    [[nodiscard]] TacticalReplay record_last_tick() const;
    // The replay through the next tick (#615): record() with the final tick one past the
    // completed tick and that tick's queued commands. A failed step changes nothing, so after a
    // failure this replays up to and including the failing tick.
    [[nodiscard]] TacticalReplay record_through_next_tick() const;

    // Test seam: changes only private ECS storage order. Authoritative ordering is unchanged.
    void scramble_storage_for_testing();
    // Test seam: runs the production census over the live units on `executor` and compares its per-key totals,
    // and the incrementally maintained committed totals, with a plain recount. Leaves every state unchanged.
    [[nodiscard]] bool ownership_census_matches_recount_for_testing(const PartitionExecutor& executor);

    // Scenario staging seam (sim_headless --scenario, docs/traces.md): adds a unit with the next
    // stable ID, or removes a live unit, between two ticks, as the original-game recorder does.
    // Neither is a replay command, so record() does not reproduce a session staged this way.
    // `unit.entity_id` is ignored; the unit starts with no order at full health.
    [[nodiscard]] core::Result<EntityId> stage_spawn(const UnitState& unit);
    [[nodiscard]] core::Result<void> stage_remove(EntityId unit);

private:
    core::Result<bool> admit_paused(const PlayerCommand& command, bool call_ins_only);
    // submit()'s checks before the queue: the command's shape, provenance, controller and tick.
    [[nodiscard]] core::Result<void> admit(const PlayerCommand& command) const;
    friend class session_detail::Tick;
    class Impl;
    explicit TacticalSession(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

} // namespace eawr::sim::tactical
