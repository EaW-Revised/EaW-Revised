#pragma once

#include "eawr/core/result.hpp"
#include "eawr/campaign/particle_attach.hpp"
#include "eawr/campaign/campaign_switch.hpp"
#include "eawr/campaign/conflict.hpp"
#include "eawr/campaign/conflict_entry.hpp"
#include "eawr/campaign/auto_resolve_outcome.hpp"
#include "eawr/campaign/auto_resolve_progress.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/campaign/tactical_return.hpp"
#include "eawr/campaign/galactic_ai_services.hpp"
#include "eawr/script/authoritative/tactical_bridge.hpp"
#include "eawr/script/authoritative/galactic_bridge.hpp"
#include "eawr/script/foc/galactic_context.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "eawr/sim/galactic/replay.hpp"
#include "eawr/sim/galactic/session.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/sim/galactic/story_goals.hpp"
#include "eawr/sim/galactic/story_rewards.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/story_notices.hpp"
#include "eawr/sim/state_hash.hpp"
#include "eawr/sim/world.hpp"

#include "eawr/script/numeric/lua_number.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <map>
#include <set>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

// The game session (ADR-012, ADR-014; docs/galactic-architecture.md section 3): the one component
// that knows both simulation layers. It owns the galaxy and its optional scripted child battle;
// one session tick runs exactly one layer (WGT-01).
namespace eawr::script::foc { class CampaignGlobals; struct StoryPlotLink; }

namespace eawr::campaign {
class AutoResolverInputs;

// WST-55: the battle presentation verb of a story battle's text, speech and objective rewards (GameTick::battle_presentation):
// the reward type, then its fourteen parameters as text. It never reaches the world; the viewer shows it.
inline constexpr std::string_view verb_story_presentation = "foc.story_presentation";
// DEV-43 (#9634): derives the retreat rules of a pending conflict from the frozen record and the effective XML tables.
using PendingRetreatPlanner = std::function<core::Result<PendingRetreatRules>(const ConflictRecord&)>;

enum class SessionMode : std::uint8_t {
    galaxy = 1, // the galaxy ran this tick
    battle = 2, // a child battle ran this tick (tactical nesting)
};

// WGA-375..384: stable mode identity and copied retained publication.
struct ModeId {
    SessionMode mode{SessionMode::galaxy};
    sim::EntityId conflict{};
    friend bool operator==(const ModeId&, const ModeId&) = default;
};
struct ModeTimelineSnapshot {
    ModeId mode;
    std::uint64_t completed_tick{};
    std::int32_t value{};
};
struct ModeTimelineState {
    std::int32_t galaxy{};
    std::optional<ModeTimelineSnapshot> historical_child;
};

struct BattleChoiceResponse {
    sim::EntityId conflict{};
    sim::SeatId seat{};
    std::string refusal;
    std::string refusal_key{};
};
// GCMP-04: the executed outcome of an InvasionAccept command, in execution order. `summary_closed` is
// true when the accepting seat's own battle-summary hold ended with the acceptance.
struct InvasionAcceptResponse {
    sim::EntityId conflict{};
    sim::SeatId seat{};
    std::string refusal;
    bool summary_closed{};
};
struct PendingConflictAlert {
    sim::galactic::PlayerId invader{}, defender{};
    bool land{};
};
// Publication-only correlation for a local producer. Gameplay keys are still derived from the authenticated seat.
struct TacticalInputExecution {
    sim::SeatId seat{};
    std::uint64_t producer_sequence{};
    std::uint64_t tactical_tick{};
};
struct GameTick {
    struct DebugAnnouncement { sim::SeatId seat; std::uint64_t id{}; std::uint16_t verb{}; std::uint64_t sequence{}; bool world_effect{}; };
    std::uint64_t completed_tick{};
    SessionMode mode{SessionMode::galaxy};
    // Empty when the session hashes off the stepping thread; `state_hash` always has the digest.
    std::string state_sha256;
    sim::StateHash state_hash;
    std::shared_ptr<const sim::galactic::GalacticSnapshot> galaxy;
    sim::galactic::GalacticTick::Work galaxy_work;
    std::shared_ptr<const sim::tactical::TacticalSnapshot> battle;
    std::vector<BattleSeat> battle_seats; // current conflict-scoped bindings, including observers
    sim::StateHash battle_state_hash;
    std::vector<sim::tactical::AsteroidImpact> asteroid_impacts;
    std::vector<sim::tactical::DamageChange> damage_changes; // transient child presentation facts, not campaign state
    std::vector<sim::tactical::LandNotice> land_notices; // BA-L-04, in child service order
    std::vector<sim::tactical::LandDuelWin> duel_wins; // LDU-04, likewise
    std::vector<script::authoritative::ScriptCommand> battle_presentation; // transient child script presentation
    std::vector<script::authoritative::ScriptDiagnostic> battle_scripts; // the child scripts' diagnostics of this tick; not campaign state
    std::optional<BattleResult> result;
    std::vector<core::Diagnostic> diagnostics;
    std::vector<DebugAnnouncement> debug_announcements; // transient presentation only
    std::vector<BattleChoiceResponse> battle_choice_responses;
    std::vector<InvasionAcceptResponse> invasion_accept_responses;
    // Save callbacks are emitted at the command boundary, before invasion mutation, in both
    // layers. They survive the following galaxy/child snapshot publication.
    std::vector<sim::galactic::GalacticEvent> save_events;
    std::vector<sim::galactic::GalacticEvent> conflict_events;
    std::vector<GameStoryNotice> story_notices;
    // WST-20: this step's triggered plot events with their rewards, in trigger order, each with the outcome of
    // its application (#683: engine-run graph rewards, the bound reward provider, or a named refusal).
    std::vector<sim::galactic::story::Triggered> story_triggers;
    // WST-58: this step's presentation requests for the holocron goals (goal rows and the summary request, in
    // trigger order). Local rendering input only: never saved, hashed or replayed.
    std::vector<sim::galactic::story::PresentationEvent> story_presentation;
    // GOL-21: this step's script particle attachments, in call order. Local rendering input only, like the row above.
    std::vector<GameParticleAttach> particle_attaches;
    // LOAD_CAMPAIGN (WST-95): the campaign switch a plot asked for in this step, as authored; the host acts on it between
    // ticks. Never saved, hashed or replayed: the simulation does not restart itself.
    std::optional<CampaignSwitchRequest> campaign_switch;
    [[nodiscard]] std::vector<GameStoryNotice> observer_story_notices(sim::galactic::PlayerId) const;
    // WGP-26: retain emission context even when this step selects or retires the conflict.
    std::map<sim::EntityId, PendingConflictAlert> pending_alerts;
    // WGP-206: the invader of each land conflict admitted in this step, except a corruption mission. Presentation only.
    std::map<sim::EntityId, sim::galactic::PlayerId> land_invasions;
    std::vector<TacticalInputExecution> tactical_input_executions{};
    std::vector<sim::galactic::HeroReturnView> hero_returns; // WGUI-89: canonical humans; platform filters per requested seat.
};

struct RecordedConflict {
    std::uint64_t entry_tick{}; // galaxy tick whose ordered commit selects the child
    ConflictRecord conflict;
    friend bool operator==(const RecordedConflict&, const RecordedConflict&) = default;
};
struct RecordedAdmission {
    std::uint64_t entry_tick{}; // named conflict-service barrier after this galaxy commit
    ConflictRecord conflict;
    Arbitration arbitration;
    friend bool operator==(const RecordedAdmission&, const RecordedAdmission&) = default;
};
// #4058: a save keeps only the history since the previous save or load. The boundary it starts at carries the
// chained frontier: input_digest(k) = sha256(input_digest(k-1) || canonical bytes of the window), zero at a new game.
using HistoryDigest = std::array<std::uint8_t, 32>;
struct HistoryBoundary {
    std::uint64_t tick{};   // completed tick of the boundary; 0 for a new game
    HistoryDigest digest{}; // chained input digest through the boundary
    std::optional<sim::galactic::CommandOrderKey> last_key; // last sealed command (executed or pending) through it
    friend bool operator==(const HistoryBoundary&, const HistoryBoundary&) = default;
};
struct HistoryBase {
    HistoryBoundary at;
    // Counts keep command limits and the absolute native sequence identical to an unbounded session.
    std::uint64_t executed_dropped{}; // session-level executed commands before the boundary
    std::uint64_t native_dropped{};   // applied native journal entries before the boundary
    // Tactical envelopes dropped before the boundary, per conflict still unfinished (child cursor sanity bound).
    std::map<sim::EntityId, std::uint64_t> child_attempts;
    friend bool operator==(const HistoryBase&, const HistoryBase&) = default;
};

// The command envelope plus deterministic conflict-service selections. The flat EAWRGCR v1
// stream has no conflict-entry section yet; checkpoint/container owners serialize this seam.
struct GameRecording {
    sim::galactic::GalacticReplay commands;
    std::vector<RecordedConflict> conflicts;
    // Internal load prologues execute before player commands at their tick. They neither
    // advance time nor consume a seat's submission cursor.
    std::vector<sim::galactic::GameCommand> load_fixups{};
    std::vector<RecordedAdmission> admissions{};
    bool conflict_services{}; // opt-in ordered tail/timer context, even before the first arrival
    // The history in `commands` (numbered from native sequence 1) is the window after this boundary.
    HistoryBase base{};
    std::optional<std::uint64_t> multiplayer_vote_timeout{};
};
// The frontier a recording seals: chained over its base and the canonical replay bytes of its window; the key is the
// later of the base's last sealed command and the window's last command.
[[nodiscard]] core::Result<HistoryBoundary> history_frontier_of(const GameRecording& recording,
    std::span<const std::uint8_t> replay_bytes, std::uint64_t completed_tick);

struct PendingBattleInput {
    sim::galactic::CommandOrderKey outer{};
    std::vector<std::uint8_t> body;
    std::uint64_t producer_sequence{};
    friend bool operator==(const PendingBattleInput&, const PendingBattleInput&) = default;
};
// TL-20: the galactic object a story battle's Reinforce_Unit made when its creation ran, one row per creation in command order.
struct StoryReinforcementObject {
    std::uint64_t identity{}; // the creation's script reference namespace
    sim::EntityId object{};   // 0 when the galaxy has no object for the type
    bool kept{};              // temporary false: the object stays after the battle
    friend bool operator==(const StoryReinforcementObject&, const StoryReinforcementObject&) = default;
};
struct BattleCheckpoint {
    std::vector<std::uint8_t> state;
    script::authoritative::TacticalScriptSave scripts;
    std::map<sim::tactical::PlayerId, std::uint64_t> sequences;
    std::map<sim::EntityId, sim::tactical::PlayerId> killers;
    std::int32_t timeline{};
    // Parent tick (completed) at which the child timeline was last serviced; it lags the parent
    // across save-only and paused barriers, so a restore cannot derive it from the parent clock.
    std::uint64_t timeline_tick{};
    std::optional<std::vector<PendingBattleInput>> controller_inputs;
    std::vector<StoryReinforcementObject> story_reinforcements;
};
// WGS-P06: immutable, seat-approved battle perspective; observers have no command sink.
struct SeatBattleView {
    std::uint64_t completed_tick{};
    sim::tactical::PlayerId perspective{};
    bool commandable{};
    std::vector<sim::tactical::TacticalInstance> instances;
};
// Pure presentation boundary; works on published LiveGameSession ticks without a live owner.
[[nodiscard]] core::Result<SeatBattleView> seat_battle_view(const GameTick& tick, sim::SeatId seat);

using GalacticParentQuery = std::function<script::foc::GalacticContextAnswer(std::string_view, sim::tactical::PlayerId)>;
using GalacticParentQueryFactory = std::function<GalacticParentQuery(const ConflictRecord&)>;
inline constexpr std::string_view missing_conflict_scripts = "EAWR-CONFLICT-MISSING-SCRIPTS";
inline constexpr std::string_view unavailable_conflict_tactical = "EAWR-CONFLICT-TACTICAL-UNAVAILABLE";
// #9636 follow-up (WAR-18): the auto-resolver's initiate check failed because one side (or both) has no combatant. Not a fault:
// the session returns the conflict to arbitration over the live set.
inline constexpr std::string_view conflict_initiation_refused = "EAWR-CONFLICT-INITIATION-REFUSED";

class GameSession final {
public:
    GameSession(GameSession&&) noexcept;
    GameSession& operator=(GameSession&&) noexcept;
    ~GameSession();

    GameSession(const GameSession&) = delete;
    GameSession& operator=(const GameSession&) = delete;

    // Installed once on a fresh owner or after inactive checkpoint reconstruction.
    // Native state is restored after world/child/Lua/return identities exist and
    // before the first resumed service; the completed boundary is verified.
    [[nodiscard]] core::Result<void> set_galactic_ai_services(GalacticAiServices);
    // Fresh/restore owner barrier only. Gives the factory the actual retained
    // parent so production handlers never bind a detached campaign copy.
    using GalacticAiFactory = std::function<core::Result<GalacticAiServices>(sim::galactic::GalacticSession&)>;
    [[nodiscard]] core::Result<void> configure_galactic_ai_services(GalacticAiFactory);
    // Disk reconstruction installs typed native-effect owners without creating
    // or servicing an AI engine. Runtime bindings only, not retained state.
    using NativeReplayConfigurator = std::function<core::Result<void>(sim::galactic::GalacticSession&)>;
    [[nodiscard]] core::Result<void> configure_native_replay_owners(NativeReplayConfigurator);
    // Suppress external historical story delivery, including logs with no native effects.
    void begin_native_reconstruction() noexcept;
    [[nodiscard]] core::Result<void> finish_native_reconstruction(const sim::PartitionExecutor&);

    // Waits for an AI window body still on its lane thread, as a save does first, so that destroying the session afterwards
    // runs no script. A no-op without scripts.
    void settle_scripts() noexcept;
    [[nodiscard]] core::Result<GalacticAiSave> save_galactic_ai() const;
    // Read only at an inactive owner boundary; does not capture or service AI.
    [[nodiscard]] bool native_ai_installed() const noexcept;
    [[nodiscard]] core::Result<void> restore_galactic_ai(const GalacticAiSave&);
    // #8952: the native components the last restore_galactic_ai changed by a documented drop, with the bytes a capture right after
    // it holds (the saved component with exactly that drop applied). Empty when it changed nothing.
    [[nodiscard]] std::map<std::string, std::vector<std::uint8_t>> restored_galactic_ai_components() const;
    [[nodiscard]] core::Result<void> restore_planet_access(std::span<const std::uint8_t>);

    [[nodiscard]] static core::Result<GameSession> create(const sim::galactic::GalacticSetup& setup);
    // Flat command-envelope replay for a galaxy-only session. With conflict entries or load prologues, use
    // from_recording: the command envelope alone does not recreate the entry service.
    [[nodiscard]] static core::Result<GameSession> from_replay(const sim::galactic::GalacticReplay& replay,
        std::uint64_t local_auto_resolve_fingerprint = 0);
    using ContentResolver = std::function<core::Result<sim::tactical::TacticalContent>(const ConflictRecord&)>;
    using EntryResolver = std::function<core::Result<ResolvedConflictEntry>(
        const ConflictRecord&, const sim::galactic::GalacticSnapshot&, sim::EntityId)>;
    // Space assembly seams for synthetic owners; a complete layer install seals these setters.
    void set_entry_resolver(EntryResolver resolver);
    // AB-45: players whose "abilities default to autofire" preference is off. Written into the setup of every battle
    // entered from now on, which the battle's save and replay keep; a recorded battle keeps its own setup.
    // Multiplayer peers must hold the same list (the agreed roster supplies it).
    void set_manual_ability_players(std::vector<sim::galactic::PlayerId> players);
    [[nodiscard]] const std::vector<sim::galactic::PlayerId>& manual_ability_players() const noexcept;
    using ScriptFactory = std::function<core::Result<script::authoritative::ScriptScheduler>(const ConflictRecord&)>;
    // Resolvers rebuild pinned content/scripts without embedding content tables in replay state.
    [[nodiscard]] static core::Result<GameSession> from_recording(const GameRecording& recording,
        ContentResolver content, ScriptFactory scripts = {}, ScriptRequirement requirement = ScriptRequirement::required);
    // Same, then lets the caller register further layers (land) through install_conflict_layer before the first step.
    // The content/scripts above stay the space layer's; a recorded land child needs its own provider installed here.
    using LayerInstaller = std::function<core::Result<void>(GameSession&)>;
    [[nodiscard]] static core::Result<GameSession> from_recording(const GameRecording& recording,
        ContentResolver content, ScriptFactory scripts, ScriptRequirement requirement, LayerInstaller install_layers);
    // Checkpoint reconstruction binds the current rules after loading the saved session state.
    [[nodiscard]] static core::Result<GameSession> from_checkpoint_recording(const GameRecording& recording,
        ContentResolver content, ScriptFactory scripts, ScriptRequirement requirement);
    // With an offer pool the galaxy's production offer tables are pool indices (the checkpoint stores them once);
    // loading needs the same form the bytes were saved in.
    [[nodiscard]] core::Result<std::vector<std::uint8_t>> save_checkpoint_state(sim::galactic::OfferPool* pool = nullptr) const;
    [[nodiscard]] core::Result<void> load_checkpoint_state(std::span<const std::uint8_t>, sim::galactic::OfferPool* pool = nullptr);
    using AutoResolveStateWriter = std::function<core::Result<std::vector<std::uint8_t>>()>;
    using AutoResolveStateReader = std::function<core::Result<void>(std::span<const std::uint8_t>,
        const ConflictRecord&, const sim::galactic::GalacticSnapshot&)>;
    // Stateful resolver adapters provide their own bounded owner codec; pure callbacks need none.
    [[nodiscard]] sim::galactic::AutoResolveSelection auto_resolve_selection() const;
    [[nodiscard]] bool saved_auto_resolve_rules_differ(std::uint64_t local_fingerprint) const;
    void set_auto_resolver_inputs(std::shared_ptr<const AutoResolverInputs>);
    // #14030: the auto-resolver's load notes of this session, each handed out once. At the end of a load: with the modern
    // rules the profiles are prepared on `workers` and everything is returned, else what reading the settings file
    // reported and nothing is built. After a tick: what the profiles added once a switch during play has prepared them;
    // empty until then, and never waits.
    [[nodiscard]] std::vector<core::LoadNote> report_auto_resolver_notes(const sim::PartitionExecutor& workers);
    [[nodiscard]] std::vector<core::LoadNote> take_late_auto_resolver_notes();
    [[nodiscard]] const AutoResolverInputs* auto_resolver_inputs() const;
    // After checkpoint restore, include the solo override and outstanding conflict pins.
    [[nodiscard]] const AutoResolverInputs* modern_auto_resolver_inputs() const;
    void set_auto_resolve_checkpoint_services(AutoResolveStateWriter, AutoResolveStateReader);

    // Install fresh pinned schedulers, or restore their barrier save after galaxy reconstruction.
    [[nodiscard]] core::Result<void> install_galactic_scripts(script::authoritative::ScriptScheduler ai,
        script::authoritative::ScriptScheduler story,
        const std::optional<script::authoritative::GalacticScriptSave>& saved = {},
        std::optional<script::authoritative::ScriptScheduler> objects = {});
    [[nodiscard]] script::authoritative::ScriptedGalacticSession* galactic_scripts() noexcept;
    // WGP-178: what the campaign's resident scoring script answers to its results function for `player`, outside a battle, one
    // value per control in the given order (ScriptScheduler::ask: an empty value is a call that failed). It answers from its own
    // tables, the campaign's GlobalValues and the live galaxy, after the events it has not heard yet and the recorded quits.
    // The campaign is unchanged by it. Nothing when the campaign has no scoring script or the script has ended before; one that ends
    // while it is asked says so in ScriptAnswers::outcome.
    [[nodiscard]] core::Result<std::optional<script::authoritative::ScriptAnswers>> ask_scoring_script(
        sim::galactic::PlayerId player, std::span<const std::string_view> controls) const;
    // The Lua side of the plot engine (WST-53/55): the plot engine's per-event callbacks are forwarded to the
    // sub-plot scripts of the installed story scheduler. Absent: the callbacks are dropped, as before.
    void bind_story_scripts(std::shared_ptr<const GalacticStoryScripts>) noexcept;
    // docs/ui/tray-lua-api.md: a bound story script names EawrTray_On_Refresh, so a screen that starts sends TrayRefresh.
    [[nodiscard]] bool wants_tray_refresh() const noexcept;
    [[nodiscard]] core::Result<std::optional<script::authoritative::GalacticScriptSave>> save_galactic_scripts() const;

    // Every player, AI, script and test input enters here (ADR-015). Session and galactic layers
    // go to the galaxy; a tactical command needs a running battle, so without one it is refused.
    [[nodiscard]] core::Result<void> submit(const sim::galactic::GameCommand& command, ForecastTicket forecast = {});
    // #10201 (docs/behaviour/tactical-time-controls.md TP-03a): a reinforcement call-in of a solo player, made while the battle is
    // paused, runs between two session ticks in the child's paused frame: the objects exist and count to the population at once,
    // the child's tick and every other state stay (battle()->snapshot() is the new frame of the same tick). `command` is a
    // TacticalLayerCommand with `paused` set, keyed to the session tick that has not run. Success(true): it ran, and it is recorded
    // in record() like an executed command; a replay, a restore or a recording runs it again before the commands of its tick.
    // Success(false): nothing changed (a multiplayer or seat-controlled session, a story battle, a birth the paused frame cannot
    // make): submit it as an ordinary command and it runs in the next tick.
    [[nodiscard]] core::Result<bool> service_paused_battle(const sim::galactic::GameCommand& command);
    // Multiplayer setup keeps session ticks alive while agreed pause controls freeze the child and its scripts.
    // The saved setup, rather than a caller flag or local clock, determines this on replay and restore as well.
    [[nodiscard]] core::Result<GameTick> step(const sim::PartitionExecutor& executor);
    // The child owns one nested galactic pause level; only levels above that pause the child itself.
    [[nodiscard]] bool child_paused() const noexcept;
    // An order for the running battle's clock (pause, resume, battle speed) from a seat that is bound to the battle without a
    // player. The step refuses it by name; the network's shared clock limits ask the same question first (#9223).
    [[nodiscard]] bool outside_battle_clock(const sim::galactic::GameCommand& command) const noexcept;
    // Ordered conflict-service seam: stage an already selected entry for the next galaxy commit.
    // This is not a player-input path. The caller supplies immutable content matching its identity.
    [[nodiscard]] core::Result<void> stage_battle(ConflictRecord record, const sim::tactical::TacticalContent& content,
        script::authoritative::ScriptScheduler scripts);
    // An explicit scriptless synthetic stage cannot bypass an installed layer's requirement.
    [[nodiscard]] core::Result<void> stage_battle(ConflictRecord record, const sim::tactical::TacticalContent& content,
        ScriptRequirement requirement = ScriptRequirement::required);
    using ResultApplier = std::function<core::Result<void>(sim::galactic::GalacticSession&, const BattleResult&)>;
    // Layer returns receive the admitted conflict. Directly staged automatic outcomes
    // supply its identity, planet, layer and participants without a tactical roster.
    using LayerResultApplier = std::function<core::Result<void>(sim::galactic::GalacticSession&,
        const ConflictRecord&, const BattleResult&)>;
    using ResultDecorator = std::function<core::Result<void>(const ConflictRecord&,
        const sim::tactical::TacticalSession&, BattleResult&)>;
    // WGT-84: reads what one step of the child battle changed on its pads, see tactical_built_changes.
    using BuiltChangesReader = std::function<core::Result<TacticalBuiltChanges>(const ConflictRecord&,
        const sim::tactical::TacticalSession&, std::span<const sim::tactical::StandingPadChild> before,
        std::span<const std::pair<sim::EntityId, sim::tactical::PlayerId>> gone)>;
    using HeroDefeatResolver = std::function<core::Result<std::optional<sim::galactic::HeroDefeat>>(
        const ConflictRecord&, const ConflictForce&, const ForceResult&, const sim::galactic::GalacticSnapshot&)>;
    void set_hero_defeat_resolver(HeroDefeatResolver resolver);
    // WGCH-76/WGM-78..80: ordinary death/action owners supply a qualified defeat;
    // this owning boundary schedules returns and tests leaders even on refusal.
    [[nodiscard]] core::Result<sim::galactic::HeroSchedule> schedule_hero_defeat(
        const sim::galactic::HeroDefeat&, const sim::PartitionExecutor&);
    void set_hero_placement(sim::galactic::HeroPlacement placement);
    struct LiveHeroReturns {
        std::function<core::Result<bool>(sim::galactic::GalacticSession&,
            const sim::galactic::HeroReturnRecord&, sim::galactic::PlanetId, const sim::PartitionExecutor&)> place;
        std::function<core::Result<sim::galactic::HeroStructureState>(sim::galactic::GalacticSession&,
            const sim::galactic::HeroReturnRecord&, const sim::PartitionExecutor&)> structures;
    };
    // Fresh and restored owners bind providers; callbacks receive the current world and tick executor.
    void set_live_hero_returns(LiveHeroReturns services);
    // TL-20: makes a story battle reinforcement's galactic object of the type for the player at the planet and answers its
    // identity (0 when it made no object, then with the reason). An answer without an object says the galaxy did not change;
    // every failure is a session error, whatever the spawner did before it. Not journaled, like a due hero's placement: a
    // replay that steps the battle makes it again, and a battle restored without its steps makes its saved rows that have an
    // object again. Bound with the stock hero returns; without one a reinforcement has no galactic object.
    struct StorySpawn { sim::EntityId object{}; std::string refusal; };
    using StorySpawner = std::function<core::Result<StorySpawn>(sim::galactic::GalacticSession&, sim::galactic::PlayerId,
        sim::galactic::PlanetId, sim::galactic::TypeId, const sim::PartitionExecutor&)>;
    void set_story_spawner(StorySpawner);
    // #683: the plot rewards the engine queued (WST-40/41/64) are applied once per galaxy step after the hosted work
    // (GFS-15), inside the tick executor. The provider owns the stock bindings; a reward it declines, or that no
    // provider is bound for, is reported by name and never dropped silently. A step that replays the native journal
    // applies nothing: the journal carries the effects.
    struct StoryRewardOutcome { bool applied{}; std::string note; };
    using StoryRewardApplier = std::function<core::Result<StoryRewardOutcome>(
        sim::galactic::GalacticSession&, const sim::galactic::story::Triggered&, const sim::PartitionExecutor&)>;
    void set_story_rewards(StoryRewardApplier);
    // WST-20/32: direct planet rewards run after control. Hold their ownership broadcasts until the reward reports its losses.
    using RewardConquestHandler = std::function<void(std::uint64_t, const sim::galactic::PoliticalControlEffect&)>;
    [[nodiscard]] RewardConquestHandler reward_conquest_handler();
    // Replay reaches the end of the reward's journal group after any capture payment.
    [[nodiscard]] std::function<void(std::uint64_t)> reward_group_end_handler();
    // DC-5 #8378: the applier of the campaign-effect debug verbs (money, spawn, kill, tech). It runs once per admitted envelope
    // at the agreed tick, after the gate and the latch, inside the tick executor; it applies through the trusted writers, which
    // journal what applied. A step that replays the native journal does not call it. A refusal is a diagnostic, never a failure
    // of the session. Without an applier those verbs are refused by name.
    using DebugVerbApplier = std::function<core::Result<void>(
        sim::galactic::GalacticSession&, const sim::galactic::DebugConsoleCommand&, const sim::PartitionExecutor&)>;
    void set_debug_verbs(DebugVerbApplier);
    // #6917: the entry the live AI runtime gives the control-switch story reward (a player and an AI player type name; the result is
    // empty when the switch was accepted, else the reason it was not). The slot is shared and filled at install, so the reward provider
    // (bound when the session starts) and the AI runtime meet in either order; empty when no native AI is installed.
    using AiControlSwitch = std::function<core::Result<std::string>(sim::galactic::PlayerId, std::string_view)>;
    [[nodiscard]] std::shared_ptr<AiControlSwitch> ai_control_switch_slot();
    using BattleAiTypes = std::map<sim::galactic::PlayerId, std::string>;
    void set_battle_ai_types(std::function<BattleAiTypes()> read);
    [[nodiscard]] std::function<BattleAiTypes()> battle_ai_type_provider() const;
    // Supply the saved campaign profiles while a checkpoint rebuilds its child, before native AI installation.
    [[nodiscard]] core::Result<void> prepare_saved_battle_ai_types(const GalacticAiSave&);
    // LOAD_CAMPAIGN (WST-95): the request the last such reward recorded, until the host settles it (starting the named
    // campaign, or refusing the target and keeping this session). While it is pending the session cannot be saved
    // (checkpoint_recording refuses): it is about to be replaced, and a save would carry a request no restore acts on.
    [[nodiscard]] const std::optional<CampaignSwitchRequest>& pending_campaign_switch() const noexcept;
    std::optional<CampaignSwitchRequest> settle_campaign_switch() noexcept;
    [[nodiscard]] const BattleResult* latest_tactical_result() const noexcept;
    // Recorded solo presentation policy; configure before the live owner starts.
    [[nodiscard]] core::Result<void> set_interactive_seat(sim::galactic::SeatId);
    [[nodiscard]] sim::EntityId battle_summary_hold() const noexcept;
    [[nodiscard]] const ConflictRecord* latest_tactical_context() const noexcept;
    [[nodiscard]] core::Result<void> restore_latest_tactical_result(ConflictRecord context, BattleResult result);
    void clear_latest_tactical_result() noexcept;
    [[nodiscard]] const TacticalReturnState& return_state() const noexcept;
    [[nodiscard]] core::Result<std::vector<std::uint8_t>> save_return_state() const;
    [[nodiscard]] core::Result<void> restore_return_state(std::span<const std::uint8_t> bytes);
    using ChildConfigurator = std::function<core::Result<void>(script::authoritative::ScriptedTacticalSession&)>;
    // The return service installs this at creation; it is called once at the child-ending barrier.
    void set_result_applier(ResultApplier applier);
    [[nodiscard]] core::Result<void> stage_auto_resolve_outcome(const AutoResolveOutcomeApplication& application);
    void set_auto_resolve_outcome_services(AutoResolveOutcomeServices services);
    // WAR-54/63: chronological runtime history, never checkpointed or hashed.
    [[nodiscard]] std::vector<AutoResolveOutcomeApplication> auto_resolve_history() const;
    void clear_auto_resolve_history(bool keep_recorded = false) noexcept;
    [[nodiscard]] std::shared_ptr<const AutoResolveOutcomeApplication> latest_auto_resolve_outcome() const noexcept;
    using AutoResolveProgressReader = std::function<std::optional<AutoResolveProgress>()>;
    void set_auto_resolve_progress_reader(AutoResolveProgressReader reader);
    using AutoResolveWithdrawal = std::function<bool(sim::EntityId, sim::galactic::PlayerId)>;
    void set_auto_resolve_withdrawal(AutoResolveWithdrawal withdraw);
    [[nodiscard]] std::optional<AutoResolveProgress> auto_resolve_progress() const;
    [[nodiscard]] bool auto_resolve_needs_service() const noexcept;
    // True in the one paused step between an unprompted battle's pause and its set-up; no input ends that step.
    [[nodiscard]] bool battle_entry_needs_service() const noexcept;
    void set_control_effects_handler(sim::galactic::GalacticSession::ControlEffectsHandler handler);
    [[nodiscard]] core::Result<void> change_actor_current_type(sim::EntityId, sim::galactic::TypeId);
    [[nodiscard]] core::Result<void> set_ability_lifecycle(sim::EntityId, bool enabled, bool cancelled, sim::galactic::AbilityKind = sim::galactic::AbilityKind::black_market);
    using StoryNoticeHandler = std::function<core::Result<void>(const GameStoryNotice&)>;
    // WGM-192 / WAR-59: synchronous native producers; the plot engine owns reduction.
    void set_story_notice_handler(StoryNoticeHandler);
    // Authored content, rebuilt on load; no fixture names in runtime paths.
    void set_story_identities(std::map<sim::galactic::PlanetId, std::string> planets,
        std::map<sim::galactic::PlayerId, std::string> factions, std::map<sim::galactic::TypeId, std::string> types = {},
        std::set<sim::galactic::TypeId> heroes = {},
        // WST-34: the types whose removal raises STORY_TACTICAL_DESTROY in the galaxy (heroes and selectable objects).
        std::set<sim::galactic::TypeId> destroy_noticed = {});
    // WST-113: the registered black-market item names in registration order (the item with ordinal N is names[N - 1]), for the
    // STORY_BUY_BLACK_MARKET notice; rebuilt on load like the identities, never saved.
    void set_story_market_items(std::vector<std::string> names);
    // WST-44: the sub-plots of each story mission the campaign's plots link to, by upper-cased plot file name (LINK_TACTICAL
    // parameter 7); rebuilt on load like the identities, never saved.
    void set_story_missions(std::map<std::string, std::vector<sim::galactic::story::SubPlotDef>> plots);
    // WST-50: a story battle asked for by LINK_TACTICAL and not yet queued (the battle plot, its map and the linked-mission
    // options). Saved in the campaign owner (format 8); the story battle commit fills it.
    struct StoryBattleRequest {
        sim::galactic::PlanetId planet{};
        sim::galactic::PlayerId invader{}, defender{};
        std::string map, plot;
        std::vector<std::uint8_t> options;
        friend bool operator==(const StoryBattleRequest&, const StoryBattleRequest&) = default;
    };
    using PendingLandMission = campaign::PendingLandMission; // WST-123
    void set_technology_notice_handler(sim::galactic::GalacticSession::TechnologyNoticeHandler);
    // Apply a LOAD_CAMPAIGN tech override after startup and before the first tick. On failure discard this prepared session.
    [[nodiscard]] core::Result<void> apply_handoff_starting_tech(std::int64_t level);
    // WGS-07/WGS-140: install the loaded plots before the first step (or before a checkpoint restore
    // fills the saved state). Fails when plots are already installed or the session has stepped.
    // `notes` (the loader's skipped files and dropped events) and the engine's own refusals are published once,
    // one line each, as diagnostics of the first step.
    [[nodiscard]] core::Result<void> install_story(sim::galactic::story::Config, std::vector<sim::galactic::story::PlotRecord>,
        std::vector<sim::galactic::story::SubPlotDef>, std::vector<std::string> notes = {});
    // WST-31/33: what the campaign's start tells the installed plots before their first service (starting_creation_notices).
    void set_story_start(std::vector<sim::galactic::GalacticSession::StoryCreationNotice>);
    [[nodiscard]] const sim::galactic::story::Engine* story_engine() const noexcept;
    // WST-42: whether a plot has the fog of war switched off for the campaign's next space battle. The running story battle's
    // plot decides once it ran ENABLE_FOW; what that battle itself draws is its own world's story_world().fog_off.
    [[nodiscard]] bool fog_switched_off() const noexcept;
    // WST-121: the running story battle's own speech queue (the presentation plays it and reports each line with
    // StoryBattleSpeechDone); null without a story battle.
    [[nodiscard]] const sim::galactic::story::SpeechQueue* battle_story_speech() const noexcept;
    // WST-37: the running story battle's own plot engine (its click listeners tell the battle HUD what to report); null
    // without a story battle.
    [[nodiscard]] const sim::galactic::story::Engine* battle_story_engine() const noexcept;
    // STORY_MOVE: the named-hero types, derived from the type table by set_story_identities on setup and again on load; never saved.
    [[nodiscard]] const std::set<sim::galactic::TypeId>& story_heroes() const noexcept;
    // WST-56: a Lua plot request (AI intervention plans) applied to the installed plot engine. It is observable
    // output of the AI service phase: once applied the phase can no longer be rolled back and rerun.
    [[nodiscard]] core::Result<void> apply_story_plot(const sim::galactic::story::PlotCommand&);
    // The same request as a callable bound to the session's heap state rather than to this handle, so it stays valid
    // when the GameSession object is moved; it is valid only while the session lives (the AI runtime that holds it is
    // owned by the session).
    [[nodiscard]] std::function<core::Result<void>(const sim::galactic::story::PlotCommand&)> story_plot_applier();
    // Connects the story scripts' link to this session's plot engine and installs the ordered commit of what the scripts
    // stage (see GalacticStoryLink). Needs the plots and the galactic schedulers installed; before the first step.
    [[nodiscard]] core::Result<void> connect_story_link(const std::shared_ptr<GalacticStoryLink>&);
    // WST-58: a plot owner's holocron goals; null before the owner's first story dialog. Checkpointed, not hashed.
    [[nodiscard]] const sim::galactic::story::GoalsState* story_goals(sim::galactic::story::Player) const noexcept;
    void set_feedback_notice_handler(sim::galactic::GalacticSession::FeedbackNoticeHandler);
    [[nodiscard]] core::Result<sim::math::Fixed> set_technology_price_modifier(const sim::galactic::GalacticSession::TechnologyPriceWrite&);
    // WGEP-05/163..165 native credit-halt sabotage writer and explicit source removal.
    [[nodiscard]] core::Result<sim::galactic::GalacticSession::IncomeBlockerReceipt> halt_planet_credits(
        sim::EntityId actor, sim::galactic::PlanetId planet);
    [[nodiscard]] core::Result<bool> remove_income_blocker(sim::galactic::PlanetId planet, sim::EntityId source);
    [[nodiscard]] core::Result<std::int64_t> set_technology(const sim::galactic::GalacticSession::TechnologyWrite&);
    [[nodiscard]] core::Result<std::int64_t> increment_technology(sim::galactic::PlayerId);
    // WST-64 (#683): the journaled production unlock/lock writer and its faction post-check.
    [[nodiscard]] core::Result<sim::galactic::GalacticSession::ProductionLockReceipt> apply_production_lock(
        const sim::galactic::GalacticSession::ProductionLockWrite&);
    void set_movement_access_provider(sim::galactic::GalacticSession::MovementAccessProvider provider);
    // Installs pinned translators/AI engine on each newly built child, before its first step.
    void set_child_configurator(ChildConfigurator configure);
    // A paired parent-aware host must be installed before child reconstruction.
    [[nodiscard]] core::Result<void> set_child_script_services(ScriptFactory scripts, ChildConfigurator configure);
    [[nodiscard]] core::Result<void> set_child_script_services(BattleLayer, ScriptFactory, ChildConfigurator);
    // WGM-41..49: source-qualified admission/map/roster owner supplies the FT-09-built
    // record. No distance heuristic, map default, frame schedule or solver is inferred here.
    using ConflictService = std::function<core::Result<std::optional<RecordedAdmission>>(
        const sim::galactic::GalacticSnapshot&, const sim::galactic::GalacticEvent&, sim::EntityId)>;
    // DEV-43 (#9634): installs the retreat rules provider of one layer (the stock host installs it with the layer services).
    void set_pending_retreat_planner(BattleLayer, PendingRetreatPlanner);
    void set_conflict_service(ConflictService service, ContentResolver content, ScriptFactory scripts = {}, ScriptRequirement requirement = ScriptRequirement::required);
    using NativeConflictService = std::function<core::Result<std::optional<RecordedAdmission>>(
        const sim::galactic::GalacticSnapshot&, const sim::galactic::GalacticSession::NativeInvasion&, sim::EntityId)>;
    void set_native_conflict_service(NativeConflictService service);
    struct ConflictLayerServices {
        EntryResolver entry;
        ContentResolver content;
        ScriptFactory scripts;
        ChildConfigurator configure;
        ResultDecorator decorate;
        BuiltChangesReader built; // absent: this layer records nothing that was built on its pads
        LayerResultApplier apply; // absent preserves the default land persistence writer
        ConflictService admission;
        NativeConflictService native_admission;
        // DEV-43 (#9634): the retreat rules of a pending conflict of this layer, from the frozen conflict and the effective XML.
        // Absent: the prompt offers no retreat for this layer (refusal `unavailable`).
        PendingRetreatPlanner pending_retreat;
        ScriptRequirement script_requirement{ScriptRequirement::required};
        // Empty for a tactical provider. Otherwise ordinary choices use auto-resolve,
        // and forced/direct child construction returns this provider's named refusal.
        std::string tactical_refusal;
        // The campaign's own "Always" (CampaignSetupPlan::auto_resolve): no conflict of this layer waits for a choice (#14112). Every
        // reader of a land prompt asks for it here; a room's "Always" is part of the agreed setup.
        bool auto_resolve_always{};
        // CGS-28: this one conflict can never be entered (its map file is absent). The prompt keeps its Auto-Resolve choice;
        // where there is none (a forced battle, or a direct tactical route) the conflict is auto-resolved instead.
        std::function<bool(const ConflictRecord&)> map_absent;
    };
    // One complete install per layer, before child construction. Parent queries are additive.
    [[nodiscard]] core::Result<void> install_conflict_layer(BattleLayer, ConflictLayerServices);
    [[nodiscard]] core::Result<void> add_conflict_parent_queries(BattleLayer, GalacticParentQueryFactory);
    [[nodiscard]] bool has_conflict_parent_queries(BattleLayer) const noexcept;
    [[nodiscard]] GalacticParentQueryFactory conflict_parent_queries(BattleLayer) const;
    // L-55 (#8532): the campaign owner's GlobalValue link for its tactical children (each child's AI seeds from it and
    // publishes to it) and the write-back this session runs at the child-ending barrier, before the campaign services again.
    struct ChildGlobals {
        std::shared_ptr<script::foc::CampaignGlobals> link;
        std::function<core::Result<void>()> write_back;
    };
    void set_child_globals(ChildGlobals globals);
    // #9324: the campaign owner's reaction to a strategic auto-resolve beginning (retail: the scoring module's tactical-statistics
    // reset reaches the registry; no tactical ending event). Run once per conflict, when the solver initiates it, as a checked
    // commit into the campaign registry; unset (the default) does nothing.
    using AutoResolveRegistryReset = std::function<core::Result<void>()>;
    void set_auto_resolve_registry_reset(AutoResolveRegistryReset reset);
    // The link installed when a child is built (the owner may install it after the layer services were wired). A child
    // built before that, as a restored one is, gets a stand-in that hands over to the link when it arrives (#13067).
    [[nodiscard]] std::function<std::shared_ptr<script::foc::CampaignGlobals>()> child_globals() const;

    using CorruptionMissionService = std::function<core::Result<std::optional<RecordedAdmission>>(
        const sim::galactic::GalacticSnapshot&, const sim::galactic::LiveCorruptionMission&,
        const sim::galactic::CorruptionChoice&, sim::EntityId)>;
    void set_corruption_mission_service(CorruptionMissionService);
    // WGCH-197: the pure check the corruption menu and the pre-debit probe ask before a space mission is offered or paid
    // for (choice, invader, defender). Unset means a set service is taken as ready.
    using CorruptionMissionReadiness = std::function<bool(const sim::galactic::CorruptionChoice&,
        sim::galactic::PlayerId invader, sim::galactic::PlayerId defender)>;
    void set_corruption_mission_readiness(CorruptionMissionReadiness);
    [[nodiscard]] core::Result<void> finish_corruption_mission(std::uint64_t, sim::galactic::CorruptionMissionState);
    // WST-44/50: the service that builds a queued space story battle (StoryBattleRequest: the planet, the attacker and
    // defender, the map, the mission plot and its options, StoryBattleOptions) as a conflict through the space entry.
    using StoryBattleService = std::function<core::Result<std::optional<RecordedAdmission>>(
        const sim::galactic::GalacticSnapshot&, const StoryBattleRequest&, sim::EntityId)>;
    void set_story_battle_service(StoryBattleService);
    [[nodiscard]] const PendingLandMission* pending_land_mission() const noexcept;
    // WST-45/55: what a story battle's child needs to run its mission plot: the plot link for Get_Story_Plot and the hook that
    // wraps the battle host's engine. Without a plot only campaign controller changes are supplied, if any.
    // Called when the child is made, fresh or restored.
    struct StoryBattleHooks {
        std::shared_ptr<const script::foc::StoryPlotLink> link;
        BattleAiTypes switched_types; // WGS-136: campaign rewards before the battle
        bool switches_control{}; // the plot can change controllers, even with runtime parameters
        std::function<core::Result<std::shared_ptr<script::authoritative::ScriptEngine>>(script::authoritative::ScriptedTacticalSession&,
            std::shared_ptr<script::authoritative::ScriptEngine>)> wrap;
        // The battle's object types by upper-case name (sorted), for the plot rewards that name one (CHANGE_OWNER).
        std::function<void(std::shared_ptr<const std::vector<std::pair<std::string, sim::tactical::TypeId>>>)> types;
    };
    [[nodiscard]] core::Result<std::optional<StoryBattleHooks>> story_battle_hooks(const ConflictRecord&);
    // The same, bound to the session's heap state (safe to keep in a service the session owns).
    [[nodiscard]] std::function<core::Result<std::optional<StoryBattleHooks>>(const ConflictRecord&)> story_battle_hook_provider();
    // WGCH-67/140: trusted shared ruins request (native effect 17); false means nothing was applied.
    [[nodiscard]] core::Result<bool> request_planet_ruins(sim::galactic::PlanetId, bool destroy = true);
    [[nodiscard]] core::Result<void> queue_conflict(ConflictRecord record, Arbitration arbitration);
    [[nodiscard]] const ConflictRecord* pending_conflict() const noexcept;
    // Same pending/staged fact passed to the ordinary world's management admission.
    [[nodiscard]] bool has_pending_conflict_for_admission() const noexcept;
    struct NativeConflictReaders { std::function<bool()> admission, global; };
    // Borrowed from this session's stable Impl; bind anew on each load and keep
    // only while this session's owners live. Moving GameSession preserves them.
    [[nodiscard]] NativeConflictReaders native_conflict_readers() const;
    [[nodiscard]] std::optional<PendingConflictView> pending_conflict_view(sim::galactic::SeatId observer = {}) const;
    using PendingBattleAlertReader = std::function<std::optional<PendingBattleAlertInputs>(const ConflictRecord&)>;
    // Empty result means its sourced delay/solver has not completed. No frame-to-wall-clock
    // conversion or substitute winner is invented by this session. The admitted arbitration carries
    // the route (dialog delay, WAR-06/51) and the overrun loser (WAR-04/50).
    using AutoResolver = std::function<core::Result<std::optional<AutoResolveOutcomeApplication>>(
        const ConflictRecord&, const sim::galactic::GalacticSnapshot&, const sim::PartitionExecutor&, const Arbitration&)>;
    using ForecastService = std::function<ForecastPoll(const ConflictRecord&,
        std::shared_ptr<const sim::galactic::GalacticSnapshot>, const sim::galactic::AutoResolveSelection&,
        sim::galactic::PlayerId, const ForecastTicket&)>;
    void set_forecast_service(ForecastService service);
    // #14121: one local background solve of a networked game's open battle, shared by the cards of both sides. It is
    // presentation only: nothing of it is sent, recorded or hashed, and no vote asks it.
    class RoomForecast {
    public:
        virtual ~RoomForecast() = default;
        [[nodiscard]] virtual bool finished() const = 0; // never waits
        // After finished(): one side's card, never null. `view` is that player's own map view, the only source of its enemy part.
        [[nodiscard]] virtual ForecastTicket card(sim::galactic::PlayerId,
            std::shared_ptr<const sim::galactic::GalacticSnapshot> view) const = 0;
        // After finished(): whether the battle ended as the cards said. True when no card could be shown.
        [[nodiscard]] virtual bool agrees(const AutoResolveOutcomeApplication&) const = 0;
    };
    using RoomForecastService = std::function<std::shared_ptr<const RoomForecast>(const ConflictRecord&,
        std::shared_ptr<const sim::galactic::GalacticSnapshot>, const sim::galactic::AutoResolveSelection&)>;
    void set_room_forecast_service(RoomForecastService service);
    // Debug and test builds compare the shared result with the forecast shown here and report a difference. Nothing acts on
    // it. A debug build reports to stderr by default; empty turns the comparison off.
    void set_room_forecast_check(std::function<void(const std::string&)> report);
    [[nodiscard]] bool validate_forecast(sim::EntityId conflict, const ForecastTicket&) const;
    void set_auto_resolver(AutoResolver resolve);
    // #9636 follow-up (WAR-18): the resolver's own initiate check as a question, without starting a solve: `contested` is true when
    // the live gather (WAR-13/14: orbit fleets at the conflict planet and landed objects) finds a combatant on both sides. Begin asks it
    // before it builds a battle; an unset check means the battle is entered as admitted. `forces` is the live manifest of the same
    // gather (a replacement or arriving force included, ascending ID): Begin stages the admitted forces that are still here plus
    // the ones listed here, so the battle fights the live set Auto fights. Empty: the live manifest could not be built, the admitted
    // forces stand.
    struct ConflictLiveCheck {
        bool contested{true};
        std::vector<ConflictForce> forces;
    };
    using ConflictViability = std::function<core::Result<ConflictLiveCheck>(
        const ConflictRecord&, const sim::galactic::GalacticSnapshot&, const sim::PartitionExecutor&)>;
    void set_conflict_viability(ConflictViability viability);
    // #8171: a multiplayer game settles an unenterable battle through this resolver on every peer, so a multiplayer
    // live start or restore must have one installed.
    [[nodiscard]] bool has_auto_resolver() const noexcept;
    using VoteProgress = std::function<core::Result<std::optional<bool>>(
        const ConflictRecord&, const std::map<sim::galactic::PlayerId, bool>&)>;
    void set_vote_progress(VoteProgress progress);
    // GCMP-06 / WGM-47: session-tick timeout injected from mounted XML. Explicit
    // choices still enter through BattleChoice in the agreed seat inbox.
    [[nodiscard]] core::Result<void> configure_multiplayer_votes(std::uint64_t timeout_ticks);
    // WAR-74 / WAR-08 content constants (mounted data, the same on every peer; not part of the checkpoint, set by the live
    // conflict install on a fresh start and on a restore). `vote_default_tactical` is AutoResolveVoteDefaultToTactical; since the owner
    // decision of 2026-12-14 (#10367) it no longer changes the timeout: a side that did not vote by the deadline always chooses
    // Begin (retail's stock False would auto-resolve). `bypass_auto_resolve` is AlwaysBypassAutoResolve: the pending-battle
    // alert offers Begin only. Without a call: Begin on timeout, button offered.
    void set_auto_resolve_tags(bool vote_default_tactical, bool bypass_auto_resolve) noexcept;
    // Named zoom/vote/load/speech eligibility input of the manager tail (WGM-43/47,
    // GFD-18). A closed gate delays arbitration, without inventing a timeout.
    using ConflictGate = std::function<bool(const sim::galactic::GalacticSnapshot&)>;
    void set_conflict_gate(ConflictGate gate);
    void set_state_hasher(std::shared_ptr<sim::StateHasher> hasher) noexcept;
    // #8432: whether an ordinary galactic tick encodes and hashes its state (default always). on_demand is for a solo
    // session that compares no tick hash: such a tick returns an empty state_hash and state_sha256, and the skipped
    // work (section encode, scripts' sync digest, native digest, frame-end composition) is done by the next hash that is
    // taken (state_sha256(), a save, a checkpoint) with the same bytes. Battle (child) ticks, hash verification and the
    // native oracle trace keep hashing every tick. Lockstep, replay verification and the tests never set it.
    void set_state_hash_policy(sim::StateHashPolicy policy) noexcept;
    [[nodiscard]] sim::StateHashPolicy state_hash_policy() const noexcept;

    [[nodiscard]] std::uint64_t completed_tick() const noexcept;
    [[nodiscard]] SessionMode mode() const noexcept;
    // Queries/binds never run the producer. Reader survives moves and refuses
    // after owner expiry; historical copies own their mode/tick/value.
    [[nodiscard]] core::Result<int> timeline(ModeId) const;
    [[nodiscard]] core::Result<int> active_timeline() const;
    [[nodiscard]] std::function<core::Result<int>()> active_timeline_reader() const;
    [[nodiscard]] std::shared_ptr<const ModeTimelineSnapshot> historical_child_timeline() const;
    // Fixed child identity: current copies while active, finalized copies after
    // retirement; never redirects to a later child or retains the game owner.
    using ChildTimelineReader = std::function<core::Result<std::shared_ptr<const ModeTimelineSnapshot>>() >;
    [[nodiscard]] ChildTimelineReader child_timeline_reader(ModeId) const;
    // Production path: no allocation per successful read. The factory remains
    // valid across wrapper moves and can bind identities created after load.
    using ChildTimelineValueReader = std::function<core::Result<ModeTimelineSnapshot>()>;
    using ChildTimelineReaderFactory = std::function<ChildTimelineValueReader(ModeId)>;
    [[nodiscard]] ChildTimelineReaderFactory child_timeline_reader_factory() const;
    [[nodiscard]] ModeTimelineState save_timeline() const;
    [[nodiscard]] core::Result<void> restore_timeline(const ModeTimelineState&);
    // Named tech-owner seam: complete current player list, including noncombatants;
    // never restricted to the tactical roster and never a parent-tech fallback.
    // Return one tech value per supplied ascending-ID player index. The supplied
    // IDs select the global owner list, not the deployed tactical participants.
    using ChildTimelineTech = std::function<core::Result<std::span<const std::int64_t>>(
        ModeId, std::span<const sim::galactic::GalacticPlayer>)>;
    void set_child_timeline_tech(ChildTimelineTech);
    [[nodiscard]] const sim::galactic::GalacticSession& galaxy() const noexcept;
    // DC-3 #8377: the "debug used" latch. Absent (count 0) in every clean game: it adds no byte to the hash, replay or save then.
    [[nodiscard]] const sim::galactic::DebugUsedLatch& debug_used() const noexcept;
    // A direct checkpoint restore sets the latch from section 23; a restore by recording rebuilds it by executing the commands.
    void restore_debug_used(const sim::galactic::DebugUsedLatch& latch) noexcept;
    // #13445: the standing instant build switches the same section carries.
    void restore_instant_build(std::span<const sim::galactic::PlayerId> players);
    // WGS-170/173: callback-completed active-mode boundary, never parent fallback.
    [[nodiscard]] sim::galactic::story::RewardResult apply_story_reward(
        const sim::galactic::story::Reward&, const sim::PartitionExecutor&);
    [[nodiscard]] core::Result<void> restore_victory_state(const sim::galactic::VictoryState&);
    [[nodiscard]] core::Result<void> restore_actor_representations(std::span<const std::uint8_t> census_section);
    [[nodiscard]] std::string state_sha256() const;
    // Names and short digests of the parts state_sha256() is built from (galaxy, child world/script/context, native AI, story,
    // summary, timeline), so a restore that refuses on a hash mismatch can say which part differs. Diagnostic use only.
    [[nodiscard]] std::string hash_components() const;
    [[nodiscard]] sim::galactic::GalacticReplay record() const;
    [[nodiscard]] GameRecording recording() const;
    // Complete accepted input, including future commands/conflicts and load prologues.
    // A failed session cannot be saved. Staged child scripts must be replayable by the resolver.
    [[nodiscard]] core::Result<GameRecording> checkpoint_recording() const;
    // #4058 bounded history. A save/load moves the base at the START of the next step, so a capture or recapture
    // right after either still sees the window it was taken with. The frontier is what a save taken now seals.
    [[nodiscard]] const HistoryBase& history_base() const noexcept;
    [[nodiscard]] std::map<sim::SeatId, std::uint64_t> producer_sequences() const;
    [[nodiscard]] std::span<const std::uint8_t> network_resume_state() const noexcept;
    [[nodiscard]] core::Result<void> retain_network_resume_state(std::span<const std::uint8_t>);
    [[nodiscard]] core::Result<void> retain_network_producer_sequences(const std::map<sim::SeatId, std::uint64_t>&);
    [[nodiscard]] core::Result<HistoryBoundary> history_frontier() const;
    void schedule_history_rebase(HistoryBoundary boundary);
    // Hot join: a base moved by a save or load applies at the next step. A recovery base records whether that is pending on the
    // running games; a returner restored from a base without it drops the rebase its own load scheduled.
    [[nodiscard]] bool history_rebase_scheduled() const noexcept;
    void cancel_history_rebase() noexcept;
    // Replay-oracle seam: continue a session restored at a save with the next save's window (the commands, conflicts,
    // admissions, prologues and native effects after that boundary that it does not already hold).
    [[nodiscard]] core::Result<void> append_recording_window(const GameRecording& window);
    [[nodiscard]] core::Result<void> apply_load_fixup(const sim::galactic::GameCommand& command);
    // #7869: seat extra humans in a just-restored multiplayer save, one on each listed faction, in order, at the
    // current frontier (a faction may repeat; the session refuses a ninth human). A pure
    // function of the restored seat table and `extra_players`: the same list gives every peer the same seats and
    // the same state hash. Recorded as load-prologue commands, so a later save and a replay reproduce it.
    // `seats`, when given, names the seat of each (rows of a running match's table that stayed empty are skipped).
    [[nodiscard]] core::Result<void> admit_human_seats(std::span<const sim::galactic::PlayerId> extra_players, std::span<const sim::SeatId> seats = {});
    // WGS-P12 (#11147): a new human seat joins the RUNNING game at its current frontier. plan_seat_admission is the one command
    // every peer builds from the agreed seat table; validate_seat_admission accepts nothing else, and nothing while a battle is
    // pending, staged, running or returning. stage_seat_admission queues it as a prologue command of this tick: step()
    // applies it before the tick's commands, exactly as a restored recording does, so a save, a replay and a returning player's log all
    // reproduce it. Staging changes no state; at most one admission per tick.
    // `seat` is the row of the agreed table; zero: the next id. A higher one skips rows whose person never came in.
    [[nodiscard]] core::Result<sim::galactic::GameCommand> plan_seat_admission(sim::galactic::PlayerId player, sim::SeatId seat = {}) const;
    [[nodiscard]] core::Result<void> validate_seat_admission(const sim::galactic::GameCommand& command) const;
    [[nodiscard]] core::Result<void> stage_seat_admission(const sim::galactic::GameCommand& command);
    // #7876: re-seat departed human seats of a just-restored save, in order, as recorded SeatRejoin load-prologue commands
    // (a returning or new player takes the seat a dropped player left). Each seat must be an inactive human seat.
    [[nodiscard]] core::Result<void> reseat_human_seats(std::span<const sim::SeatId> seats);
    // #8890: saved human seats nobody in the room holds leave at the load barrier, as recorded SeatLeave load-prologue commands
    // (the same departure a quitting player causes: the faction's fallback AI seat takes over). Each seat must be an active human seat.
    [[nodiscard]] core::Result<void> depart_human_seats(std::span<const sim::SeatId> seats);
    [[nodiscard]] core::Result<void> apply_restore_prologue();
    [[nodiscard]] const ConflictRecord* conflict() const noexcept;
    [[nodiscard]] const sim::tactical::TacticalSession* battle() const noexcept;
    // A battle is being chosen, prepared, fought or returned: from its admission until its result is in the galaxy, however it ends
    // (won, retreated from or auto-resolved). battle() names the fought part alone.
    [[nodiscard]] bool battle_unsettled() const noexcept;
    [[nodiscard]] core::Result<SeatBattleView> battle_view(sim::SeatId seat) const;
    [[nodiscard]] sim::galactic::FactionControl battle_controller(sim::galactic::PlayerId player) const noexcept;
    // Non-owning teardown observation; never serialized or hashed.
    [[nodiscard]] std::weak_ptr<const void> battle_lifetime() const noexcept;
    // Ordinary standalone tactical replay, retained after return for the existing M2 tools.
    [[nodiscard]] std::optional<sim::tactical::TacticalReplay> battle_record() const;
    [[nodiscard]] core::Result<std::optional<BattleCheckpoint>> save_battle_checkpoint() const;
    // Restore a live child after its entry barrier has been reconstructed. Consumes only
    // parent controls/envelopes to the saved barrier; never services the saved child again.
    [[nodiscard]] core::Result<void> restore_battle_checkpoint(const BattleCheckpoint& saved,
        const sim::tactical::TacticalReplay& log, std::uint64_t completed_tick,
        const sim::PartitionExecutor& executor);

    // Test seam: changes only private storage order in every layer.
    void scramble_storage_for_testing();

private:
    explicit GameSession(sim::galactic::GalacticSession galaxy);
    struct StepContext;
    // WGP-89 / GCMP-04: executes a journaled InvasionAccept from the agreed session state, revalidating the
    // retained result selection. Called only from process_session_commands.
    [[nodiscard]] core::Result<void> execute_invasion_accept(sim::galactic::SeatId, sim::EntityId conflict, bool& summary_closed);
    [[nodiscard]] core::Result<void> process_session_commands(StepContext&, const sim::PartitionExecutor&);
    // submit()'s checks before the queue. A paused-frame call-in runs through run_paused_battle_command.
    [[nodiscard]] core::Result<void> admit_command(const sim::galactic::GameCommand&) const;
    [[nodiscard]] core::Result<bool> run_paused_battle_command(const sim::galactic::GameCommand&);
    [[nodiscard]] core::Result<void> step_child(StepContext&, const sim::PartitionExecutor&);
    [[nodiscard]] core::Result<void> reconcile_child_return(StepContext&, const sim::PartitionExecutor&);
    [[nodiscard]] core::Result<void> step_galaxy(StepContext&, const sim::PartitionExecutor&);
    [[nodiscard]] core::Result<void> apply_pending_returns(StepContext&, const sim::PartitionExecutor&);
    [[nodiscard]] core::Result<GameTick> finish_step(StepContext&);
    [[nodiscard]] core::Result<void> check_replay_rules(const sim::galactic::GalacticReplay&, std::uint64_t) const;
    class Impl;
    std::unique_ptr<Impl> impl_;
    [[nodiscard]] core::Result<void> select_pending_battle(bool tactical, const sim::PartitionExecutor& executor, ForecastTicket ticket = {});
    // DEV-43 (#9634): executes an admitted PendingBattleRetreat. Called only from process_session_commands.
    [[nodiscard]] core::Result<void> execute_pending_retreat(sim::galactic::SeatId, const sim::PartitionExecutor&);
};

} // namespace eawr::campaign
