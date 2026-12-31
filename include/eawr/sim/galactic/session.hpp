#pragma once
#include "eawr/sim/galactic/hero_return.hpp"
#include "eawr/sim/galactic/history.hpp"

#include "eawr/core/diagnostic.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/core/result.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/events.hpp"
#include "eawr/sim/galactic/graph.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/replay.hpp"
#include "eawr/sim/galactic/scoring.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include "eawr/sim/galactic/native_invasion.hpp"
#include "eawr/sim/galactic/types.hpp"
#include "eawr/sim/state_hash.hpp"
#include "eawr/sim/world.hpp"

#include <array>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <variant>

namespace eawr::sim::galactic {
namespace session_detail { struct NativeProductionAdmission; }

[[nodiscard]] bool same_planet_faction(std::span<const GalacticPlayer> players, PlayerId current, PlayerId requested);

// The state hash's sections, in their fixed order (encoding `eawr-galactic-state-v1`). A section
// re-encodes and re-hashes only in a tick whose commit changed it; a clean section reuses its
// digest, and the result always equals a from-scratch hash. Later sections (production,
// conflicts, victory, script hosts) are appended to this list with the work that owns them.
enum class StateSection : std::uint16_t {
    session = 0, // seed, identities, rules, clock (not the speeds), next entity ID, debug flag, seat table
    players = 1,
    planets = 2,
    routes = 3,
    fleets = 4,
    graph = 5, // only present for setups with graph rules
    fleet_control = 6, // coordinator-reserved, opt-in after graph
    movement = 7, // coordinator-reserved, opt-in after fleet control
    production = 8, // coordinator-reserved, opt-in queues
    control = 9, // coordinator-reserved
    census = 11, // coordinator-reserved, opt-in global population
    victory = 16, // coordinator-reserved
    outcomes = 12, // coordinator-reserved, applied trusted campaign returns
    observer = 13, // coordinator-reserved
    income = 15, // coordinator-reserved
    economy_corruption = 17, // coordinator-reserved, GC tag 15
    native_invasions = 18, // retained explicit invasion queue, WGA-233/236
    planet_access = 19, // coordinator-reserved, authoritative AI access
    ability_host = 20, // coordinator-reserved, prepared action lifecycle
    campaign_scoring = 21, // coordinator-reserved, GHUD-S61 ledger; present only when nonempty
    history = 22, // GREF-24..26: session-owned per-player chart archives
};
inline constexpr std::size_t state_section_count = 23;
inline constexpr std::string_view state_encoding_name = "eawr-galactic-state-v16";

struct GalacticTick {
    std::uint64_t completed_tick{};
    // The completed tick's state hash; empty when the session hashes off the stepping thread
    // (set_state_hasher), and then `state_hash` has it.
    std::string state_sha256;
    sim::StateHash state_hash;
    std::shared_ptr<const GalacticSnapshot> snapshot;
    // Deterministic work of the tick (diagnostics and budgets, never hashed).
    struct Work {
        bool serviced{};               // the galaxy ran this tick (not paused)
        std::uint64_t income_forecast_rebuilds{}; // value-key cache misses; zero for unchanged sources
        std::uint64_t income_sources_gathered{}, income_modifier_rebuilds{}; // derived publication cache work
        std::uint64_t fiscal_cycles{}; // at most one (WGM-03)
        std::uint64_t periodic_checks{};
        std::uint64_t gathered_objects{};
        std::uint64_t control_planets{}, control_route_visits{}, control_member_visits{};
        std::uint64_t control_stealth_fleets{}; // derived input rebuilds; zero on clean ticks
        std::uint64_t sections_encoded{};
        std::uint64_t sections_reused{};
        std::uint64_t population_objects{}, population_producers{}; // changed census work, zero when idle
        std::uint64_t production_producers{};
        std::uint64_t production_entries{}; // revalidation visits, at most each active entry once
        std::uint64_t discovery_records{}, discovery_targets{}; // deterministic observer work budget
        std::uint64_t observer_projection_records{}; // zero on clean snapshot publications
        std::uint64_t production_offer_rebuilds{}; // zero while the offer rows' inputs are unchanged
        std::uint64_t production_hash_bytes{}; // mutable production plus immutable offer digests
    } work;
};

// The deterministic home of one galaxy (ADR-012).

// One step runs the tick's commands, then services the galaxy unless it is paused (ADR-013): the
// galactic-gather phase, one galactic frame, at most one fiscal cycle (WGM-02/03, WGEP-01/02)
// and the 30-frame periodic checks (WGM-04). A paused galaxy only executes commands; its galactic
// frame does not advance. The service order within the frame is the walks' local order; the
// global order is unverified (WGM-U01, WGEP U-01/U-02).
// It mirrors the tactical session: commands are
// queued by submit() in canonical (tick, seat, sequence) order whatever order they arrive in and
// execute in step(); a command is authorized at execution by its seat's player (ADR-020: the seat
// must be active and seated in the player that owns what the command names); per-object work runs in partitioned phases over copied inputs with an
// ordered serial commit (ADR-009), so 1, 2, 4 or 8 workers and any storage order give the same
// hashes. One tick is one FoC logical frame, 1/30 s of galactic time (ADR-013).
// #8449: how long a multiplayer child battle waits at tick zero for every human seat's battle view to load (session ticks,
// 10 minutes). A project choice with no retail counterpart (docs/multiplayer-readiness.md). At the deadline the battle starts
// without the seats that are not ready; their peers' viewers leave the battle view when it has already ended (#9068).
inline constexpr std::uint64_t battle_ready_timeout_ticks = 10ULL * 60ULL * galactic_frames_per_second;

class GalacticSession final {
public:
    [[nodiscard]] std::vector<core::LoadNote> load_notes() const;
    [[nodiscard]] std::size_t load_note_count() const noexcept;
    // Ordered runtime providers publish diagnostics after joining their own phase.
    void add_runtime_load_notes(std::span<const core::LoadNote> notes);

    // Process-local publication latch: opaque callback output and live story
    // rewards cannot be rolled back. The provider controller observes this once
    // per phase, before deciding whether a fault may roll back and retry.
    class NativeOutputPhase {
    public:
        ~NativeOutputPhase();
        NativeOutputPhase(const NativeOutputPhase&) = delete;
        NativeOutputPhase& operator=(const NativeOutputPhase&) = delete;
        [[nodiscard]] bool published() const noexcept;
        void record_fault() noexcept;
    private:
        struct State;
        explicit NativeOutputPhase(std::unique_ptr<State>);
        std::unique_ptr<State> state_;
        friend class GalacticSession;
    };
    [[nodiscard]] core::Result<std::unique_ptr<NativeOutputPhase>> begin_native_output_phase();
    void note_native_output_published() noexcept;
    [[nodiscard]] std::uint64_t native_post_publication_faults() const noexcept;

    using NativeInvasion = sim::galactic::NativeInvasion;
    struct NativeInvasionReceipt {
        bool admitted{};
        std::uint64_t request{};
        bool queued{};
        GalacticRejectReason reason{};
        bool operator==(const NativeInvasionReceipt&) const = default;
    };
    [[nodiscard]] core::Result<NativeInvasionReceipt> admit_native_invasion(PlayerId, FleetId, bool pending_local_conflict = false);
    [[nodiscard]] core::Result<NativeInvasionReceipt> admit_native_invasion(PlayerId, FleetId,
        std::span<const EntityId> retained_transports, bool pending_local_conflict = false);
    [[nodiscard]] const NativeInvasion* native_invasion(std::uint64_t request) const noexcept;
    [[nodiscard]] const NativeInvasion* pending_native_invasion() const noexcept;
    [[nodiscard]] bool native_invasion_available() const noexcept;
    void enable_native_invasions(bool enabled);
    // Only the existing campaign capable-opponents/admission owner calls this.
    // Zero conflict means its qualified undefended branch, never a solver winner.
    [[nodiscard]] core::Result<void> dispatch_native_invasion(std::uint64_t request, EntityId conflict);
    // #9636 follow-up (WAR-18): the front invasion's conflict could not be initiated (a side has no combatant) and returns to
    // arbitration: it goes back to the pending state, so the same capable-opponents admission runs again over the live set and
    // either admits a conflict or lands it undefended (WGA-236). False (nothing changed) when the front invasion is not in that
    // conflict. An order whose AI lost the faction meanwhile ends instead (true as well: it is settled). No effect is recorded: it is decided by the session's own agreed tail, which a replay runs again.
    [[nodiscard]] core::Result<bool> reopen_native_invasion(EntityId conflict);
    [[nodiscard]] core::Result<void> finish_native_invasion(EntityId conflict, PlayerId actual_winner);
    // #14112: the landing that asked for this conflict is cancelled before its battle. Its request ends without success, a raid ends as
    // one whose landing is refused, and each listed company goes back from the landing fleet to the fleet it was taken out of. A
    // company whose old fleet is gone or has left the orbit stays in its landing fleet, in orbit. The session command that calls
    // the attack off is recorded, so nothing is journaled.
    struct CalledOffForce { EntityId member{}; FleetId landing{}, origin{}; };
    [[nodiscard]] core::Result<void> call_off_invasion(EntityId conflict, PlanetId planet, PlayerId invader,
        std::span<const CalledOffForce> returning);
    [[nodiscard]] core::Result<void> retire_native_invasion(std::uint64_t request);
    // Inside a native action phase only: release the reader of an invasion an earlier lane window decided (its slice not applied
    // yet) that this phase's overlay refused, so no row exists to update. Records the ordered release intent alone; when the slice
    // applies, the release finds the invasion if the world admitted it after all, or is a retained refusal if it did not.
    [[nodiscard]] core::Result<void> retire_native_unadmitted_invasion(std::uint64_t request);
    // GCMP-04: the typed InvasionAccept session command is itself the journal entry, so these two run
    // the same admission and release without appending a native effect. Replaying the command stream then
    // reproduces them on every peer; a replayed native effect would apply the admission twice.
    [[nodiscard]] core::Result<NativeInvasionReceipt> admit_native_invasion_by_command(PlayerId, FleetId,
        std::span<const EntityId> retained_transports);
    [[nodiscard]] core::Result<void> retire_native_invasion_by_command(std::uint64_t request);
    [[nodiscard]] core::Result<void> replay_native_invasion_service();
    [[nodiscard]] const EconomyCorruptionState* economy_corruption() const noexcept;
    [[nodiscard]] const GalacticAbilityState* ability_state() const noexcept;
    // WGCH-121: canonical authorization for a dialog-open command; never builds a view projection.
    [[nodiscard]] bool corruption_dialog_admitted(PlayerId, PlanetId) const;
    // WST-140: the player's own live corruption ability holds an open preparation at the planet (the choice dialog, not the
    // information-only one).
    [[nodiscard]] bool corruption_dialog_prepared(PlayerId, PlanetId) const;
    // WGCH-70: the campaign owns the existing saved hero-return queue.
    // Trusted generic service owner; saves/replays retain the enabled/cancelled facts.
    [[nodiscard]] core::Result<void> set_ability_lifecycle(EntityId, bool enabled, bool cancelled, AbilityKind = AbilityKind::black_market);
    // WGCH-58/160: the authored script bracket (Set_Check_Contested_Space) as a journaled trusted write; true arms the check.
    [[nodiscard]] core::Result<void> set_destruction_contested_check(EntityId actor, bool enabled);
    // GA-06: the flag as a script sets it, on any object. Only a destruction actor's execution reads it (WGCH-158), so on
    // another object nothing is kept or journaled.
    [[nodiscard]] core::Result<void> set_script_contested_check(EntityId actor, bool enabled);
    struct AbilityWork {
        std::uint64_t preparations{}, executions{}, registered_types{}, publications{};
        friend bool operator==(const AbilityWork&, const AbilityWork&) = default;
    };
    [[nodiscard]] AbilityWork ability_work() const noexcept;
    using AbilityConsumptionHandler = std::function<core::Result<void>(const HeroDefeat&)>;
    void set_ability_consumption_handler(AbilityConsumptionHandler);
    // The acting player, the planet and the name of the type that landed.
    using GroundAbilityStoryHandler = std::function<core::Result<void>(PlayerId, PlanetId, const std::string&)>;
    void set_ground_ability_story_handler(GroundAbilityStoryHandler);
    using CorruptionMissionHandler = std::function<core::Result<bool>(const LiveCorruptionMission&, const CorruptionChoice&)>;
    using CorruptionCompletionHandler = std::function<core::Result<void>(PlanetId, corruption_fixture::Type, corruption_fixture::Type, CorruptionCompletionPhase,
        std::span<const PlanetAbilityEntitlements>)>;
    void set_corruption_mission_handler(CorruptionMissionHandler);
    // Pure routability probe for a human solo choice that would start a mission battle: no RNG, no state write.
    // It runs before any debit and in the corruption menu. The request is the one an execution would allocate
    // (nullopt in the menu). The invader is the choosing player, the defender the target planet's owner. Unset means the
    // mission handler alone decides.
    using CorruptionMissionProbe = std::function<bool(const CorruptionChoice&, PlayerId invader, PlayerId defender,
        std::optional<std::uint64_t> request)>;
    void set_corruption_mission_probe(CorruptionMissionProbe);
    void set_corruption_completion_handler(CorruptionCompletionHandler);
    using CorruptionResultHandler = std::function<core::Result<void>(const LiveCorruptionMission&)>;
    void set_corruption_result_handler(CorruptionResultHandler);
    [[nodiscard]] core::Result<bool> begin_corruption(PlanetId, corruption_fixture::Type, math::Fixed);
    // WGCH-200/201: trusted story writes, journaled through corruption_lifecycle.
    [[nodiscard]] core::Result<bool> set_corruption_flag(PlanetId, CorruptionPlanetFlag, bool);
    // WGCH-67/140..142: shared live ruins cleanup, journaled as native effect 17 (coordinator-reserved).
    // The story handler runs FIRST (destroy mode only), before any cleanup and while the flag is still unset.
    // false = nothing was applied (unavailable inputs, already ruined, or an unresolved named seam).
    using PlanetRuinsStoryHandler = std::function<core::Result<void>(PlanetId)>;
    void set_planet_ruins_story_handler(PlanetRuinsStoryHandler);
    [[nodiscard]] core::Result<bool> request_planet_ruins(PlanetId, bool destroy = true);
    [[nodiscard]] core::Result<void> finish_corruption_mission(std::uint64_t request, CorruptionMissionState);
    GalacticSession(GalacticSession&&) noexcept;
    GalacticSession& operator=(GalacticSession&&) noexcept;
    ~GalacticSession();

    GalacticSession(const GalacticSession&) = delete;
    GalacticSession& operator=(const GalacticSession&) = delete;

    [[nodiscard]] static core::Result<GalacticSession> create(const GalacticSetup& setup);
    // Creates the replay's setup session and submits every recorded command.
    [[nodiscard]] static core::Result<GalacticSession> from_replay(const GalacticReplay& replay);

    // Rejects, without changing the session: an unknown seat, a tactical-layer command (the battle
    // takes those), a malformed or unimplemented payload, a debug command without the setup flag, a
    // tick that has already executed or is past the tick limit, and a (tick, sequence) that does
    // not follow the seat's previous submission.
    [[nodiscard]] core::Result<void> submit(const GameCommand& command);
    // Executes the commands of tick completed_tick() and advances it by one. Fails without
    // changing the session at galactic_max_ticks. A failed phase fails the step after the tick's
    // commands ran; the session then refuses every further step (EAWR-SIM-0508).
    [[nodiscard]] core::Result<GalacticTick> step(const PartitionExecutor& executor,
        bool pending_local_conflict = false);
    // GREF-24..26 / WGP-146: named admitted-player seam. The scripted owner
    // defers this until all committed AI work, before story service. The tick
    // supplied here is active galactic simulation time, never render time.
    void defer_history_service(bool deferred) noexcept;
    [[nodiscard]] core::Result<void> service_admitted_history(std::uint64_t active_tick,
        const PartitionExecutor&);
    [[nodiscard]] const HistoryArchive& history_archive() const noexcept;
    // WGS-99/142: the conflict owner opens this window for the ticks in which a pending, not yet
    // entered tactical conflict waits for its choice. Only then is a prebattle autosave admitted
    // (the galaxy is held by the conflict's own pause at that point). Derived by the owner each
    // step; never part of the saved state.
    void set_prebattle_autosave_window(bool open) noexcept;
    // WGM-07 deviation: a battle-summary hold rides the pause counter without a pending conflict. The
    // conflict owner derives this from its saved ownership, including at direct restore. It persists
    // between steps for native admissions; journals retain the effective gate for reconstruction.
    void set_system_hold(bool held) noexcept;
    // With a hasher, step() leaves the SHA-256 work to it, off the stepping thread; the digest is
    // the one the synchronous path returns. The hasher is not state.
    void set_state_hasher(std::shared_ptr<StateHasher> hasher) noexcept;
    // #8432: whether step() encodes and hashes the state of each completed tick (default always). on_demand is for a
    // session nobody compares per tick (solo play): the step leaves GalacticTick::state_hash empty, and the sections it
    // would have encoded stay pending, so the next hash that is taken (cached_state_hash, state_sha256, a later always
    // tick) encodes them and returns the same bytes. Ignored (always) while hash verification is on or a native replay
    // is being rebuilt. Not state.
    void set_state_hash_policy(StateHashPolicy policy) noexcept;
    [[nodiscard]] StateHashPolicy state_hash_policy() const noexcept;
    // Why the new human seat a SeatAdmit names cannot join this galaxy now, or nothing (WGS-P10/P12). Pure over the agreed state.
    [[nodiscard]] std::optional<std::string> seat_admission_refusal(SeatId seat, const SeatAdmit& admit) const;
    // Campaign boundary commits, without galaxy service or advancing its local tick (WGT-01).
    // Session controls execute before the active child; galactic actions stay in the game queue.
    // WGUI-102: campaign restore supplies the active child frame/logical FPS for
    // observer refresh; absent a child, retain the galaxy's clock and rate.
    [[nodiscard]] core::Result<void> apply_session_controls(std::span<const GameCommand> commands,
        bool pending_local_conflict = false, bool append_events = false,
        std::optional<std::pair<std::uint64_t, std::uint32_t>> observer_load_clock = {});
    [[nodiscard]] core::Result<void> reconcile_battle(EntityId first_free, std::uint64_t session_tick,
        std::uint64_t tactical_frame);
    // #9283: one admitted galaxy order of a seat that stays out of a running child battle. The galaxy keeps its system hold: the
    // order is submitted at the galaxy's own completed tick and committed at once, in the caller's canonical order, with no
    // service, no clock advance and no discovery. The snapshot republishes; the executed command and any reject event stay in the
    // ordinary streams. Allocations (fleet ids) come from the shared allocator below `entity_limit` (the child's first id);
    // an order that could cross it is refused before it is submitted.
    [[nodiscard]] core::Result<void> apply_held_command(const GameCommand& command, const PartitionExecutor& executor,
        EntityId entity_limit);
    // WAR-45/54: trusted return boundary. Removes persistent identities from every
    // orbital container and detached roster, including movement's live contents.
    // The caller expands container deaths through the WAR-U04 lethal-effects seam.
    [[nodiscard]] core::Result<void> apply_battle_losses(std::span<const EntityId> destroyed);
    // GHUD-S61 / WGP-98: the same removal, crediting each recorded final blow (ascending id).
    // A destroyed identity with no entry is credited to the missing-id sentinel.
    [[nodiscard]] core::Result<void> apply_battle_losses(std::span<const EntityId> destroyed,
        std::span<const BattleKiller> killers);
    // WGM-56 / WGP-104: the losses of a played battle's return. The same commit, and a transport whose last occupant is among
    // them goes too: its company is one scoring death, told as the company, and no loss of the story's. `despawned` (ascending) are
    // the identities the same battle's scripts removed: they count as still aboard here, because their own commit follows, and a
    // company that lost one of them is no scoring death (#12362).
    [[nodiscard]] core::Result<void> apply_battle_return_losses(std::span<const EntityId> destroyed,
        std::span<const BattleKiller> killers, std::span<const EntityId> despawned = {});
    // Ordered transfers and free replacements at the land return barrier, before departure.
    struct CompanyArrival {
        EntityId transport{}, passenger{}; // zero passenger creates a fresh member
        TypeId type{};
    };
    [[nodiscard]] core::Result<void> regroup_companies(std::span<const CompanyArrival>);
    // #8670: a battle return removes identities a battle script despawned (ascending): the same cleanup as
    // apply_battle_losses, but no scoring death and no loss story notice. A transport they leave empty goes with them, as silently
    // (WGM-56, #12362).
    [[nodiscard]] core::Result<void> apply_battle_despawns(std::span<const EntityId> despawned);
    // Scripted removal uses the same world cleanup without recording a battle death.
    [[nodiscard]] core::Result<void> despawn_script_object(EntityId, bool emptied_transports = true);
    // WST-40 DESTROY_OBJECT: a damage kill with no attacker. The object and what it carries die as losses (score, story
    // notices but no STORY_DESTROY); a hero goes through the script-kill handler. The caller journals the order.
    using ScriptKillHandler = std::function<core::Result<void>(const HeroDefeat&, const PartitionExecutor&)>;
    void set_script_kill_handler(ScriptKillHandler);
    [[nodiscard]] core::Result<void> destroy_script_object(EntityId, const PartitionExecutor&);
    // WST-42 / WGCH-30: a script's sabotage of a ground special structure on `planet`: removed, told to the story and
    // counted in the planet's sabotage history; nobody pays and no actor is used. The caller journals the order.
    [[nodiscard]] core::Result<void> sabotage_script_structure(PlanetId, EntityId structure);
    // WGP-97..103: the saved scoring counters, copied by the campaign end provider before shutdown.
    [[nodiscard]] const CampaignScoreLedger& score_ledger() const noexcept;
    // WGP-102/WGS-177: the forced-player-quit producer marks that player's score as zero.
    [[nodiscard]] core::Result<void> record_player_quit(PlayerId player);
    [[nodiscard]] core::Result<void> apply_battle_credits(std::span<const std::pair<PlayerId, math::Fixed>> balances);
    [[nodiscard]] std::span<const OutcomeJournalEntry> pending_outcomes() const noexcept;
    using OutcomeCommit = std::function<core::Result<void>(const OutcomeJournalEntry&)>;
    [[nodiscard]] core::Result<void> commit_outcome(const OutcomeJournalEntry& entry, const OutcomeCommit& apply,
        const PartitionExecutor& executor);
    // Stages engine-selected input for a later explicit campaign-return boundary.
    [[nodiscard]] core::Result<void> stage_outcome(OutcomeJournalEntry entry);
    void append_outcome_events(PlanetId planet, EntityId conflict, PlayerId winner, PlayerId loser);
    [[nodiscard]] core::Result<void> apply_control_battle(const ControlBattleReturn& returned);
    // WGT-84: the tactical child/parent adapter supplies its conflict planet and
    // holder owner; standalone and linked-resolution writers are excluded there.
    // A place holds one record: while any record has this X and Y, whatever its type, owner or height, a new one is refused
    // and the old one stays. That is no error, and nothing is journaled.
    [[nodiscard]] core::Result<void> add_tactical_built_structure(PlanetId,
        const TacticalBuiltStructure&, PlayerId holder_owner);
    // Matches the type and the horizontal place; the height is ignored (WGT-84).
    [[nodiscard]] core::Result<void> remove_tactical_built_structure(PlanetId, TypeId, math::Vec3 position);
    [[nodiscard]] core::Result<void> fix_tactical_built_structures(PlanetId, PlayerId winner);

    // WGM-61..63: trusted campaign return reuses ordinary departure and movement.
    // The caller owns destination selection; surface packing excludes the supplied
    // sorted confirmed casualties, which remain for subsequent ordinary cleanup.
    [[nodiscard]] core::Result<void> apply_retreat_return(PlayerId player, PlanetId source,
        PlanetId destination, bool surface, std::span<const FleetId> orbital_fleets,
        std::span<const EntityId> confirmed_destroyed = {});
    using MovementAccessProvider = std::function<core::Result<std::vector<MovementAccess>>(
        const GalacticSnapshot&, const PartitionExecutor&)>;
    // WGM-38: whether a live fleet skips space combat (it has members and every one of them does).
    [[nodiscard]] bool fleet_skips_space_combat(FleetId) const;
    void set_movement_access_provider(MovementAccessProvider provider);
    [[nodiscard]] core::Result<void> refresh_movement_access(const PartitionExecutor& executor);
    // WGA-227/228: ordered native admission uses the ordinary fleet command
    // validators and publishes containment before the next native reader.
    struct NativeFleetReceipt {
        bool admitted{};
        EntityId object{};
        GalacticRejectReason reason{GalacticRejectReason::none};
    };
    [[nodiscard]] core::Result<NativeFleetReceipt> admit_native_fleet(PlayerId,
        const CommandPayload&, bool pending_local_conflict = false);
    // WGA-227/234: ordinary transport containment only. Ground-ability
    // deployment is a separate capability; hostile landing is never invasion.
    [[nodiscard]] core::Result<NativeFleetReceipt> launch_native_transport(PlayerId, EntityId,
        FleetId target = 0, bool pending_local_conflict = false);
    [[nodiscard]] core::Result<NativeFleetReceipt> land_native_transports(PlayerId, FleetId,
        bool pending_local_conflict = false);
    // WGA-411..413: direct fleetless event; admission ignores surface-link success.
    struct NativeTransportLandingReceipt { NativeFleetReceipt event; bool linked{}; };
    [[nodiscard]] core::Result<NativeTransportLandingReceipt> land_native_transport(PlayerId, EntityId, PlanetId,
        bool pending_local_conflict = false, std::optional<std::uint32_t> live_landed = {});
    // The admitted phase can supply its cached count, updated after each ordered link.
    enum class NativeTransportLandingGate { admitted, capacity, surface, mixed_allied_owner_unavailable };
    [[nodiscard]] core::Result<NativeTransportLandingGate> native_transport_landing_available(PlayerId, PlanetId,
        std::optional<std::uint32_t> live_landed = {}) const;
    // WGM-154: the owner's fleet tests its orbit again. The conflict it raises goes to the next conflict tail, as below. The access rows
    // stay as they are, so that a staged layer and its commit decide alike.
    [[nodiscard]] core::Result<void> recheck_native_orbit(PlayerId, FleetId);
    // Include the active AI layer. A repeating script can ask for the state after the last
    // journal entry its service found, before the service's own effects were applied.
    [[nodiscard]] bool has_carried_conflict(std::optional<std::uint64_t> after = {}) const;
    // Read-only prediction for a story orbit test deferred to publication.
    [[nodiscard]] core::Result<bool> story_orbit_conflict(const GalacticSnapshot&, const Fleet&) const;
    // The same journaled recheck, for a caller outside the step's own services (the debug console's spawn before it, a story
    // reward or a script's finished Move_To after its conflict tail): the conflict it raises is carried into the next step's
    // events, where the conflict tail reads it like an arrival's. `invader` starts the battle; the rechecked fleet may be
    // anybody's (WST-40). The access rows are brought up to date first: the caller may have just placed a unit there. The
    // conflict waits while another battle is pending, and a save keeps it. A resident script asks inside the step, before its
    // conflict tail, and that tail reads it.
    [[nodiscard]] core::Result<void> recheck_native_orbit_for_next_step(PlayerId invader, FleetId, const PartitionExecutor& executor);
    // Ordered movement notifications retain native listener flags independently
    // of how often an authored block polls. Runtime dependency, rebound on load.
    using NativeMovementListener = std::function<void(const GalacticEvent&)>;
    void set_native_movement_listener(NativeMovementListener);
    // WGA-513: each committed change of a planet's owner (the planet_owner_changed event), for the AI's evaluators.
    // Runtime dependency, rebound on load.
    void set_native_owner_listener(NativeMovementListener);
    // WGA-517/518, GGL-02: the campaign's battles as they begin and end. The galaxy keeps their frames beside those of its own
    // owner changes (CampaignEventFrames), and every publication carries them for the scripts' perception (GOL-17).
    void note_conflict_began(PlayerId defender, PlayerId invader, bool ground, std::uint64_t tick);
    void note_conflict_ended(PlanetId, bool ground, std::uint64_t tick);
    // WST-31 / WGM-31/32: a fleet that linked to a planet's orbit (`arrived`: every link, not only the end of a
    // jump), or was bounced off an inaccessible final destination (`bounced`). Collected in the order of the serial commits,
    // so the order never depends on the worker count, and delivered at the end of the movement service, before a construction
    // notice and by deliver_orbit_links(). `types` are the sorted, unique original types of every member and of everything
    // inside the members (heroes in transports); `direct_members` is the unflattened member count; `stealth` is the
    // fleet-wide combat-skip predicate (WGM-38). A fleet that links before its members join it has no types, no members and
    // no stealth.
    struct FleetStoryNotice {
        enum class Kind : std::uint8_t { arrived, bounced };
        Kind kind{};
        PlayerId owner{};
        FleetId fleet{};
        PlanetId planet{};
        std::vector<TypeId> types;
        std::size_t direct_members{};
        bool stealth{};
        bool cyclic{}; // the contents walk met a containment cycle (malformed data); it stopped at the repeat
    };
    using FleetStoryHandler = std::function<core::Result<void>(const FleetStoryNotice&)>;
    void set_fleet_story_handler(FleetStoryHandler);
    // Hands the collected orbit links to the story handler. Nothing is collected without a handler.
    [[nodiscard]] core::Result<void> deliver_orbit_links();
    // WST-31/33: the links a story reward raises belong to that reward, and so do the constructions of its units. While a hold
    // lives, no construction notice delivers the collected links; it waits with them in the same list, so each unit's link
    // comes before its construction and an additional creation's link after it. keep_reward_links then sets the last `count` of them apart under the reward's sequence
    // number (the reward journals that call, so a replay, which repeats the reward's world effects before the story runs, keeps
    // the same ones), and take_reward_links hands them over when the story reaches that reward.
    class OrbitLinkHold {
    public:
        explicit OrbitLinkHold(GalacticSession& world);
        ~OrbitLinkHold();
        OrbitLinkHold(const OrbitLinkHold&) = delete;
        OrbitLinkHold& operator=(const OrbitLinkHold&) = delete;
    private:
        GalacticSession& world_;
        bool previous_;
    };
    [[nodiscard]] std::size_t waiting_orbit_links() const noexcept;
    [[nodiscard]] core::Result<void> keep_reward_links(std::uint64_t sequence, std::size_t count);
    // WST-118: a landing order (LandFleet, and the units LandUnits names) asks the story before anything lands. `transports`
    // are the landing transports in fleet order, each with the type it represents (a transport the company it carries,
    // WST-117) and the original types of what it carries; `fleet_types` and `direct_members` describe the landing fleet as an
    // arrival does. The handler reports the landing to the plots and answers whether a plot took the landing over (its story
    // mission) or refused it; then nothing lands and the transports stay in orbit.
    struct LandingStoryNotice {
        struct Transport { EntityId id{}; TypeId represented{}; std::vector<TypeId> carried; };
        PlayerId owner{};
        FleetId fleet{};
        PlanetId planet{};
        std::vector<Transport> transports;
        std::vector<TypeId> fleet_types;
        std::size_t direct_members{};
    };
    using LandingStoryHandler = std::function<core::Result<bool>(const LandingStoryNotice&)>;
    void set_landing_story_handler(LandingStoryHandler);
    // WST-43 (INVADE_PLANET): the transport the reward invades with. Nothing when the planet is the player's or an ally's;
    // otherwise the first, in the planet's stored orbit order and each fleet's member order, direct member of a fleet allied
    // with the player that is a transport representing `company` (any company when zero) and carries a combat passenger.
    [[nodiscard]] std::optional<EntityId> story_invasion_transport(PlayerId, PlanetId, TypeId company) const;
    // WST-43 (INVADE_PLANET) and WST-57 (a story script's Invade): an invasion ordered by `player` with the named transports
    // of one fleet orbiting the planet. The plots hear those transports land first, whoever owns the fleet (WST-118). Only
    // the owner's own order then invades: the transports join the native invasion queue and stay in their fleet until the
    // next step serves it (WGA-233/236). False when nothing was queued. Not inside a native action phase. `taken_over`, when
    // given, receives whether a plot took the landing over or refused it; an answer it already holds is a recording's and decides.
    [[nodiscard]] core::Result<bool> queue_story_invasion(PlayerId player, PlanetId, std::span<const EntityId> transports,
        std::optional<bool>* taken_over = nullptr);
    // WST-33 / WGEP-41 / RGC-91: a completed production entry other than a technology, or an object that a script's Spawn_Unit,
    // a story reward or the campaign's start created: `built` for the object, and `base_level` beside it for a starbase (level =
    // its base level). `owner` is the planet's owner, 0 while the start leaves the planet neutral. Completions are collected
    // during the production service's ordered commit and delivered after it, sorted by (planet, build, kind); scripted creations
    // are delivered as the ordered commit applies each one (no build id), a reward's when the story reaches that reward and the
    // start's before the first story service. No order depends on the worker count.
    struct ConstructStoryNotice {
        enum class Kind : std::uint8_t { built, base_level };
        Kind kind{};
        PlayerId owner{};
        PlanetId planet{};
        TypeId type{};
        EntityId build{};
        bool space{};
        std::int64_t level{};
    };
    using ConstructStoryHandler = std::function<core::Result<void>(const ConstructStoryNotice&)>;
    void set_construct_story_handler(ConstructStoryHandler);
    // What a creation tells the story: its fleet's link, then the construction.
    using StoryCreationNotice = std::variant<FleetStoryNotice, ConstructStoryNotice>;
    [[nodiscard]] std::vector<StoryCreationNotice> take_reward_links(std::uint64_t sequence);
    // The objects that creations put at a planet, in creation order (placement allocates identities in order): an outer fleet with
    // its single member's original type, or an object on the planet itself (a landed company, a structure). `link` is what the
    // fleet told the story when it was made (WST-31), when the story hears links. Meant for the campaign's start, whose forces are
    // placed before the session exists. A star base has no identity, and what a later creation removed is gone.
    struct StoryCreation { EntityId id{}; PlanetId planet{}; TypeId type{}; std::optional<FleetStoryNotice> link{}; };
    [[nodiscard]] std::vector<StoryCreation> story_creations() const;
    [[nodiscard]] bool story_hears_constructions() const noexcept;
    // WST-34 / WGM-56: an object lost in a battle result (tactical return or auto-resolve), delivered at the end of the
    // loss commit in ascending object id. `type` is the current type and `original_type` the type it was created as.
    struct LossStoryNotice {
        PlayerId owner{};
        PlanetId planet{};
        TypeId type{}, original_type{};
        EntityId actor{};
        bool from_battle{true}; // false for a script's kill: STORY_DESTROY is sent for battle losses only
    };
    using LossStoryHandler = std::function<core::Result<void>(const LossStoryNotice&)>;
    void set_loss_story_handler(LossStoryHandler);
    // WST-113: the story moments of the black market and sabotage, in command order: a human player's black-market or
    // sabotage menu opened (a successful preparation), a human player's purchase (`subject` = the item's 1-based registration
    // ordinal), and a structure sabotaged by any player (`subject` = its type), told after the removal and before the payment.
    // WST-116: a human's land corruption mission (`plot` its mission plot) that takes the timed route is played as won.
    // WGCH-134: any player's successful hero neutralization, told after the victim's removal and the payment and before the
    // hunter's own removal, all in one step: a script that reads the flag this raises also finds the hunter gone. `subject`
    // is the hunter's current type.
    // WGCH-128/134: a hero action that landed without a notice of its own: corruption planted on the direct route by any player,
    // or a computer player's sabotage or hack. `subject` is the hero's current type.
    // WST-141: a planet's corruption, or its removal, begins (any player's, any cause but a change of the planet's owner).
    struct AbilityStoryNotice {
        enum class Kind : std::uint8_t { black_market_opened, black_market_bought, sabotage_opened, structure_sabotaged,
            land_mission_skipped, hero_neutralized, hero_landed, corruption_begun, corruption_removal_begun };
        Kind kind{};
        PlayerId player{};
        PlanetId planet{};
        std::uint64_t subject{};
        std::string plot;
    };
    using AbilityStoryHandler = std::function<core::Result<void>(const AbilityStoryNotice&)>;
    void set_ability_story_handler(AbilityStoryHandler);
    // WST-33 / WGEP-16/126: what happened to the accounts since the last call, in ascending player id. `credited` took an admitted
    // credit change, also one that the credit cap swallowed whole. `cap_cuts` is what a credit-cap refresh took, which is no
    // admitted change. A transient of the current step: never saved or hashed.
    struct CreditChanges { std::set<PlayerId> credited; std::map<PlayerId, math::Fixed> cap_cuts; };
    [[nodiscard]] CreditChanges take_credit_changes();
    // Reconstruction applies recorded effects without invoking AI decisions.
    // Typed owners retain validation and consume world-service notices in place.
    [[nodiscard]] core::Result<void> append_native_effect(NativeEffectKind, std::vector<std::uint8_t>,
        NativeEffectPhase = NativeEffectPhase::barrier);
    // #13296: who writes the entries that are appended from now on; answers the previous author. Never saved. The owner of a phase holds
    // a NativeAuthorScope around it: the scripted bridge around the AI's service and a script service's ordered commit, the world host
    // around a script batch's publication, the campaign around the story's service. What is written outside them has no author.
    NativeAuthor set_native_author(NativeAuthor) noexcept;
    class NativeAuthorScope {
    public:
        NativeAuthorScope(GalacticSession& world, NativeAuthor by) noexcept : world_(world), before_(world.set_native_author(by)) {}
        ~NativeAuthorScope() { world_.set_native_author(before_); }
        NativeAuthorScope(const NativeAuthorScope&) = delete;
        NativeAuthorScope& operator=(const NativeAuthorScope&) = delete;
    private:
        GalacticSession& world_;
        NativeAuthor before_;
    };
    // The script services of the completed frontier are numbered as their batches publish, in a replay as in the live game: the one that a
    // batch publishes next, the last one that did (number 0: none yet), and the count of a publication, which answers the service it is.
    [[nodiscard]] NativeAuthor next_script_service() const noexcept;
    [[nodiscard]] NativeAuthor last_script_service() const noexcept;
    NativeAuthor count_script_service() noexcept;
    // The author of the scope that is open now; outside one, the script service that runs next.
    [[nodiscard]] NativeAuthor running_author() const noexcept;
    [[nodiscard]] NativeAuthor native_author(std::uint64_t sequence) const noexcept; // of an entry of native_effects()
    [[nodiscard]] std::vector<NativeAuthorRun> native_authors() const; // the runs, numbered from 1 as a recording's
    using NativeEffectReplayer = std::function<core::Result<void>(GalacticSession&, const NativeEffect&, const PartitionExecutor&)>;
    void set_native_effect_replayer(NativeEffectKind, NativeEffectReplayer);
    [[nodiscard]] core::Result<void> stage_native_replay(std::span<const NativeEffect>, std::uint64_t final_tick);
    // #4058: the effects are a recording window numbered from 1; the journal before it (sequence_base entries) was dropped.
    // `authors`: their recorded writers (#13296), numbered as they are; none for an older recording.
    [[nodiscard]] core::Result<void> stage_native_replay(std::span<const NativeEffect>, std::uint64_t final_tick, std::uint64_t sequence_base,
        std::span<const NativeAuthorRun> authors = {});
    // #4058 save/load boundary: forget the executed commands and the applied native journal (their counts stay in
    // executed_dropped/native_dropped so command limits and native sequences are unchanged). Pending input is kept.
    void rebase_history() noexcept;
    [[nodiscard]] std::uint64_t executed_dropped() const noexcept;
    [[nodiscard]] std::uint64_t native_dropped() const noexcept;
    [[nodiscard]] core::Result<void> replay_native_barrier(const PartitionExecutor&);
    [[nodiscard]] core::Result<std::vector<std::uint8_t>> consume_native_effect(NativeEffectKind);
    [[nodiscard]] core::Result<void> finish_native_replay();
    [[nodiscard]] bool replaying_native_effects() const noexcept;
    // Whether the running step repeats a recording. The replay itself ends inside the recording's last step, before the scripts and
    // the story of that step run, so the session that owns the step marks the whole of it. Never saved.
    void mark_repeated_step(bool repeated) noexcept;
    [[nodiscard]] bool repeats_recording() const noexcept;
    // WST-57: how far the scripts of a replay have repeated the journaled landings: the frontier their step began at (a resident
    // script still runs there) and the journal sequence of the last landing or technology write repeated so far. Never saved.
    [[nodiscard]] std::uint64_t repeated_frontier() const noexcept;
    [[nodiscard]] std::uint64_t repeated_order() const noexcept;
    void pass_repeated_order(std::uint64_t sequence) noexcept;
    // #12995: a replay applies the entries of a frontier before the scripts that wrote them run. What those entries changed is kept as
    // it stood just before each: the object, the fleet, or both, by identity and in the order of the entries. `gone`: the entry took
    // it out of the galaxy. `late`: a script that asked for the change still sees it as before until its service has published.
    // `absent`: the entry brought it into the galaxy, so before it there is neither.
    // Never saved.
    struct RepeatedRow {
        std::uint64_t sequence{};
        std::optional<CensusObject> object;
        std::optional<Fleet> fleet;
        bool gone{}, late{}, absent{};
    };
    [[nodiscard]] std::span<const RepeatedRow> repeated_rows(EntityId) const noexcept;
    [[nodiscard]] std::vector<EntityId> repeated_losses(std::uint64_t sequence) const; // what that entry took out of the galaxy
    [[nodiscard]] std::vector<EntityId> repeated_births(std::uint64_t sequence) const; // what it brought in, ascending
    [[nodiscard]] math::Fixed repeated_credit_change(std::uint64_t sequence, PlayerId) const; // what it did to that player's account (#13601)
    // #13295: the completed world as the running script service of a replay found it: without what the entries after `reached()` changed in
    // the objects, the fleets, the planets, the accounts, the production, the political control, the observers' records of the
    // planets, which say what a player has discovered (#13600), the planet access and the movement access table (#13531). It is built once
    // and kept until a script or the story passes another entry, so `reached` runs once for each service too. Safe for concurrent readers.
    [[nodiscard]] std::shared_ptr<const GalacticSnapshot> repeated_snapshot(const std::function<std::uint64_t()>& reached) const;
    [[nodiscard]] std::shared_ptr<const GalacticSnapshot> repeated_snapshot_before(std::uint64_t sequence) const; // the same before one entry, not kept
    // The entries of the completed frontier that a script call has repeated, each by itself: passing one says nothing about those
    // before it. Never saved.
    void pass_repeated_entry(std::uint64_t sequence);
    [[nodiscard]] bool repeated_entry_passed(std::uint64_t sequence) const noexcept;
    // Read-only lookahead through the coming step's barrier, before the replay applies those entries.
    [[nodiscard]] std::span<const NativeEffect> pending_step_effects() const noexcept;
    // The journaled effect that a replay is repeating at a barrier now, with those that follow it; empty otherwise.
    [[nodiscard]] std::span<const NativeEffect> repeated_native_effects() const noexcept;
    // WST-20: how many notices the session's owner has told its story, so a reward can see whether it raised one. Never saved.
    void note_story_notice() noexcept;
    [[nodiscard]] std::uint64_t noted_story_notices() const noexcept;
    [[nodiscard]] std::span<const NativeEffect> native_effects() const noexcept;
    // WGM-74..77 / WGEP-60: production-stop, victory/story, refresh_credit_caps,
    // capture credit and corruption/visibility owners consume ordered effects before fiscal.
    // A handler is a runtime dependency; it does not enter a replay or a checkpoint.
    using ControlEffectsHandler = std::function<core::Result<void>(std::span<const PoliticalControlEffect>, std::span<const Planet>)>;
    void set_control_effects_handler(ControlEffectsHandler handler);
    // Forced transfers bypass the periodic control service. Only a new transfer
    // or a recorded award may claim the type in the shared capture history.
    void record_story_capture(PoliticalControlEffect&);
    struct ScriptConquest {
        PoliticalControlEffect effect;
        PlayerId lost_base{};
        std::optional<math::Fixed> balance{};
        // A replay applies the journal before the script service calls its listeners.
        std::shared_ptr<const GalacticSnapshot> at_count{}, at_balance{};
    };
    core::Result<void> with_conquest_view(std::shared_ptr<const GalacticSnapshot>, const std::function<core::Result<void>()>&);
    using ScriptConquestHandler = std::function<core::Result<void>(const ScriptConquest&, bool replay)>;
    void set_script_conquest_handler(ScriptConquestHandler);
    using ScriptConquestReplay = std::function<core::Result<void>(GalacticSession&, std::optional<NativeAuthor>,
        const ScriptConquestHandler&)>;
    void set_script_conquest_replay(ScriptConquestReplay, std::function<bool()> pending);
    [[nodiscard]] bool script_conquests_pending() const;
    [[nodiscard]] core::Result<void> deliver_script_conquests(std::optional<NativeAuthor> service = {});
    void consume_story_credit(PlayerId);
    static constexpr std::uint8_t script_conquest_marker = 1;
    // Control listeners run before the tick publishes its snapshot.
    [[nodiscard]] bool has_starbase(PlanetId planet, PlayerId owner) const;
    // GFS-A18/GFD-A13: completed object tech before fiscal/AI; support phase is a named seam.
    // Every admitted shared-mode invocation, including mode pause.
    using TimelineService = std::function<core::Result<void>(const std::optional<PlayerEconomySetup>&)>;
    void set_timeline_service(TimelineService);
    using PreModeService = std::function<core::Result<void>(const PartitionExecutor&, const std::function<void()>&)>;
    void set_pre_mode_service(PreModeService);
    struct TechnologyNotice {
        enum class Kind : std::uint8_t { assigned, new_options };
        Kind kind{};
        PlayerId player{};
        std::int64_t tech{};
        std::int64_t previous{}; // the level before the assignment
    };
    // WGEP-130/147: assigned reaches story before unlocks; new_options is a
    // local request only, whose handler still resolves the faction SFX event.
    using TechnologyNoticeHandler = std::function<core::Result<void>(const TechnologyNotice&)>;
    void set_technology_notice_handler(TechnologyNoticeHandler);
    using FeedbackNoticeHandler = std::function<void(const GalacticFeedbackNotice&)>;
    void set_feedback_notice_handler(FeedbackNoticeHandler);
    // WGP-53: after the conquest count and credit, including a recorded first capture.
    void note_capture_reward(const PoliticalControlEffect&, std::size_t preceding_events);
    // WGM-136: runtime-only notice for a due hero placed at `planet`; delivered to a human observer owner only.
    void note_hero_respawned(PlayerId owner, PlanetId planet, TypeId scheduled_type);
    // WST-41: how a story write moves the account's maximum. `raise_to_target` is SET_TECH_LEVEL (the maximum
    // rises first when the target is above it); `set_only` is SET_MAX_TECH_LEVEL (the maximum alone, target = the
    // new maximum, never below the current level). Journaled only when not `keep`.
    enum class TechnologyMaximum : std::uint8_t { keep, raise_to_target, set_only };
    struct TechnologyWrite {
        PlayerId player{};
        std::int64_t target{};
        bool process_unlocks{true}, request_sound{true};
        TechnologyMaximum maximum{TechnologyMaximum::keep};
    };
    // Ordered trusted writers, journaled independently of ordinary production.
    // Assignment preserves maximum; increment at/above maximum skips the setter.
    [[nodiscard]] core::Result<std::int64_t> set_technology(const TechnologyWrite&);
    // #13477: why the write above, or the one below, is refused whatever the journal holds: without the owners, for a player without an
    // account, for an unregistered type. Both writers ask it first.
    [[nodiscard]] core::Result<void> check_technology(const TechnologyWrite&) const;
    [[nodiscard]] core::Result<std::int64_t> increment_technology(PlayerId);
    // WST-64: one journaled production-lock write (native effect kind 19). Unlock first (the build lock is removed
    // and the type joins the unlocked list), then lock (the type joins the locked list); a zero type skips its
    // half. `slicer_check` runs the faction's post-check: when no affiliated, initially locked, slicer-unlockable
    // type at or below the current level is left off the unlocked list, the level goes up by one (unlocks run).
    // `move_to_locked` is a script's Lock_Tech: the lock half also takes the type off the unlocked list, and does
    // nothing when the type is already locked.
    struct ProductionLockWrite {
        PlayerId player{};
        TypeId unlock{}, lock{};
        bool slicer_check{};
        bool move_to_locked{};
    };
    // A script's Player.Unlock_Tech / Lock_Tech (not the story reward): the type only moves between the player's locked
    // and unlocked lists. Never the post-check, so the tech level stays.
    [[nodiscard]] static ProductionLockWrite script_tech_write(PlayerId player, TypeId type, bool unlock) noexcept {
        return unlock ? ProductionLockWrite{player, type, 0, false, false} : ProductionLockWrite{player, 0, type, false, true};
    }
    struct ProductionLockReceipt { bool tech_incremented{}; };
    [[nodiscard]] core::Result<ProductionLockReceipt> apply_production_lock(const ProductionLockWrite&);
    [[nodiscard]] core::Result<void> check_production_lock(const ProductionLockWrite&) const;
    // #13477: a script's Set_Tech_Level, Lock_Tech or Unlock_Tech as its ordered commit hands it to the reward provider: the reward type, the
    // calling player, then the faction and the level, or the type's name. The rule says whose account the provider writes, or none when it
    // declines the call, which then has no entry. A replay asks it; the provider binds it with its journal replayers.
    struct ScriptTechnologyCall { std::string_view call; PlayerId player{}; std::string_view name, level; };
    using ScriptTechnologyRule = std::function<std::optional<PlayerId>(const GalacticSession&, const ScriptTechnologyCall&)>;
    void set_script_technology_rule(ScriptTechnologyRule);
    [[nodiscard]] const ScriptTechnologyRule& script_technology_rule() const noexcept;
    // WST-40 DISABLE_BUILDABLE / ENABLE_BUILDABLE: puts the type on the player's disabled list or takes it off. False when
    // nothing changed. The caller journals it.
    [[nodiscard]] core::Result<bool> set_production_disabled(PlayerId, TypeId, bool disabled);
    // Coalesce adjacent story lock writes; any snapshot read publishes the pending writes first.
    void begin_production_lock_batch();
    void end_production_lock_batch();
    [[nodiscard]] std::uint64_t production_offer_rebuild_count() const noexcept;
    // WGA-13..15/85: actual post-multiplier/cap deltas, delivered at the credit
    // commit boundary before the outer player AI turn. Only initialized AI
    // ledgers consume them. Runtime dependency, never checkpoint state.
    struct CreditNotification {
        enum class Kind : std::uint8_t { fiscal, windfall };
        Kind kind{};
        PlayerId player{};
        // WGEP-112: fiscal delivers the unadjusted aggregate after account
        // crediting. WGA-170: windfall delivers the actual clamped delta.
        math::Fixed credits{}, amount{}, seconds{};
    };
    using CreditNotificationHandler = std::function<core::Result<void>(const CreditNotification&)>;
    void set_credit_notification_handler(CreditNotificationHandler handler);
    // WGCH-94: a successful hero neutralization tells the scoring script the victim's type and the neutralizer's owner.
    using NeutralizationHandler = std::function<core::Result<void>(TypeId victim, PlayerId neutralizer, TypeId neutralizer_type)>;
    void set_neutralization_handler(NeutralizationHandler handler);
    // WGEP-132, WGP-104: what the campaign's live scoring script hears of the galaxy. Told at the commit, in commit order, on
    // the committing thread; the receiver only queues it. Runtime delivery: never saved or hashed here. The script runs later,
    // so a notice also names what the script may ask of its objects and the galaxy may no longer hold by then.
    struct ScoringNotice {
        enum class Kind : std::uint8_t {
            production_begin, production_cancelled, production_finished, starbase_changed, object_destroyed, planet_changed };
        Kind kind{};
        PlanetId planet{};                 // zero for object_destroyed
        PlayerId planet_owner{};           // the planet's owner at the notice
        TypeId type{};                     // the requested type, the new star base (zero: none), or the object's type
        TypeId old_type{};                 // starbase_changed: the star base until now (zero: none)
        EntityId object{};                 // production_finished: the created object (zero: none was created); the destroyed object
        PlayerId object_owner{};
        PlayerId killer{};                 // object_destroyed and starbase_changed; no final blow is the neutral player
        PlayerId old_owner{}, new_owner{}; // planet_changed; no owner is the neutral player
    };
    using ScoringNoticeHandler = std::function<void(const ScoringNotice&)>;
    void set_scoring_notice_handler(ScoringNoticeHandler handler);
    // #6378: a world script's credit write committed through an immediate batch reaches the AI's funding like any other windfall.
    [[nodiscard]] core::Result<void> notify_credit(const CreditNotification&);
    struct TechnologyPriceWrite {
        PlayerId player{};
        EntityId source{};
        std::optional<math::Fixed> additive; // absent removes this source
        std::optional<std::uint64_t> first_expired_frame;
    };
    // Trusted ability/story provider write; checkpoint reconstruction journals it.
    [[nodiscard]] core::Result<math::Fixed> set_technology_price_modifier(const TechnologyPriceWrite&);
    // WGEP-05/163..165: native credit-halt sabotage writer. The actor's authored
    // halt profile supplies the duration; the row registers under the actor's own
    // source identity until its first expired GC frame, which only active GC time
    // advances. A live source never extends or duplicates: repeating the write is a
    // receipt with changed=false. Journaled; reconstruction replays absolute frames.
    struct IncomeBlockerReceipt {
        bool changed{};
        std::uint64_t first_expired_frame{}; // zero when nothing is registered (zero-length authored halt)
    };
    [[nodiscard]] core::Result<IncomeBlockerReceipt> halt_planet_credits(EntityId actor, PlanetId planet);
    // Explicit source removal (source terminated). Returns whether a live row existed.
    [[nodiscard]] core::Result<bool> remove_income_blocker(PlanetId planet, EntityId source);
    // WGA-64/100: the caller supplies the selected positive AI multiplier (one
    // without AI); credit_factor() says whether it applies now. Negative additions bypass it. Refunds/returns use their own
    // owners and must not invoke this explicit windfall path.
    [[nodiscard]] core::Result<math::Fixed> add_credits(PlayerId player,
        math::Fixed delta, math::Fixed positive_multiplier);
    // WST-42 PLANET_FACTION at an ordered barrier: the planet's structures and starbase are cleared, the previous owner's
    // forces are sent away, its political modifiers are removed and it goes to `new_owner` at full control. Returns false
    // with nothing changed (the session stays healthy) when the planet or player is unknown, the planet has no control row,
    // the galaxy has no political-control model, or a native barrier is open (its staged view has no owner change). The
    // caller journals a request that returned true (native effect story_reward); this call is the shared apply and replay path.
    [[nodiscard]] core::Result<bool> set_planet_faction(PlanetId planet, PlayerId new_owner);
    // A script departs before changing owner. Older recordings depart afterwards and
    // therefore obtain the incoming player from the already changed planet.
    [[nodiscard]] core::Result<bool> set_planet_site_owner(PlanetId planet, PlayerId new_owner);
    [[nodiscard]] core::Result<bool> send_planet_forces_away(PlanetId planet, PlayerId previous, PlayerId incoming = {});
    // WST-40: the owner of one world object changes where it is (its fleet, transport or surface slot keep it). A squadron
    // and its craft change together, whichever of them is named. Returns false with nothing changed when the object or
    // player is unknown, the object is a planet or a route, it already has that owner, or a native barrier is open. The
    // caller journals a request that returned true (native effect story_reward).
    [[nodiscard]] core::Result<bool> set_script_object_owner(EntityId object, PlayerId new_owner);
    // Whether set_planet_site_owner would act now: asked before a caller clears the planet's forces for it.
    [[nodiscard]] bool planet_site_can_change(PlanetId) const noexcept;
    // WGEP-139 GIVE_BLACK_MARKET: adds one registered item (its 1-based authored ordinal) to the player's independent,
    // deduplicated black-market unlock list. No debit, production, buyer despawn or purchase feedback. Returns false with
    // nothing changed when the galaxy has no corruption economy, the player or item is unknown, or a native barrier is
    // open (its staged view has no unlock list). The caller journals a request that returned true.
    [[nodiscard]] core::Result<bool> grant_black_market_item(PlayerId player, std::uint32_t item);
    // WGA-23/24/99: trusted AI admission at an ordered native barrier. The
    // build identity lives in the ordinary queue; handlers are rebound on load.
    struct NativeProductionRequest {
        PlayerId player{}; PlanetId planet{}; TypeId type{}; std::optional<math::Fixed> mark_cost;
        bool plan_creation{}; // WGA-158: recovered from the magic journal row for a queued force after load
    };
    struct NativeProductionReceipt {
        ProductionAdmission admission{ProductionAdmission::unavailable};
        EntityId build{};
        math::Fixed price{};
        // The queue entry's build time, set only on the world's own receipt (a canonical admission); never recorded in an intent or saved.
        math::Fixed seconds{};
    };
    struct NativeProductionNotice {
        enum class Kind : std::uint8_t { marked, billed };
        Kind kind{};
        PlayerId player{};
        EntityId build{};
        math::Fixed amount{};
        math::Fixed price{}, remaining{};
        PlayerId planet_owner{};
    };
    struct NativeProductionPayment { bool accepted{}; PlayerId payer{}; math::Fixed amount{}; };
    using NativeProductionHandler = std::function<core::Result<NativeProductionPayment>(const NativeProductionNotice&)>;
    // Synchronous pure check of the current ledger; it must apply no mark or world write.
    using NativeProductionPreflight = std::function<core::Result<bool>(const NativeProductionNotice&)>;
    void set_native_production_handler(NativeProductionHandler);
    // GFD-A05/07: publish the exact retained build and created actor after the
    // world commit. This notification never bills or advances a coroutine.
    struct NativeProductionOutcome { PlayerId player{}; EntityId build{}, object{}; bool completed{}; };
    using NativeProductionOutcomeHandler = std::function<void(const NativeProductionOutcome&)>;
    void set_native_production_outcome_handler(NativeProductionOutcomeHandler);
    // Told inside every seat command after which a human controls the faction (WGS-P10), so the AI's owner learns of a takeover even when
    // the human leaves again before the AI runs next. Rebound by the owner like the other handlers, never saved.
    using FactionTakenHandler = std::function<void(PlayerId)>;
    void set_faction_taken_handler(FactionTakenHandler);
    // WGA-314..316: sparse actual world writes, never a membership scan.
    // Changed rows preserve omitted actor flags. A generated birth names its
    // actual source; zero source denotes an ordinary constructor boundary.
    struct NativeActorChange {
        enum class Kind : std::uint8_t { created, changed, lost };
        Kind kind{};
        EntityId actor{}, source{};
        std::optional<bool> dead, deleting, death_clone;
        // #6378: a world script's AI-usage write on a live actor (Prevent_AI_Usage, Set_Prefer_Ground_Over_Space), carried by an
        // ordinary `changed` notification; the AI applies it to its own store when the notification reaches it.
        std::optional<bool> prevent_ai_usage, prefer_ground;
    };
    using NativeActorChangesHandler = std::function<core::Result<void>(
        const GalacticSnapshot&, std::span<const NativeActorChange>)>;
    void set_native_actor_changes_handler(NativeActorChangesHandler);
    // CRP-03: trusted type-owner write; requires a bound literal current type.
    [[nodiscard]] core::Result<void> change_actor_current_type(EntityId, TypeId);
    // WGM-161/162: effect owner supplies a null/self target, never a fleet aura.
    [[nodiscard]] core::Result<void> apply_actor_stealth(EntityId owner, EntityId target, math::Fixed chance, bool apply);
    // GAG-01..03: qualified lifecycle write, never type/location inference.
    [[nodiscard]] core::Result<void> set_actor_garrison(EntityId, bool);
    // Restore current/source facts after reconstructing world references, before
    // native AI restoration. Pure publication: no births or pool operations.
    [[nodiscard]] core::Result<void> restore_actor_representations(std::span<const std::uint8_t> census_section);
    [[nodiscard]] core::Result<NativeProductionReceipt> admit_native_production(const NativeProductionRequest&, const PartitionExecutor&);
    // The ordered readmit's commit of an admission its probe already decided on the same state (#9790).
    [[nodiscard]] core::Result<NativeProductionReceipt> commit_probed_native_production(const NativeProductionRequest&, const PartitionExecutor&,
        const session_detail::NativeProductionAdmission& probed);
    [[nodiscard]] core::Result<NativeProductionReceipt> start_native_production(const NativeProductionRequest&,
        const session_detail::NativeProductionAdmission& prepared);
    [[nodiscard]] core::Result<void> debug_complete_production(PlayerId);
    // #13445: the standing form of the line above, for a faction a human controls. The holders, ascending: hashed by the campaign and
    // saved in the optional debug-console section, both only while there is one.
    void set_instant_build(PlayerId, bool on);
    [[nodiscard]] const std::vector<PlayerId>& instant_build_players() const noexcept;
    [[nodiscard]] core::Result<bool> debug_story_victory(PlayerId, const PartitionExecutor&);
    // Whether it cancelled the build. A salvaged task, a build that is gone and one whose planet's owner pays at the order stay as they are.
    [[nodiscard]] core::Result<bool> finish_native_production_task(EntityId build, bool salvage, math::Fixed positive_multiplier);
    // RGC-91: one object type a creation reports to the story; base_level is non-zero for a star base. WGEP-84: an additional
    // creation follows its primary's construction, so each one says how many of the placement's fleets were made up to and
    // including it: those link before it is reported, the others after (by default all link before).
    struct NativeConstructedType {
        TypeId type{};
        std::uint32_t base_level{};
        std::size_t fleets{std::numeric_limits<std::size_t>::max()};
    };
    struct NativeForcePlacement {
        EntityId next_id{};
        std::vector<Fleet> fleets;
        std::vector<MovementContents> contents;
        std::vector<SurfaceForce> landed;
        std::vector<ProductionObject> structures;
        std::vector<CensusObject> originals; // what stands after the creation
        std::optional<ControlBase> starbase, ground_base;
        TypeId starbase_type{};
        std::vector<math::Fixed> special_control;
        EntityId primary{}; // direct-production result, separate from recursive additional objects
        bool clear_space_structures{}; // CGS-10: a base below level two removes the planet's space special structures
        std::vector<NativeConstructedType> constructed{}; // the types this creation made, in creation order
        bool announce_construction{}; // RGC-91: a script's Spawn_Unit or a story reward reports `constructed` to the story
        // CGS-10: space structures of this creation that its own additional base cleared again. They keep the identity they were
        // given and count as created, but no record of them enters the galaxy.
        std::vector<CensusObject> cleared_structures{};
    };
    using NativeForceBuilder = std::function<core::Result<NativeForcePlacement>(const GalacticSnapshot&, EntityId)>;
    struct NativeForceView {
        const Planet& planet;
        const ControlPlanet& presence;
        const PlanetProduction& production;
        const NestedCreationSetup& creation;
        std::uint32_t maximum_ground_forces{};
        std::span<const Fleet> orbit;
        std::span<const MovementContents> contents;
        std::function<core::Result<bool>(const Fleet&)> combat_skip;
    };
    using NativeShadowForceBuilder = std::function<core::Result<NativeForcePlacement>(const NativeForceView&, EntityId)>;
    // Null placement is an ordinary current-world refusal; errors retain their
    // infrastructure/content meaning and must not be swallowed as admission.
    using NativeReconciledForceBuilder = std::function<core::Result<std::optional<NativeForcePlacement>>(const NativeForceView&, EntityId)>;
    // Base/presence writes may admit without allocating any returned actor.
    struct NativeForceReceipt { bool admitted{}; std::vector<EntityId> actors; };
    // Service-local sparse shadow. Copies share the completed snapshot and
    // immutable prepared placements; only written accounts/locations detach.
    // A layer and its lazy publication belong to one decision thread. Before
    // sharing reads, that owner materializes snapshot() and hands off the const
    // snapshot, never an unfrozen shadow. S9 must retain this freeze boundary.
    class NativeActionShadow {
    public:
#ifdef EAWR_GALACTIC_TEST_HOOKS
        // Test hook for the exactness proof of the view-reuse paths. `reuse` is the production behaviour;
        // `rebuild` restores the earlier redundant builds; `stale` (negative control) skips a reset the compare must notice;
        // `full_income` projects the income of every view from the whole state instead of from the previous view's.
        enum class ViewReuse { reuse, rebuild, stale, corrupt_blocker, full_income };
        static void set_view_reuse_for_test(ViewReuse) noexcept;
#endif
        struct Force { NativeProductionRequest request; NativeForcePlacement placement; };
        struct FleetRequest { PlayerId player{}; CommandPayload payload; bool pending{}; NativeFleetReceipt receipt; };
        struct ControlRequest {
            enum class Kind { launch, fleet_land, actor_land } kind{};
            PlayerId player{};
            EntityId object{}, target{};
            bool pending{};
            std::optional<std::uint32_t> live_landed;
            NativeFleetReceipt receipt;
            bool linked{};
        };
        struct CashRequest { PlayerId player{}; math::Fixed delta, multiplier, actual; };
        struct ForceRequest { std::shared_ptr<const Force> force; std::vector<EntityId> actors; };
        struct FinishRequest { EntityId build{}; bool salvage{}; math::Fixed multiplier; };
        struct ProductionRequest { NativeProductionRequest request; NativeProductionReceipt receipt; };
        struct InvasionRequest { bool retire{}; PlayerId player{}; FleetId fleet{}; std::vector<EntityId> transports;
            bool pending{}; NativeInvasionReceipt receipt; std::uint64_t number{}; };
        struct JournalRequest { NativeEffectKind kind{}; std::vector<std::uint8_t> payload; NativeEffectPhase phase{}; };
        struct OrbitRecheckRequest { PlayerId player{}; FleetId fleet{}; };
        using Intent = std::variant<FleetRequest, ControlRequest, CashRequest, ForceRequest,
            ProductionRequest, FinishRequest, InvasionRequest, JournalRequest, OrbitRecheckRequest>;
        struct IntentRecord {
            Intent request;
            EntityId first_id{}, next_id{};
            std::uint64_t first_invasion{}, next_invasion{};
        };
        // Value-owned operation records, derived barrier work only. The sink
        // retains DTOs for canonical admission; it must not execute them here.
        using IntentSink = std::function<void(PlayerId, IntentRecord)>;
        [[nodiscard]] const IntentSink& intent_sink() const noexcept;
        [[nodiscard]] std::span<const IntentRecord> intents() const noexcept;
        struct Work {
            std::uint64_t requests{}, copied_accounts{}, copied_planets{}, copied_orbital_objects{}, prepared_objects{};
            std::uint64_t copied_scene_objects{}; // always zero: no ECS/scene clone
            std::uint64_t copied_fleet_rows{}, copied_actor_rows{}; // mutable frontier, not read-publication columns
        };
        [[nodiscard]] core::Result<math::Fixed> add_credits(PlayerId, math::Fixed, math::Fixed);
        // GalacticSession::credit_factor on the world this shadow was opened on.
        [[nodiscard]] math::Fixed credit_factor(PlayerId, math::Fixed) const noexcept;
        [[nodiscard]] core::Result<std::vector<EntityId>> create_force(
            const NativeProductionRequest&, const NativeShadowForceBuilder&, const PartitionExecutor&);
        [[nodiscard]] std::optional<math::Fixed> credits(PlayerId) const;
        [[nodiscard]] const CensusObject* created_object(EntityId) const;
        // Changes at every write to the batch (and differs between batches): what a caller derived from the batch stays good
        // while this number does (IB5). Valid until the batch is written to.
        [[nodiscard]] std::uint64_t write_generation() const noexcept;
        // Every row created_object answers, gathered in one pass: created_object searches the creations one after another,
        // so a caller that asks about many identities takes them all at once (IB1).
        [[nodiscard]] std::map<EntityId, const CensusObject*> created_objects() const;
        // actor() for a caller that asks about many identities: the batch's rows are gathered once instead of the creations
        // being searched for each one (IB4). Valid until the batch is written to.
        [[nodiscard]] std::function<const CensusObject*(EntityId)> actor_reader() const;
        // script_removed for a caller that asks about many identities: it walks the same containers, with the batch's rows
        // gathered once instead of searched for each step (IB1). Valid until the batch is written to.
        [[nodiscard]] std::function<bool(EntityId)> script_removed_reader() const;
        [[nodiscard]] core::Result<void> stage_script_removal(EntityId);
        // A world script's planet owner change (WST-42), staged in call order: later creations of this batch see the
        // cleared planet, and the ordered commit applies it and journals `payload`. The same owner changes nothing.
        // The old owner's forces leave at this step of the commit, journaled as `departure`. A previous owner with landed
        // forces uses up one identity there, which is reserved here, so later creations keep the identities they were given.
        [[nodiscard]] core::Result<void> stage_script_planet_owner(PlanetId, PlayerId, NativeEffectKind,
            std::vector<std::uint8_t> payload, std::vector<std::uint8_t> departure);
        // The owner the batch's last staged change gave the planet; empty when it staged none.
        [[nodiscard]] std::optional<PlayerId> script_planet_owner(PlanetId) const;
        // GOL-24: the level a later creation in this story batch would see. No staged site means use the completed world.
        [[nodiscard]] std::optional<std::int64_t> script_starbase_level(PlanetId) const;
        [[nodiscard]] bool script_removed(EntityId) const noexcept;
        [[nodiscard]] bool has_script_removals() const noexcept;
        // What a story batch still takes after its earlier calls: a removal, a lift or fleet order, a creation at that planet.
        [[nodiscard]] bool script_removals_open() const noexcept;
        [[nodiscard]] bool script_orders_open() const noexcept;
        [[nodiscard]] bool script_creations_open(PlanetId) const noexcept;
        // #12995: a call that a replay repeats stages nothing, for the world holds its change already. These keep what the live batch
        // holds after the same call, so that it goes on to take and to refuse the same calls.
        void repeat_script_request();
        void repeat_script_lift(PlanetId from);
        void repeat_script_fleet_order();
        void repeat_script_removal(std::span<const EntityId>);
        void repeat_script_planet_owner(PlanetId, PlayerId, std::span<const EntityId> destroyed);
        [[nodiscard]] bool has_script_conquests() const noexcept;
        using CashReceipt = std::function<std::vector<std::uint8_t>(math::Fixed)>;
        void stage_script_journal(NativeEffectKind, std::vector<std::uint8_t>, CashReceipt = {});
        // The command-journal entries this batch will add when published (journal steps and removals).
        [[nodiscard]] std::size_t script_journal_entries() const noexcept;
        // AI-usage entries before filtering actors removed by a script.
        [[nodiscard]] std::size_t script_usage_entries() const noexcept;
        [[nodiscard]] std::span<const NativeActorChange> actor_changes() const noexcept;
        // #6378: a world script's AI-usage write on an actor of this batch's view (existing or created by it), staged as a
        // `changed` notification in call order among the batch's births. It changes no world row.
        [[nodiscard]] core::Result<void> stage_actor_ai_usage(EntityId, std::optional<bool> prevent, std::optional<bool> prefer_ground);
        [[nodiscard]] const Planet* planet(PlanetId) const;
        // Sequential player passes inherit an immutable lower-ID frontier.
        // Forking does not copy any scene rows or the preceding player's writes.
        [[nodiscard]] core::Result<NativeActionShadow> for_player(PlayerId, std::size_t max_requests) const;
        // GFS-A22: sibling decisions share this frozen root, never another player's writes. The caller
        // assigns disjoint blocks of galactic_max_objects IDs before dispatch; snapshot() freezes reads.
        [[nodiscard]] core::Result<NativeActionShadow> fork_player(PlayerId, EntityId first_id, std::size_t max_requests,
            std::optional<std::uint64_t> first_invasion = {}, IntentSink = {}) const;
        [[nodiscard]] PlayerId player() const noexcept;
        // Read adapter for player layers. Legacy immediate batches keep their
        // narrow credit/creation queries and return no player publication here.
        [[nodiscard]] std::shared_ptr<const GalacticSnapshot> snapshot() const;
        [[nodiscard]] const Fleet* fleet(FleetId) const;
        [[nodiscard]] const CensusObject* actor(EntityId) const;
        [[nodiscard]] core::Result<NativeFleetReceipt> admit_fleet(PlayerId, const CommandPayload&, bool pending_local_conflict);
        // `prepared`, when given, receives the admission this call decided (set only for an allowed offer), so the ordered readmit
        // can commit it on the world without deciding it a second time (#9790).
        [[nodiscard]] core::Result<NativeProductionReceipt> admit_production(const NativeProductionRequest&,
            const PartitionExecutor&, const NativeProductionHandler&, std::span<const TypeId> local_unlocks = {},
            session_detail::NativeProductionAdmission* prepared = nullptr);
        [[nodiscard]] core::Result<NativeFleetReceipt> launch_transport(PlayerId, EntityId, FleetId, bool pending_local_conflict);
        // WST-98: a story batch's lift of a landed unit into orbit (into `target`, or a new fleet when 0), staged as an ordered
        // script step. Refused in a player layer and in a batch with removals; a refused or rejected lift leaves the batch as it was.
        [[nodiscard]] core::Result<NativeFleetReceipt> stage_script_launch(PlayerId, EntityId, FleetId target);
        [[nodiscard]] bool has_script_launches() const noexcept; // lifts or merges: the batch commits on the ordered path
        // RGC-177 / WST-57: a story batch's fleet merge (MergeFleets) or fleet move (MoveFleet), staged as an ordered script step
        // like a lift. Refused in a player layer and in a batch with removals; an order the fleet rules reject answers its receipt
        // and leaves the batch as it was.
        [[nodiscard]] core::Result<NativeFleetReceipt> stage_script_fleet(PlayerId, const CommandPayload&);
        [[nodiscard]] core::Result<NativeFleetReceipt> land_transports(PlayerId, FleetId, bool pending_local_conflict);
        [[nodiscard]] core::Result<NativeInvasionReceipt> admit_invasion(PlayerId, FleetId,
            std::span<const EntityId>, bool pending_local_conflict);
        [[nodiscard]] core::Result<void> recheck_orbit(PlayerId, FleetId);
        [[nodiscard]] core::Result<NativeTransportLandingReceipt> land_transport(PlayerId, EntityId, PlanetId,
            bool pending_local_conflict, std::optional<std::uint32_t> live_landed = {});
        [[nodiscard]] EntityId next_entity_id() const noexcept;
        [[nodiscard]] std::uint64_t next_native_invasion_id() const noexcept;
        [[nodiscard]] const Work& work() const noexcept;
    private:
        struct Data;
        std::shared_ptr<Data> data_;
        explicit NativeActionShadow(std::shared_ptr<Data> data) : data_(std::move(data)) {}
        void detach();
        core::Result<NativeFleetReceipt> launch_rows(PlayerId, EntityId, FleetId, bool pending_local_conflict, bool& admission_ran);
        std::optional<NativeFleetReceipt> fleet_rows(PlayerId, const CommandPayload&, bool pending_local_conflict);
        friend class GalacticSession;
    };
    [[nodiscard]] core::Result<void> set_story_ai_usage(EntityId, std::optional<bool> prevent, std::optional<bool> prefer_ground);
    // #6819: one player's stance toward another, one direction only. The stance is the relationship table's `allied` flag and
    // the creation rules' `enemy` flag (neither: neutral).
    enum class PlayerStance : std::uint8_t { neutral = 0, ally = 1, enemy = 2 };
    [[nodiscard]] core::Result<void> set_player_stance(PlayerId player, PlayerId other, PlayerStance stance);
    // Back to the campaign's starting relationships, as the original does when the galaxy resumes after a tactical battle. A
    // pair the campaign data gives no relationship keeps the script's change.
    [[nodiscard]] core::Result<void> reset_player_stances();
    // WST-146: marks a galaxy player as the tutorial player, for good. The caller journals it (a story reward).
    [[nodiscard]] core::Result<void> set_tutorial_player(PlayerId player);
    // WGCH-223: a script's galactic Activate_Ability. The unit (a ship, or a transport with its contents) runs its
    // ground-activated abilities on the planet its fleet orbits, as a drop on that planet does. An owner without a seat,
    // or a unit that is gone, does nothing.
    [[nodiscard]] core::Result<void> deploy_script_ability(PlayerId owner, EntityId actor, PlanetId planet);
    // Entries the command journal still takes before its bound: a script batch that needs more is refused up
    // front, as a script error, instead of ending the session when it is published.
    [[nodiscard]] std::size_t native_journal_room() const noexcept;
    // True when append_native_effect would take `entries` barrier-phase entries one after another: a live ordered
    // owner, the bound, the sequence range and the phase order. A publication that checks this first cannot fail on
    // the journal after it has begun changing the world.
    [[nodiscard]] bool native_journal_can_take(std::size_t entries) const noexcept;
    // Keeps one entry of the room for an order that a script batch published and the ordered commit after it writes (a script's
    // Invade, WST-57, or technology call, WST-126). The writer takes it back right before its entry; the commit drops what no order
    // took. A technology or production-lock write that finds only reserved room is refused and changes nothing. Never saved.
    void reserve_journal_entry() noexcept;
    void take_reserved_journal_entry() noexcept;
    void drop_reserved_journal_entries() noexcept;
    // Lowers the journal's bound below galactic_max_commands (never raises it) for hosts with a smaller budget and
    // for tests that need the bound reached without writing millions of entries. Not saved.
    void set_command_journal_bound(std::uint64_t bound) noexcept;
    // The same for the limit of live objects that a native creation meets, galactic_max_objects. Not saved.
    void set_live_object_bound(std::size_t bound) noexcept;
    [[nodiscard]] std::size_t live_objects() const noexcept;
    // #13298, #13341: a script batch on the world as it stood after entry `last` of the completed frontier, in a step that repeats a
    // recording. It answers what a batch of the live game answered there; nothing of it may be committed. `found`: that world,
    // repeated_snapshot_before(last + 1).
    [[nodiscard]] core::Result<NativeActionShadow> begin_repeated_actions(std::size_t max_requests, std::uint64_t last,
        std::shared_ptr<const GalacticSnapshot> found) const;
    [[nodiscard]] core::Result<NativeActionShadow> begin_native_actions(std::size_t max_requests) const;
    [[nodiscard]] core::Result<NativeActionShadow> begin_native_actions(PlayerId, std::size_t max_requests) const;
    // Legacy immediate batches apply prepared placements and publish once;
    // player layers follow the ordered replay contract below.
    // An immediate transaction may deliver its intents itself, interleaved with
    // other components, after this private publication succeeds.
    [[nodiscard]] core::Result<void> commit_native_actions(const NativeActionShadow&, bool actor_changes_prepared = false,
        bool deliver_intents = true);
    // Validate predecessor ownership, player order and identity frontiers before
    // applying any layer. Effects then replay in order; a replay failure can
    // leave earlier effects applied. NativeActionBarrier invalidates its session.
    [[nodiscard]] core::Result<void> commit_native_actions(std::span<const NativeActionShadow>, bool actor_changes_prepared = false, bool native_effects_prepared = false);
    // GFS-A22: revalidate one frozen fleet/control intent against the merged world.
    // Only an admitted candidate publishes; refused provisional IDs stay burned.
    [[nodiscard]] core::Result<NativeFleetReceipt> readmit_native_fleet(const NativeActionShadow::IntentRecord&);
    [[nodiscard]] core::Result<NativeTransportLandingReceipt> readmit_native_control(const NativeActionShadow::IntentRecord&);
    [[nodiscard]] core::Result<NativeInvasionReceipt> readmit_native_invasion(const NativeActionShadow::IntentRecord&, bool reserved_lane = false);
    [[nodiscard]] core::Result<bool> readmit_native_invasion_release(const NativeActionShadow::IntentRecord&);
    // The economic journal owner records the returned actual delta, as with add_credits().
    [[nodiscard]] core::Result<math::Fixed> readmit_native_cash(const NativeActionShadow::IntentRecord&);
    // After a refused readmission: the AI lane's stage already told its owner what the intent did. The actors-changed owner hears
    // each identity the stage created and the world does not hold as lost, and what the order named (units, fleets, their
    // members and contents) as the world holds it, so the retained free store follows the world (WGA-163, WGA-307).
    [[nodiscard]] core::Result<void> report_refused_native_intent(const NativeActionShadow::IntentRecord&);
    // Appends the caller's journal row of an admitted creation. It runs while the identity counter still stands at the
    // creation's own identities: a full replay allocates them when it applies that row, so a row written after a rewound
    // counter returned above the lane range would leave the replay's counter short at the return.
    using NativeCreationJournal = std::function<core::Result<void>()>;
    [[nodiscard]] core::Result<NativeForceReceipt> readmit_native_force(const NativeActionShadow::IntentRecord&,
        const NativeReconciledForceBuilder&, const PartitionExecutor&, const NativeCreationJournal& = {});
    [[nodiscard]] core::Result<NativeProductionReceipt> readmit_native_production(const NativeActionShadow::IntentRecord&,
        const PartitionExecutor&, const NativeProductionPreflight& = {}, const NativeCreationJournal& = {});
    // Missing provisional objects are retained refusals. The caller journals
    // a finish only when it cancelled an actual canonical queue entry (true).
    [[nodiscard]] core::Result<bool> readmit_native_finish(const NativeActionShadow::IntentRecord&);
    [[nodiscard]] core::Result<bool> readmit_native_orbit_recheck(const NativeActionShadow::IntentRecord&);

    // Owns one sequential AI barrier. Private player layers are selected in
    // ascending order; deferred script commands use the final inherited tail.
    // Use and commit on the creator's thread. Destruction on another thread
    // requires that the creator is quiescent; it aborts the session safely.
    class NativeActionBarrier {
    public:
        struct Work { std::size_t layers{}, read_checkpoints{}, provider_savepoints{}, provider_rollbacks{}; };
        ~NativeActionBarrier();
        NativeActionBarrier(const NativeActionBarrier&) = delete;
        NativeActionBarrier& operator=(const NativeActionBarrier&) = delete;
        [[nodiscard]] core::Result<void> begin_players();
        // GFS-A22: settle the prelude, freeze one root and prepare disjoint
        // player contexts. Each worker holds its opaque scope through all native
        // and Lua work; no earlier player's overlay becomes a sibling's input.
        [[nodiscard]] core::Result<void> begin_independent_players(const PartitionExecutor&, NativeActionShadow::IntentSink);
        [[nodiscard]] core::Result<std::shared_ptr<void>> player_scope(PlayerId);
        // Caller joins all player tasks first. The synchronous callback drains
        // the joint owner-ordered journal with canonical world access, then a
        // fresh global tail sees the actual admitted world in this same tick.
        [[nodiscard]] core::Result<void> finish_independent_players(const std::function<core::Result<void>()>& commit);
        [[nodiscard]] core::Result<void> select_player(PlayerId);
        // World/action-journal participant of a native provider transaction.
        // Retains a COW pointer and scalar cursors, never an archive or copied
        // entity domain. Other native owners and callback reports must join
        // the same transaction before a failed provider can safely retire.
        // One savepoint at a time; both barrier and world outlive it. Settling
        // it on the creating thread precedes changing player or entering tail.
        class ProviderSavepoint {
        public:
            ~ProviderSavepoint(); // discard unless explicitly committed
            ProviderSavepoint(const ProviderSavepoint&) = delete;
            ProviderSavepoint& operator=(const ProviderSavepoint&) = delete;
            [[nodiscard]] core::Result<void> commit();
            [[nodiscard]] core::Result<void> rollback();
        private:
            struct Saved;
            std::unique_ptr<Saved> saved_;
            explicit ProviderSavepoint(std::unique_ptr<Saved>);
            friend class NativeActionBarrier;
        };
        [[nodiscard]] core::Result<std::unique_ptr<ProviderSavepoint>> begin_provider(PlayerId);
        [[nodiscard]] core::Result<void> begin_tail();
        // Lane barriers only: leave the tail and open the next virtual tick's turn over everything decided so
        // far (the AI's own earlier effects stay visible to it). Players are selected again with select_player.
        [[nodiscard]] core::Result<void> begin_turn();
        // Discard an entire unpublished serial service phase. Unlike an
        // unaccounted destructor this is an explicit deterministic-fault path.
        // Never clears a pre-existing infrastructure/session failure.
        [[nodiscard]] core::Result<void> discard();
        [[nodiscard]] core::Result<void> commit();
        [[nodiscard]] Work work() const noexcept;
        // The calling thread's view of this barrier: the shadow its session's own reads (snapshot(), next_entity_id(), ...)
        // return while the barrier is open on this thread (the selected player layer, the tail, or a player scope). Null when the
        // thread holds no open scope of it. Read-only; lets the barrier's owner read its world without going through the session.
        [[nodiscard]] const NativeActionShadow* view() const noexcept;
    private:
        struct State;
        struct PlayerScope;
        std::shared_ptr<State> state_;
        explicit NativeActionBarrier(std::shared_ptr<State>);
        friend class GalacticSession;
    };
    // Optional shape of one serial barrier. A deferred AI batch (async lane) decides against a frozen
    // world, keeps its intents and commits them ticks later through the readmit_native_* functions,
    // which only accept a first identity at or above the live frontier. The lane therefore starts its
    // identities at `first_id` / `first_invasion` (zero selects the live frontier) and the world
    // burns the gap when the first intent is admitted; an intent whose identities the world has
    // meanwhile reached is refused, never merged. `intent_sink` receives every request as it is
    // recorded (stream order, the selected player), so the barrier can be discarded afterwards.
    // Async lane: the AI decided these effects in its barrier and has already taken every notification they cause
    // (actor births and changes, movement listeners, credits, production outcomes), exactly as the prepared
    // barrier commit did. While this guard lives, the readmission of those intents does not deliver them again.
    // The world must have no undelivered actor notifications when the guard is created.
    class PreparedNotifications {
    public:
        explicit PreparedNotifications(GalacticSession&);
        ~PreparedNotifications();
        PreparedNotifications(const PreparedNotifications&) = delete;
        PreparedNotifications& operator=(const PreparedNotifications&) = delete;
    private:
        struct Saved;
        GalacticSession& world_;
        std::unique_ptr<Saved> saved_;
    };
    struct NativeBarrierOptions {
        EntityId first_id{};
        std::uint64_t first_invasion{};
        NativeActionShadow::IntentSink intent_sink;
        // A lane barrier is never committed: players may take turns in any order and many times (one turn
        // per virtual tick), see begin_turn(). Only discard() ends it.
        bool lane{};
        // Exclusive ends of the window's fixed identity blocks (0 = unbounded). An allocation past the end is a deterministic
        // refusal of that command, never an abort. When the world counter already equals id_end the block is reserved and
        // first_id may lie below the counter.
        EntityId id_end{};
        std::uint64_t invasion_end{};
        // Async window overlay: the barrier's root continues this shadow (the world plus the lane's still-pending slices,
        // see build_native_overlay) instead of opening on the bare world. The root's identity counters restart at
        // first_id/first_invasion, so the pending spans stay out of the window's own allocations.
        std::optional<NativeActionShadow> overlay;
    };
    // One recorded lane decision to project onto the overlay, in the order the apply will take them.
    struct NativeOverlayRecord { PlayerId player{}; const NativeActionShadow::IntentRecord* record{}; };
    // Deterministic work counters of one overlay build (the cost gate and the residual tally).
    struct NativeOverlayStats {
        std::uint64_t records{}, replayed{}, refused{};
        std::uint64_t unreplayed_finish{}, unreplayed_release{}, unreplayed_journal{}, unreplayed_orbit{};
    };
    // The world as it will be once `records` are applied: each admitted record is replayed through the same raw shadow admission
    // the ordered readmit uses (probe_native_movement, create_force/admit_production with the recorded placement and no
    // preflight, add_credits), on ONE free-player chain with the movement listener and the intent sink nulled. A record the
    // admission refuses leaves nothing. Kinds without a shadow verb (finish, release, journal, orbit recheck) are counted, not
    // replayed. The returned root has its request, actor-change and event logs cleared; its identity counters are the last
    // record's (the barrier resets them).
    [[nodiscard]] core::Result<NativeActionShadow> build_native_overlay(PlayerId opener, std::span<const NativeOverlayRecord> records,
        const PartitionExecutor&, NativeOverlayStats&) const;
    // Async lane host (A2.5): a detached session that is never stepped and holds only what begin_native_actions / begin_native_barrier
    // read from the live session. create_lane_shell builds it once from the live setup; refresh_lane (sim thread, at the batch snapshot,
    // no open barrier on either session) copies the live values at that instant, so a lane barrier opened on the shell sees exactly what
    // the inline lane would see, while the live session keeps stepping.
    [[nodiscard]] static core::Result<GalacticSession> create_lane_shell(const GalacticSession& live);
    [[nodiscard]] core::Result<void> refresh_lane(const GalacticSession& live);
    [[nodiscard]] core::Result<std::unique_ptr<NativeActionBarrier>> begin_native_barrier(
        std::span<const PlayerId>, std::size_t max_requests);
    [[nodiscard]] core::Result<std::unique_ptr<NativeActionBarrier>> begin_native_barrier(
        std::span<const PlayerId>, std::size_t max_requests, NativeBarrierOptions);

    // WGA-99: direct placement, no paid/population admission. The pure builder
    // resolves original types and recursively expands additional creations.
    // The campaign owns pending hero returns. Only committed free creations notify it.
    using FreeCreationHandler = std::function<void(TypeId)>;
    void set_free_creation_handler(FreeCreationHandler);
    [[nodiscard]] core::Result<std::vector<EntityId>> create_native_force(const NativeProductionRequest&, const NativeForceBuilder&);
    struct DueHeroPlacement {
        EntityId primary{};
        std::vector<CensusObject> objects;
    };
    // WGM-132..135: direct ordinary placement, no purchase; commits the complete tree
    // even for secondary-only results and reports only the primary as success. `refused` (optional) tells the two kinds of
    // failure apart: true when the builder or its validation refused this placement and the galaxy did not change.
    [[nodiscard]] core::Result<DueHeroPlacement> place_due_hero(const NativeProductionRequest&,
        const NativeForceBuilder&, const PartitionExecutor&, bool* refused = nullptr);
    [[nodiscard]] core::Result<HeroStructureState> due_hero_structure_state(
        const HeroReturnRecord&, const PartitionExecutor&);
    // Runtime conflict-service dependency, like the control-effects consumer. Without it,
    // defended landing remains unavailable; requests never perform an uncontested landing.
    void enable_conflict_requests(bool enabled);
    [[nodiscard]] core::Result<void> adjust_conflict_pause(bool begin);
    // #7826: a story's FORCE_CLICK_GUI on the pause control, applied by the session itself at the agreed tick on every
    // peer (never a seat command, so no seat debounce and nothing a client can forge). It does what the control's press
    // does: paused -> resume, running -> pause, by the same nested-counter rule as PauseGalaxy/ResumeGalaxy
    // (multiplayer: one shared human hold above the system holds in `pending_local_conflict`).
    [[nodiscard]] core::Result<void> story_toggle_pause(bool pending_local_conflict);
    // PAUSE_GALACTIC adds one pause level, UNPAUSE_GALACTIC removes one; false when there is none to remove (with a pending
    // local conflict, none above its own).
    [[nodiscard]] core::Result<bool> story_set_pause(bool pause, bool pending_local_conflict);
    [[nodiscard]] core::Result<void> reserve_conflict_entities(EntityId first_free);
    void publish_conflict_events(std::span<const GalacticEvent> events);
    using ConflictTailHandler = std::function<core::Result<void>(GalacticSession&)>;
    // `outer_timer`: the installing mode manager advances the frame with finish_conflict_frame_timer
    // after its hosted services (conflict services or a victory monitor). A tail installed only to service
    // pending hero returns leaves the frame timer where the galaxy step keeps it without a tail.
    void set_conflict_tail_handler(ConflictTailHandler handler, bool outer_timer = true);
    // GFD-26/GFSC-18: the owning mode manager finishes its ACTIVE parent timer after
    // players/global/story service. No increment when its final pause predicate is true.
    void finish_conflict_frame_timer();
    // GFS-15: GameSession owns this tail after hosted AI/story; standalone worlds use their step tail.
    void defer_victory_tail(bool deferred);
    void finish_victory_frame();

    [[nodiscard]] std::uint64_t completed_tick() const noexcept;
    [[nodiscard]] GalacticClock clock() const noexcept;
    // During a native barrier only snapshot() and the routed native queries
    // expose staged reads. victory() and the other owner getters remain live.
    [[nodiscard]] const std::optional<VictoryState>& victory() const noexcept;
    // GCMP-24: the one multiplayer flag of this session. Setup copies it from the campaign setup mode into the
    // saved victory context and corruption economy; this reads the saved copy, never a seat-count proxy.
    [[nodiscard]] bool multiplayer() const noexcept;
    // WGS-172..174: trusted reward calls after the plot's Lua trigger callback.
    [[nodiscard]] core::Result<bool> apply_story_victory(PlayerId, bool suppress_text, const PartitionExecutor&);
    [[nodiscard]] core::Result<bool> apply_story_victory_wait(bool enable, const PartitionExecutor&);
    // WGS-57: hydrate the saved owning monitor without reward/notice replay.
    [[nodiscard]] core::Result<void> restore_victory_state(const VictoryState&);
    // WGCH-76/WGS-23/24: attributed lifecycle producer before removal; return
    // records come from their owner, not from absence of a live object.
    [[nodiscard]] core::Result<void> apply_hero_defeat_victory(const HeroDefeat&,
        std::span<const HeroReturnRecord>, const PartitionExecutor&);
    void sync_victory_hero_returns(std::span<const HeroReturnRecord>);
    // Trusted return effects, alongside control/loss reconciliation; no player command.
    [[nodiscard]] core::Result<void> apply_superweapon_victory_return(PlayerId weapon_owner, PlayerId winner, PlayerId loser, bool killed);
    // WGS-79: after strategic destruction admission, before ruins cleanup.
    // Landed contents are current numeric types, resolved by the action owner.
    [[nodiscard]] core::Result<bool> apply_planet_destruction_victory(PlayerId actor_owner,
        PlayerId current_controller, std::span<const TypeId> landed_current_types);
    // WGT-102 / WGS-79: a tactical super weapon owned by `actor_owner` obliterated `planet`. Before its ruins, the
    // leader-kill test reads the planet's current controller and the exact current types inside its landed transports,
    // and additionally requires the condition's authored leader names (empty: any). True when a victory is pending.
    [[nodiscard]] core::Result<bool> apply_tactical_obliteration_victory(PlayerId actor_owner, PlanetId planet);
    [[nodiscard]] EntityId next_entity_id() const noexcept;
    // GFS-A22: ordered commit reserves a player's identity block before replaying its actual admissions.
    // The expected frontier prevents stale or reordered reservations from mutating the session.
    [[nodiscard]] core::Result<void> reserve_native_identity_frontier(EntityId expected, EntityId next);
    [[nodiscard]] core::Result<void> reserve_native_frontiers(EntityId expected, EntityId next,
        std::uint64_t expected_invasion, std::uint64_t next_invasion);
    [[nodiscard]] std::uint64_t next_native_invasion_id() const noexcept;
    // The tick-zero setup the session was created from (not the current state).
    [[nodiscard]] const GalacticSetup& setup() const noexcept;
    [[nodiscard]] std::span<const Seat> seats() const noexcept;
    [[nodiscard]] const std::optional<SeatControlState>& seat_control() const noexcept;
    // WGS-P10: whether a human controls a faction that began without one.
    [[nodiscard]] bool human_took_over(PlayerId player) const;
    // WGEP-16/46: the factor of a positive addition to this player's account now: the setup's difficulty factor, or one while a human
    // plays a faction the AI began with.
    [[nodiscard]] math::Fixed credit_multiplier(PlayerId player) const;
    // WGA-100: the same for a factor the caller selected by the player's AI type: that factor, or one while a human plays the faction.
    // Judged when the money is booked, so what an AI decided before a seat change follows who plays the faction at the booking.
    [[nodiscard]] math::Fixed credit_factor(PlayerId player, math::Fixed ai_factor) const;
    // Trusted conflict-service boundary, not a player action (owner rules D11-D13, legacy #8082). Opens the join choice
    // of the conflict for every active human seat whose faction is neither fighter (no record when there is none).
    // Each seat joins a side with a JoinBattleSide command; `deadline_tick` is the agreed session tick at which every
    // seat that has not chosen takes the deadline default (see battle_join_deadline_default).
    // #8449: with `ready_deadline_tick` (a multiplayer room with votes), the same record
    // also carries the readiness gate: one row per active human fighter, each cleared by that seat's BattleViewReady.
    [[nodiscard]] core::Result<void> begin_battle_roles(EntityId conflict, PlayerId invader, PlayerId defender,
        std::uint64_t started_tick, std::uint64_t deadline_tick, std::optional<std::uint64_t> ready_deadline_tick = {});
    // Decides the open join when every active seat has chosen or the deadline has been reached at `tick`: the seats
    // still pending take `deadline_side` (default: battle_join_deadline_default, owner decision O1: stay out; `first` / `second`
    // put them on a side). Returns whether the join was resolved by this call.
    bool resolve_battle_roles(std::uint64_t tick, BattleJoinSide deadline_side = battle_join_deadline_default);
    // #8449: decides the readiness gate once the roles are resolved: every active human seat is ready, or the deadline has
    // been reached at `tick` (the battle then starts without the seats that are not ready). Returns whether this call decided it.
    bool resolve_battle_ready(std::uint64_t tick);
    // True while the child battle must stay at tick zero for the readiness gate (roles resolved, gate still open).
    [[nodiscard]] bool battle_ready_pending() const noexcept;
    void end_battle_roles();
    [[nodiscard]] const PlanetGraph* graph() const noexcept;
    [[nodiscard]] std::size_t pending_command_count() const noexcept;
    // The executed commands so far, canonical order (accepted or rejected at execution).
    [[nodiscard]] std::span<const GameCommand> executed_commands() const noexcept;
    // The replay of this session so far: its setup, final tick = completed tick, and every executed
    // command in canonical order.
    [[nodiscard]] GalacticReplay record() const;

    // Every section's canonical encoding: magic "EAWRGST\0", encoding version, section count,
    // then per section its ID, version, length and bytes. The checkpoint's galaxy sections use
    // the same encodings.
    [[nodiscard]] std::vector<std::uint8_t> canonical_state_bytes() const;
    // The checkpoint form: identical except that the production section writes each planet's offer table as an index
    // into `pool` (interning it there) instead of the rows. The state hash never reads this encoding.
    [[nodiscard]] std::vector<std::uint8_t> canonical_state_bytes(OfferPool& pool) const;
    // The same bytes as canonical_state_bytes() for the lockstep exchange (#5519): sections encode concurrently on the
    // executor and share one fleet-row copy, then concatenate in section order. The only reuse across calls is the
    // production offer tables, which never change after the owner is built; the save path keeps using the fresh
    // serial canonical_state_bytes().
    [[nodiscard]] std::vector<std::uint8_t> exchange_state_bytes(const PartitionExecutor& executor) const;
    // Builds the exchange encoding's one-time inputs now (load time) instead of inside the first exchange tick.
    void prepare_exchange_encoding() const;
    // Complete owner barrier, including non-hashed command/native cursors. No historical service.
    // With a pool the production offer tables are written as (and read back from) indices into it, so a checkpoint
    // stores them once; without one they stay inline. Loading needs the same form the bytes were saved in.
    [[nodiscard]] core::Result<std::vector<std::uint8_t>> save_checkpoint_state(OfferPool* pool = nullptr) const;
    [[nodiscard]] core::Result<void> load_checkpoint_state(std::span<const std::uint8_t>, OfferPool* pool = nullptr);
    // The sectioned state hash computed from scratch: SHA-256 over the encoding name and every
    // section's ID, version and SHA-256. Equals the hash step() returned for this tick.
    [[nodiscard]] std::string state_sha256() const;
    // Completed owner barrier: refresh only sections dirtied since the last
    // hash, including native effects admitted after ordinary world service.
    [[nodiscard]] sim::StateHash cached_state_hash() const;
    // Test/CI flag; also enabled by EAWR_VERIFY_GALACTIC_HASH=1 at creation.
    // Independently recompute every section on each cached-hash request.
    void set_hash_verification(bool enabled) noexcept;
    // Test flag: disable the population-projection memo so a run can be compared against recomputing every tick.
    void set_population_memo(bool enabled) noexcept;
    // Test-only negative control: build the memo key without fleet orbits, which a sensitive test must then detect.
    void set_population_memo_drop_orbit(bool drop) noexcept;
    void set_population_memo_ignore_pending_key(bool ignore) noexcept;
    [[nodiscard]] std::shared_ptr<const GalacticSnapshot> snapshot() const noexcept;
    // A batch of state writes republishes the snapshot once instead of after each write (#6933): inside it a write only
    // marks the snapshot stale, and the next read of it, or the end of the batch, rebuilds it. Reads are unchanged.
    void begin_snapshot_batch() noexcept;
    void end_snapshot_batch();
    // The tick scope of one live step (#8524): every publication inside it leaves out the presented columns (offer rows,
    // income forecast), which nothing reads before the tick ends; the scope's end publishes one full snapshot, built with
    // `executor` when given. Outside a scope every publication is full. Scopes nest; only the outermost end publishes.
    void begin_tick_scope() noexcept;
    void end_tick_scope(const PartitionExecutor* executor = nullptr);
    // Owner-thread projection. The context never enters canonical state or AI inputs.
    [[nodiscard]] std::shared_ptr<const GalacticSnapshot> view_snapshot(ObserverViewContext) const;
    // WGA-256: trusted deterministic effects only; external story dispatch is WST-42's seam.
    [[nodiscard]] core::Result<bool> set_planet_access(PlanetId, bool restricted,
        std::optional<bool> local_revealed);
    // WST-42 ENABLE_INVASION: while disabled, a human seat's landing order on another player's planet is refused. Landings
    // of the AI, of scripts and rewards, and those on a fleet's arrival are not. False when nothing changed.
    [[nodiscard]] core::Result<bool> set_planet_invasion(PlanetId, bool enabled);
    // WGUI-130/WST-42 REVEAL_PLANET: sets or clears the solo reference human's discovery of the planet (a reveal refreshes
    // that record) and records the same value as the story reveal override (WGA-127). False when nothing changed.
    [[nodiscard]] core::Result<bool> reveal_planet(PlanetId, bool revealed);
    [[nodiscard]] core::Result<void> restore_planet_access(std::span<const std::uint8_t>);

    // Test seam: changes only private ECS storage order. Authoritative ordering is unchanged.
    void scramble_storage_for_testing();

private:
    friend struct GalacticCheckpointTestAccess;
    [[nodiscard]] std::vector<std::uint8_t> canonical_bytes_with(OfferPool* pool) const;
    class Impl;
    struct ControlCallbacks {
        ControlEffectsHandler ordinary;
        ScriptConquestHandler script;
        ScriptConquestReplay replay;
        std::shared_ptr<const GalacticSnapshot> notice_view;
        std::function<bool()> pending;
    };
    FreeCreationHandler free_creation_handler_;
    [[nodiscard]] core::Result<void> apply_free_force(const NativeProductionRequest&, const NativeForcePlacement&, MovementSetup&);
    [[nodiscard]] std::vector<EntityId> script_removal_family(EntityId, bool emptied_transports) const;
    [[nodiscard]] core::Result<void> remove_actors(std::span<const EntityId>, std::span<const BattleKiller>, bool score, bool deliver = true,
        bool with_emptied_transports = false, std::span<const EntityId> still_aboard = {});
    [[nodiscard]] core::Result<NativeTransportLandingReceipt> readmit_native_movement(const NativeActionShadow::IntentRecord&);
    // Async AI: an allocating intent whose identities lie in the lane range below the world counter is readmitted with
    // the counter rewound to its first identity (journaled identity reservations, replay-exact) and restored afterwards.
    [[nodiscard]] core::Result<NativeTransportLandingReceipt> readmit_native_movement_unscoped(const NativeActionShadow::IntentRecord&);
    [[nodiscard]] static core::Result<NativeTransportLandingReceipt> probe_native_movement(NativeActionShadow&, const NativeActionShadow::IntentRecord&,
        const NativeFleetReceipt&, EntityId allocated);
    [[nodiscard]] core::Result<NativeForceReceipt> readmit_native_force_unscoped(const NativeActionShadow::IntentRecord&,
        const NativeReconciledForceBuilder&, const PartitionExecutor&);
    [[nodiscard]] core::Result<NativeProductionReceipt> readmit_native_production_unscoped(
        const NativeActionShadow::IntentRecord&, const PartitionExecutor&, const NativeProductionPreflight&);
    [[nodiscard]] bool native_lane_identity_in_use(EntityId first_id) const;
    [[nodiscard]] core::Result<void> replay_barrier_with_history(const PartitionExecutor&,
        std::uint64_t history_after_sequence, std::uint64_t history_tick);
    [[nodiscard]] core::Result<bool> rewind_native_lane_identity(EntityId first_id, EntityId allocated);
    [[nodiscard]] core::Result<NativeInvasionReceipt> readmit_native_invasion_unscoped(const NativeActionShadow::IntentRecord&);
    // reserve_native_frontiers() for the owners that may rewind (the lane readmission and the replay of its journal).
    [[nodiscard]] core::Result<void> reserve_native_frontiers_rewindable(EntityId expected, EntityId next,
        std::uint64_t expected_invasion, std::uint64_t next_invasion);
    [[nodiscard]] core::Result<void> reserve_native_frontiers_inner(EntityId expected, EntityId next,
        std::uint64_t expected_invasion, std::uint64_t next_invasion, bool allow_rewind);
    [[nodiscard]] core::Result<void> restore_native_lane_identity();
    [[nodiscard]] NativeActionBarrier::State* native_barrier() const noexcept;
    [[nodiscard]] NativeActionShadow* native_shadow() const noexcept;
    [[nodiscard]] core::Result<NativeActionShadow> continue_native_actions(const NativeActionShadow&,
        std::size_t, bool immediate, bool tail) const;
    [[nodiscard]] core::Result<void> advance_native_segment(bool tail = false, std::size_t actions = 1);
    [[nodiscard]] core::Result<void> publish_native_batch(const NativeActionShadow&, bool actors_prepared, bool deliver_intents);
    [[nodiscard]] core::Result<void> deliver_native_shadow_changes(const NativeActionShadow&, std::size_t first);
    [[nodiscard]] core::Result<NativeFleetReceipt> stage_native_fleet(NativeActionShadow&, PlayerId, const CommandPayload&, bool);
    [[nodiscard]] core::Result<NativeFleetReceipt> stage_native_launch(NativeActionShadow&, PlayerId, EntityId, FleetId, bool);
    [[nodiscard]] core::Result<NativeFleetReceipt> stage_native_land(NativeActionShadow&, PlayerId, FleetId, bool);
    [[nodiscard]] core::Result<void> stage_native_orbit_recheck(NativeActionShadow&, PlayerId, FleetId);
    [[nodiscard]] core::Result<NativeTransportLandingReceipt> stage_native_actor_land(NativeActionShadow&, PlayerId, EntityId,
        PlanetId, bool, std::optional<std::uint32_t>);
    [[nodiscard]] core::Result<NativeProductionReceipt> stage_native_production(NativeActionShadow&, const NativeProductionRequest&, const PartitionExecutor&);
    [[nodiscard]] core::Result<math::Fixed> stage_native_credits(NativeActionShadow&, PlayerId, math::Fixed, math::Fixed, bool advance = true, bool record = true);
    [[nodiscard]] core::Result<std::vector<EntityId>> stage_native_force(NativeActionShadow&, const NativeProductionRequest&, const NativeForceBuilder&);
    [[nodiscard]] const NativeInvasion* native_shadow_invasion(const NativeActionShadow&, std::uint64_t) const noexcept;
    [[nodiscard]] const NativeInvasion* native_shadow_pending_invasion(const NativeActionShadow&) const noexcept;
    [[nodiscard]] core::Result<NativeInvasionReceipt> stage_native_invasion(NativeActionShadow&, PlayerId, FleetId,
        std::span<const EntityId>, bool);
    [[nodiscard]] core::Result<bool> stage_native_production_finish(NativeActionShadow&, EntityId, bool, math::Fixed);
    [[nodiscard]] core::Result<void> stage_native_retire_invasion(NativeActionShadow&, std::uint64_t);
    [[nodiscard]] core::Result<NativeTransportLandingGate> native_shadow_landing_available(const NativeActionShadow&,
        PlayerId, PlanetId, std::optional<std::uint32_t>) const;
    [[nodiscard]] core::Result<void> stage_native_effect(NativeActionShadow&, NativeEffectKind, std::vector<std::uint8_t>, NativeEffectPhase);
    explicit GalacticSession(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

// D11: the player team of a conflict, the side a seat that has not chosen joins: the human fighting faction; with two
// human fighting factions the one whose human side has the lower id; with none, the invader. Roster-only, so staging and
// every peer agree on it.
[[nodiscard]] PlayerId battle_player_team(std::span<const Seat> seats, PlayerId invader, PlayerId defender) noexcept;

} // namespace eawr::sim::galactic
