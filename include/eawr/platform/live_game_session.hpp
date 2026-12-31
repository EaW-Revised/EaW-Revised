#pragma once

#include "eawr/core/diagnostic.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/core/result.hpp"
#include "eawr/mods/save_description.hpp"
#include "eawr/sim/galactic/commands.hpp"
#include "eawr/sim/galactic/replay.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include "eawr/sim/galactic/hero_return.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/sim/galactic/story_goals.hpp"
#include "eawr/sim/state_hash.hpp"
#include "eawr/campaign/campaign_switch.hpp"
#include "eawr/campaign/particle_attach.hpp"
#include "eawr/campaign/conflict.hpp"
#include "eawr/campaign/invasion_offer.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/campaign/story_notices.hpp"
#include "eawr/platform/live_story_feed.hpp"
#include "eawr/platform/tactical_feed.hpp"
#include "eawr/platform/campaign_tactical_view.hpp"
#include "eawr/platform/campaign_loading_view.hpp"
#include "eawr/platform/campaign_end_view.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <functional>
#include <memory>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::campaign { class CampaignRoot; struct PreparationAhead; }
namespace eawr::vfs { class Vfs; }

// ADR-019: presentation consumes values and immutable snapshots, never the owning session.
namespace eawr::checkpoint { struct RecoveredCheckpoint; }

namespace eawr::platform {
// Register the production AI-lane executor policy for live sessions.
void configure_galactic_ai_lane_executor();

struct CampaignServiceConfiguration;
struct PreparedCampaignBattle;
struct PreparedLiveAgreement;
struct AgreedCampaignAccess;
class PreparedLiveRestore;

// #3035: the authored campaign a save belongs to, stored in unhashed checkpoint section 0x8002
// so a front end can prepare that campaign before restoring. Names come from the data, never a
// fixed faction or campaign list.
struct LiveSaveCampaign {
    std::string campaign;     // authored campaign entry
    std::string campaign_set; // its Campaign_Set
    std::string faction;      // the saving seat's playable faction
    std::string difficulty;
    std::uint32_t seat{};     // the saving seat
    bool multiplayer{};
    std::optional<campaign::CampaignCustomOptions> custom{};
    std::vector<std::pair<sim::galactic::PlayerId, std::string>> player_names{};
    bool this_pc_only{};      // #8876: one player's save of a match that ended; the other players did not agree to it
    friend bool operator==(const LiveSaveCampaign&, const LiveSaveCampaign&) = default;
};
struct LiveSaveCampaignSource {
    std::string campaign, campaign_set, difficulty;
    bool multiplayer{};
    struct Faction { sim::galactic::PlayerId player{}; std::string name; std::string display_name{}; };
    std::vector<Faction> factions; // each save resolves its seat's player here
    std::optional<campaign::CampaignCustomOptions> custom{};
};
// #9796: who held a logical seat (the lobby display name); written with every save of a multiplayer game as a side record.
struct LiveSaveSeating {
    sim::galactic::SeatId seat{};
    std::string name;
};
// #8828 D: a multiplayer battle prompt requests the reserved pre-battle autosave only when no agreed save of any kind was
// committed in the last 20 minutes of play, counted in agreed session ticks (never a clock). 0 saves before every prompt.
inline constexpr std::uint64_t default_prebattle_autosave_gap_ticks = 20ULL * 60ULL * sim::galactic::galactic_frames_per_second;

struct LiveSaveOptions {
    // UTF-8 filesystem directory, decoded by the save repository.
    std::string directory;
    // The pre-battle autosave window above, in agreed session ticks; one value for the whole room.
    std::uint64_t prebattle_autosave_gap_ticks{default_prebattle_autosave_gap_ticks};
    // Snapshot of the mounted chain, copied at session creation.
    mods::ModDescription mounted_mods;
    // Optional thread-safe snapshot of the mounted metadata as background discovery
    // settles. Must perform no I/O or waiting; each operation copies its result once.
    std::function<mods::ModDescription()> mounted_mods_snapshot;
    // Filled from a prepared authored campaign when absent; synthetic galaxies save without one.
    std::optional<LiveSaveCampaignSource> campaign;
    // Multiplayer games only: the seat table's players by name; empty writes no record.
    std::vector<LiveSaveSeating> seating;
};
struct LiveSaveRequest {
    sim::galactic::SeatId seat{};
    std::string name;
    bool overwrite{}, quick{}, autosave{}, prebattle{};
    std::vector<std::uint8_t> presentation_hints;
    std::uint32_t attempts{}; // automatic retries after a save barrier overlapped a timing or roster transition
};
enum class LiveSavePhase { requested, rejected, captured, completed, failed };
struct LiveSaveMenuFacts { bool pending_battle{}, tactical{}; };
struct LiveSaveOutcome {
    std::uint64_t token{}, completed_tick{};
    std::string name;
    LiveSavePhase phase{LiveSavePhase::requested};
    std::optional<core::Diagnostic> diagnostic;
    // #8807: written from this peer's last agreed state after the match ended; the other players did not agree to it, and
    // the file says so (LiveSaveCampaign::this_pc_only). It resumes through a multiplayer room like any other save of the match.
    bool local_continuation{};
    bool published_off_capture_thread{};
};
struct LiveSaveSlot {
    std::string name;
    // Repository facts, separate from localized labels and checkpoint ticks.
    std::string description;
    std::optional<std::int64_t> last_write_seconds;
    std::uint64_t completed_tick{}, galactic_frame{}, bytes{};
    bool child{};
    std::optional<LiveSaveCampaign> campaign; // absent: the save cannot start its own campaign
    bool skirmish{}; // #3989: a skirmish battle save (one battle and its script host, no galaxy)
    // DC-4 #8372 / DC-3 #8377: the save carries the battle-debug or the GC debug-console section; DC-7 #8374: or it is a
    // multiplayer game whose host allowed cheats, used or not.
    bool cheated{};
    std::optional<core::Diagnostic> diagnostic;
    bool space_fleet_grouping{};
    sim::galactic::AutoResolveSelection auto_resolve_selection{};
    std::uint64_t seed{}; // #10153: the header's setup seed; a load from the menu prepares the campaign with it
};
// Session-free: one slot's repository facts and campaign identity, without a restore.
[[nodiscard]] core::Result<LiveSaveSlot> read_save_slot(std::string_view directory, std::string_view name);
// Bounded reads for disk workers. Distribute the stored representation and hash those same bytes.
[[nodiscard]] core::Result<std::vector<std::uint8_t>> read_saved_game_file(std::string_view directory, std::string_view name);
// Canonical checkpoint bytes for local consumers.
[[nodiscard]] core::Result<std::vector<std::uint8_t>> read_saved_game_bytes(std::string_view directory, std::string_view name);

// Validated private owner; no startup pass or live thread runs while loading.
class PreparedLiveRestore final {
public:
    ~PreparedLiveRestore();
    [[nodiscard]] const sim::galactic::GalacticSetup& layout() const noexcept;
    [[nodiscard]] std::uint64_t completed_tick() const noexcept;
    [[nodiscard]] const std::vector<std::uint8_t>& presentation_hints() const noexcept;
    // Restored state digest after the player-load prologue: equal for every route into one save.
    [[nodiscard]] const std::string& state_sha256() const noexcept;
private:
    friend class LiveGameSession;
    class Impl;
    explicit PreparedLiveRestore(std::unique_ptr<Impl>) noexcept;
    std::unique_ptr<Impl> impl_;
};

// Called on the thread that runs the preparation (for the presentation: the loader thread that calls create, before it returns)
// at points of a campaign preparation where the presentation may start work of its own
// (presentation only: nothing here is saved, hashed or read by the simulation). The callee must return quickly.
class CampaignPrepareObserver {
public:
    virtual ~CampaignPrepareObserver() = default;
    // The space entry stage (unit tables and models: the stage that reads the most) has finished and its readers are idle;
    // the serial stages that follow take tens of seconds on a large campaign.
    virtual void space_entry_joined() noexcept = 0;
};

// WGS-03/68, ADR-019: opaque initialized campaign owner for presentation startup.
// The plan/layout and snapshot are read-only values; transfer starts its live thread.
class PreparedLiveCampaign final {
public:
    // Native GC AI installation is opt-in until its compute budget is met.
    // Off skips native AI preparation too; loading native AI state requires opt-in.
    [[nodiscard]] static core::Result<std::unique_ptr<PreparedLiveCampaign>> create(
        std::shared_ptr<const vfs::Vfs>, const data::Catalog&, const data::galactic::GalacticData&,
        const units::GalacticTypeTable&, std::string_view campaign,
        campaign::CampaignSetupOptions, std::string_view difficulty, bool install_native_ai = false,
        std::array<std::uint64_t, 6> ai_service_periods = {300, 1, 3, 3, 300, 1}, bool observe_native_ai = false,
        CampaignPrepareObserver* observer = nullptr,
        // Set for a preparation ahead of Start: it keeps its own model store and can be cancelled (space_entry.hpp).
        const campaign::PreparationAhead* ahead = nullptr);
    // Initialize an already agreed multiplayer plan, including native AI, before its tick-zero hash.
    [[nodiscard]] static core::Result<std::unique_ptr<PreparedLiveCampaign>> from_plan(
        std::shared_ptr<const vfs::Vfs>, const data::Catalog&, const data::galactic::GalacticData&,
        const units::GalacticTypeTable&, campaign::CampaignSetupPlan, std::string_view difficulty,
        bool install_native_ai = true,
        std::array<std::uint64_t, 6> ai_service_periods = {300, 1, 3, 3, 300, 1}, bool observe_native_ai = false,
        std::span<const std::uint8_t> exact_checkpoint = {},
        std::array<std::uint8_t, 32> checkpoint_mod_list = {}, CampaignPrepareObserver* observer = nullptr,
        // With an exact checkpoint: convert it first (checkpoint::recover_checkpoint_history), store the converted file
        // here and restore from the converted bytes, as every peer will.
        checkpoint::RecoveredCheckpoint* recovered = nullptr);
    [[nodiscard]] std::shared_ptr<const CampaignServiceConfiguration> services() const noexcept;
    ~PreparedLiveCampaign();
    [[nodiscard]] const campaign::CampaignSetupPlan& plan() const noexcept;
    [[nodiscard]] const sim::galactic::GalacticSetup& layout() const noexcept;
    // The prepared session's state digest, for comparing two preparations of one campaign.
    [[nodiscard]] std::string state_sha256() const;
    [[nodiscard]] std::shared_ptr<const sim::galactic::GalacticSnapshot> snapshot() const;
    [[nodiscard]] std::shared_ptr<const sim::galactic::GalacticSnapshot> snapshot(sim::galactic::SeatId) const;
    // Apply the handoff's queued tech to every player before the live thread starts; discard this owner on failure.
    [[nodiscard]] core::Result<void> apply_handoff_starting_tech(std::int64_t level);
    // Confirmed startup fact from the prepared owner, before its live thread starts.
    [[nodiscard]] bool native_ai_installed() const noexcept;
    // The AI players the runtime actually selected (player and authored AI player type).
    struct NativeAiPlayer { sim::galactic::PlayerId player{}; std::string player_type; };
    [[nodiscard]] const std::vector<NativeAiPlayer>& native_ai_players() const noexcept;
    // What the native AI load went on without (skipped plan files, unknown names), one line each.
    [[nodiscard]] const std::vector<std::string>& native_ai_diagnostics() const noexcept;
    // Only with observe_native_ai (which also turns the engine's refusal counters on): a reader of the native AI's goals, one line
    // per AI player, valid after this campaign moves into a LiveGameSession. Call it only while the session is between ticks
    // (driven pacing, after wait_for). Census mode returns listed retained bytes,
    // including when native AI is off. Otherwise empty without native AI.
    // Never saved, hashed or read by a decision.
    [[nodiscard]] std::function<std::vector<std::string>()> native_ai_goal_reader() const;
private:
    friend class LiveGameSession;
    friend struct AgreedCampaignAccess;
    class Impl;
    // from_plan's whole preparation. With `services_only` it stops once the services exist, hands them over and returns
    // no campaign (#10153: services for another seed inside a running campaign).
    [[nodiscard]] static core::Result<std::unique_ptr<PreparedLiveCampaign>> prepare_campaign(
        std::shared_ptr<const vfs::Vfs>, const data::Catalog&, const data::galactic::GalacticData&,
        const units::GalacticTypeTable&, campaign::CampaignSetupPlan, std::string_view difficulty, bool install_native_ai,
        std::array<std::uint64_t, 6> ai_service_periods, bool observe_native_ai,
        std::span<const std::uint8_t> exact_checkpoint, std::array<std::uint8_t, 32> checkpoint_mod_list,
        CampaignPrepareObserver* observer, checkpoint::RecoveredCheckpoint* recovered,
        std::shared_ptr<const CampaignServiceConfiguration>* services_only, const campaign::PreparationAhead* ahead);
    explicit PreparedLiveCampaign(std::unique_ptr<Impl>) noexcept;
    std::unique_ptr<Impl> impl_;
};

struct LiveGameOrder {
    sim::galactic::SeatId seat{};
    sim::galactic::CommandPayload payload;
    // Without a tick, stamp on the simulation thread at its next command boundary.
    // Future orders claim their seat's sequence only when due.
    std::optional<std::uint64_t> tick;
    campaign::ForecastTicket forecast{};
};

// #9031: an Options speed step (0..4, larger values clamp) as the galactic clock factor: the step's target frames a second
// over the nominal 30, i.e. 1/3, 2/3, 1, 3/2, 2: retail's galactic mode reads the same five-entry lookup (10, 20, 30, 45, 60)
// by its strategic index 0..4 (walk WGM-119). Larger steps clamp here; set_galactic_speed_step ignores them, as retail leaves an
// out-of-range setting unchanged.
[[nodiscard]] sim::math::Fixed galactic_speed_step_factor(std::uint32_t step);

// #9031: the Options speed step a game applies when it starts, or nullopt for none. A game that is restored from a save or
// resumed from a saved room (it starts past tick 0) keeps the speed its checkpoint holds. A new multiplayer game applies the
// host's setting only (one agreed order; a guest never sends its own). The default step is what a game starts at, and a
// setting outside 0..4 (also a negative one) leaves the speed unchanged, as retail does (WGM-119).
struct GalacticStartSpeedInput {
    bool interactive{};      // a window with a clock bar (not a capture or headless start)
    bool restored_save{};    // started from a save file (--eawr-galactic-restore, Load Game)
    std::uint64_t start_tick{}; // the session's tick when it started: nonzero for a resumed saved room
    bool multiplayer{}, host{};
    std::int64_t saved_step{}; // the setting, as stored
};
[[nodiscard]] std::optional<std::uint32_t> galactic_start_speed_step(const GalacticStartSpeedInput& input) noexcept;

// #9031: the step a running galactic game moves to when Options commits the galactic speed (Accept or Apply), or nullopt for
// no order: an unchanged step sends nothing (a second Accept with no change, or Accept after Apply), and a step outside 0..4
// leaves the speed unchanged, as retail does (WGM-119). The viewer submits galactic_speed_step_factor(step) once.
[[nodiscard]] std::optional<std::uint32_t> galactic_options_speed_step(std::int64_t before, std::int64_t after) noexcept;

// GCMP-03 (#4359): the lockstep seam (include/eawr/platform/live_game_lockstep.hpp). It names engine-owned session types,
// so presentation code never includes that header; here it is only an opaque handle (ADR-019, UI-07).
class LiveGameStepDriver;

// Presentation publications contain confirmed values only. Solver/application
// services and their owning-session headers stay inside the platform producer.
struct LiveAutoResolveRecordEntry {
    std::string original_type;
    std::uint32_t owner{};
};
struct LiveAutoResolveOutcome {
    std::uint64_t planet{};
    std::uint32_t invader{}, defender{};
    bool land{};
    campaign::BattleResult result;
    std::vector<LiveAutoResolveRecordEntry> record;
    // WAR-43a: space specials cleared with the loser's destroyed base: results-screen losses, not battle history.
    std::vector<LiveAutoResolveRecordEntry> structure_losses;
};
// WGS-P01: value-only adapters for an optional presentation-hint snapshot.
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_auto_summary_hint(
    const LiveAutoResolveOutcome& summary, std::string planet_type);
[[nodiscard]] core::Result<std::shared_ptr<const LiveAutoResolveOutcome>> decode_auto_summary_hint(
    const std::vector<std::uint8_t>& bytes);
struct LiveAutoResolveProgress {
    std::uint64_t conflict{};
    double elapsed_seconds{}, display_seconds{};
    struct Combatant {
        std::uint32_t owner{};
        std::string original_type, current_type;
    };
    std::array<Combatant, 2> combatants;
    struct SideRoster {
        std::uint32_t owner{};
        std::optional<Combatant> current, escort;
        std::vector<Combatant> queue;
    };
    std::optional<std::array<SideRoster, 2>> roster;
    bool initiated{}, withdraw_admitted{};
    std::uint32_t retreating_player{};
};
struct LiveBattleChoiceResponse {
    std::uint64_t conflict{}, revision{};
    sim::SeatId seat{};
    std::string refusal;
    std::string refusal_key{};
};

// D11-D13 (owner 11-23, legacy #8082): the open join choice of the active battle. Every human seat whose faction is not in
// the battle chooses a side before it starts; `pending` lists the seats that have not chosen (empty once everything is
// decided). The deadline is the agreed session tick at which they all join `first_player`, the player team. Presentation
// data only: the dialog and its countdown read it, the choice goes out as a session command.
struct LiveBattleJoin {
    sim::EntityId conflict{};
    sim::tactical::PlayerId first_player{}, second_player{};
    std::uint64_t started_tick{}, deadline_tick{};
    bool resolved{};
    std::vector<sim::galactic::SeatId> pending{};
    // #8449: the all-peers-ready gate. `unready` lists the active human seats whose viewer has not reported its battle scene
    // loaded; both are empty/true once the gate is decided or when the room has none.
    bool ready_resolved{true};
    std::vector<sim::galactic::SeatId> unready{};
};

// WST-121: a story battle's speech queue and the battle it belongs to.
struct LiveBattleStorySpeech {
    sim::EntityId conflict{};
    sim::galactic::story::SpeechQueue queue;
    // WST-37: the HUD controls the battle plot's STORY_CLICK_GUI events name (upper-cased, sorted), and their revision.
    std::vector<std::string> click_listeners;
    std::uint64_t click_revision{};
    friend bool operator==(const LiveBattleStorySpeech&, const LiveBattleStorySpeech&) = default;
};

// How many levels of the galaxy's pause counter a story took with PAUSE_GALACTIC (WST-49). The counter does not say who took a
// level, so this follows it step by step from what each step already publishes. A level that goes away was the player's or a
// menu's while there is one, and a story's only after that; a battle's own level is neither. A story's press of the pause
// control counts as the player's pause. It is a local presentation fact, never saved, hashed or read by the simulation; a new or
// loaded game starts at none, so a pause it cannot place counts as the player's.
class LiveStoryPause final {
public:
    // After one step: the counter, whether a battle, its prompt or its summary holds a level, and the step's story rewards in order.
    void step(std::uint32_t depth, bool battle_hold, std::span<const sim::galactic::story::Triggered> rewards);
    [[nodiscard]] std::uint32_t levels() const noexcept { return static_cast<std::uint32_t>(levels_); }

private:
    std::int64_t levels_{};
};

struct LiveGameFrame {
    std::shared_ptr<const sim::galactic::GalacticSnapshot> previous;
    std::shared_ptr<const sim::galactic::GalacticSnapshot> latest;
    std::chrono::steady_clock::time_point latest_published{};
    // Session time advances while the galaxy's own frame is frozen in battle.
    std::uint64_t session_tick{};
    std::shared_ptr<const campaign::ConflictRecord> conflict;
    std::shared_ptr<const sim::tactical::TacticalSnapshot> battle;
    std::optional<campaign::BattleResult> result;
    std::weak_ptr<const void> battle_lifetime;
    std::shared_ptr<const campaign::PendingConflictView> pending_conflict{};
    std::shared_ptr<const LiveAutoResolveProgress> auto_resolve_progress{};
    std::shared_ptr<const LiveAutoResolveProgress> auto_resolve_observer_progress{};
    std::shared_ptr<const LiveAutoResolveOutcome> auto_resolve_outcome{};
    std::vector<LiveBattleChoiceResponse> battle_choice_responses{};
    std::shared_ptr<const PreparedCampaignBattle> battle_presentation{};
    bool tactical_available{};
    std::string tactical_refusal{};
    std::shared_ptr<const campaign::ConflictRecord> result_conflict{};
    std::string tactical_refusal_code{};
    std::shared_ptr<const campaign::ObservedInvasionOffer> invasion_offer;
    sim::galactic::AutoResolveSelection auto_resolve_selection{};
    std::optional<CampaignRetreatPolicy> retreat_policy{};
    std::shared_ptr<const std::vector<campaign::GameStoryNotice>> story_notices{}; // immutable observer publication
    std::shared_ptr<const CampaignEndView> campaign_end{};
    sim::EntityId summary_hold{};
    sim::EntityId summary_closed{};
    sim::galactic::SeatId summary_closed_seat{};
    std::shared_ptr<const std::vector<sim::galactic::HeroReturnView>> hero_returns{};
    // LOAD_CAMPAIGN (WST-95): the switch a plot asked for, as authored, from the tick that recorded it until the host settles
    // it. The host resolves it and starts the named campaign, or refuses it and calls settle_campaign_switch().
    std::shared_ptr<const campaign::CampaignSwitchRequest> campaign_switch{};
    // Last members: some publication sites build a frame by position. The open join choice of `conflict` (D11).
    std::shared_ptr<const LiveBattleJoin> battle_join{};
    std::uint32_t story_pause_levels{}; // of `latest`'s pause counter (LiveStoryPause)
};
[[nodiscard]] std::optional<CampaignTacticalView> campaign_tactical_view_for_observer(
    const LiveGameFrame&, sim::galactic::SeatId);
// Recheck the immutable publication when a delayed dialog callback fires.
// The ordinary session command boundary remains the final authority.
// A forecast panel must pass the ticket it drew. Omitting it makes a legacy ticketless order.
[[nodiscard]] std::optional<LiveGameOrder> battle_choice_order(const LiveGameFrame&,
    sim::galactic::SeatId, sim::EntityId conflict, bool tactical, campaign::ForecastTicket shown = {});
// Blocking helper for unattended drivers only. Throws on timeout.
[[nodiscard]] campaign::ForecastTicket wait_for_battle_forecast(const LiveGameFrame&);

// DEV-43 (#9634): the command that withdraws the seat's side from the open Fight / Auto-Resolve prompt (PendingBattleRetreat, session
// opcode 22). nullopt unless the prompt's own view offers it to that seat; `frame.pending_conflict->retreat.refusal` is the reason
// to show on a disabled button, `retreat.source` the enemy unit that blocks it. The session command boundary stays the authority.
[[nodiscard]] std::optional<LiveGameOrder> pending_battle_retreat_order(const LiveGameFrame&, sim::galactic::SeatId,
    sim::EntityId conflict);

// D11 (legacy #8082): the command that joins `first` (the player team) or the other side for a seat whose join is open;
// nullopt for any other seat or once the join is decided. The session command boundary stays the final authority.
[[nodiscard]] std::optional<LiveGameOrder> battle_join_order(const LiveGameFrame&, sim::galactic::SeatId,
    sim::EntityId conflict, bool first);
// The same, for any choice: a side, or `stay_out` (the seat keeps the galaxy and has no battle player).
[[nodiscard]] std::optional<LiveGameOrder> battle_join_order(const LiveGameFrame&, sim::galactic::SeatId,
    sim::EntityId conflict, sim::galactic::BattleJoinSide side);

// #8449: the command that reports the issuing seat's battle scene loaded (the all-peers-ready gate); nullopt when the
// battle has no open gate, or when the seat has already reported or has no row. The session boundary stays the authority.
[[nodiscard]] std::optional<LiveGameOrder> battle_ready_order(const LiveGameFrame&, sim::galactic::SeatId, sim::EntityId conflict);

// #8821: whether the join choice of the active battle is still open. While it is, no seat (fighters included) enters or
// loads the battle: everyone does so together on the agreed resolve tick. False when no battle is active, when no seat had
// a side to choose (no join was opened) and once the join is decided.
[[nodiscard]] bool battle_join_open(const LiveGameFrame&) noexcept;

// WGM-176: only a published owner deadline may inject the zero resolve preference.
[[nodiscard]] std::optional<LiveGameOrder> pending_battle_timeout_order(const LiveGameFrame&,
    sim::galactic::SeatId);
[[nodiscard]] std::optional<LiveGameOrder> auto_resolve_withdraw_order(const LiveGameFrame&,
    sim::galactic::SeatId, sim::EntityId conflict);
[[nodiscard]] std::shared_ptr<const LiveAutoResolveProgress> auto_resolve_progress_for_observer(
    const LiveGameFrame&, sim::galactic::SeatId);

// What a healthy session is idle for. The pacer never steps a paused galaxy on its own: a pending conflict
// choice, a battle summary or a player pause needs a seat's command. A headless driver without a
// presentation must answer it, or report it by name instead of timing out on a tick that cannot publish.
struct LiveAwaitedInput {
    enum class Kind { battle_summary, conflict_choice, conflict_announcement, galaxy_paused };
    Kind kind{Kind::galaxy_paused};
    sim::EntityId conflict{};
    sim::galactic::PlanetId planet{};
    // A pending conflict's arbitration: its route, whether Resolve is barred and whether a camera zoom is awaited.
    std::string detail{};
    // "awaiting_input kind=conflict_choice conflict=N planet=P"
    [[nodiscard]] std::string describe() const;
};
// Empty while the galaxy runs, and while an auto-resolve in progress steps the paused galaxy itself.
[[nodiscard]] std::optional<LiveAwaitedInput> awaited_input(const LiveGameFrame&);

// Presentation-only retained event cursor. Prior ownership is captured at the
// event boundary, so consumers never infer losses by polling galaxy internals.
struct LiveGalacticEvent {
    std::uint64_t cursor{};
    sim::galactic::GalacticEvent event;
    std::optional<sim::galactic::PlayerId> previous_owner;
    struct PendingAlert {
        sim::galactic::PlayerId invader{}, defender{};
        bool land{};
    };
    std::optional<PendingAlert> pending_alert{};
    bool new_owner_playable{}; // WGM-194: committed existing player fact, not a faction guess
    // SND-68/WGEP-130: qualified local tech-setter request. For these rows
    // `event` is unused; the recipient is retained independently of snapshots.
    std::optional<sim::galactic::PlayerId> construction_options_player{};
    std::optional<sim::galactic::GalacticFeedbackNotice> feedback{};
    std::optional<sim::galactic::PlayerId> land_invader{}; // WGP-206: on the planet_combat_begin of a land invasion
};
struct LiveGalacticEvents {
    std::uint64_t through{};
    bool incomplete{}; // reader fell behind the bounded retention window
    std::vector<LiveGalacticEvent> events;
};

// WGUI-114: transient per-player wall clock; never checkpointed or hashed.
class GalacticApproachThrottle final {
public:
    [[nodiscard]] bool admit(sim::galactic::PlayerId player, std::uint64_t now_ms) {
        if (!player) return false;
        const auto at = last_.find(player);
        const auto last = at == last_.end() ? 0 : at->second;
        if (now_ms < last || now_ms - last < 5000) return false;
        last_[player] = now_ms;
        return true;
    }
private:
    std::map<sim::galactic::PlayerId, std::uint64_t> last_;
};

// The live pacer's wall-clock schedule (ADR-013: speed changes only the pacing). Step n after a
// rebase is due at start + n * interval, so wake-up latency and tick cost do not add to every
// period and a 4x setting really runs four times as many ticks per real second as long as the
// ticks fit the interval. A pacer that falls too far behind drops the missed time instead of
// spiralling. Pure arithmetic over caller-supplied time points; no clock is read here.
class LivePaceSchedule final {
public:
    using Clock = std::chrono::steady_clock;

    // Starts a fresh interval: the next step is due one interval after `now`.
    void rebase(const Clock::time_point now, const std::chrono::nanoseconds interval) noexcept {
        start_ = now;
        interval_ = interval;
        steps_ = 0;
    }
    [[nodiscard]] std::chrono::nanoseconds interval() const noexcept { return interval_; }
    [[nodiscard]] Clock::time_point next_due() const noexcept {
        return start_ + interval_ * static_cast<std::int64_t>(steps_ + 1U);
    }
    // One step ran (paced or forced by input); the next due time moves one interval on.
    void stepped() noexcept { ++steps_; }
    // Steps due at `now` and not yet run (1 when only the next one is due).
    [[nodiscard]] std::uint64_t behind(const Clock::time_point now) const noexcept {
        if (now < next_due()) return 0U;
        const auto due = static_cast<std::uint64_t>((now - start_) / interval_);
        return due > steps_ ? due - steps_ : 0U;
    }
    // When more than `max_catch_up` steps are due at once, forget the missed time (the next step is
    // due now). Returns whether it did.
    bool drop_backlog(const Clock::time_point now, const std::uint64_t max_catch_up) noexcept {
        if (behind(now) <= max_catch_up) return false;
        start_ = now - interval_;
        steps_ = 0;
        return true;
    }
private:
    Clock::time_point start_{};
    std::chrono::nanoseconds interval_{std::chrono::nanoseconds(1)};
    std::uint64_t steps_{};
};

struct LiveParticleAttaches {
    std::uint64_t through{};
    std::vector<std::pair<std::uint64_t, campaign::GameParticleAttach>> rows; // cursor, attachment
};

class LiveGameSession final {
public:
    enum class Pacing { real_time, driven };
    struct Options {
        std::size_t workers{1};
        Pacing pacing{Pacing::real_time};
        // Presentation failure diagnostic only; an admitted player's pause has no timeout.
        std::chrono::milliseconds readiness_timeout{std::chrono::minutes(5)};
        // Called on the simulation thread before a step; stamped commands keep their keys.
        // Captures must outlive stop(). Exceptions fail only this live session.
        // With step_driver this runs under the session state mutex: callbacks must not acquire that mutex
        // or Feed locks (including through live-session accessors).
        std::function<std::vector<sim::galactic::GameCommand>(std::uint64_t)> command_source{};
        // Called on the simulation thread with the diagnostics a completed step published (script faults, load
        // notes), under the session state mutex like command_source: it must not call back into the session.
        // Headless reports use it; presentation does not.
        std::function<void(std::span<const core::Diagnostic>)> tick_diagnostics{};
        // Opt-in publication timing lines; may be called concurrently from session and presentation threads.
        std::function<void(std::string_view)> publication_timing_log{};
        // The mounted game data. When set (a prepared campaign fills it in), the script faults of a step are counted in the
        // degradation ledger under the layer their script comes from; unset, they are counted as "unknown". Observation only.
        std::shared_ptr<const vfs::Vfs> fault_files{};
        // Startup notes run synchronously at root start; new runtime notes drain
        // once from frame() on the presentation caller, outside session locks.
        std::function<void(std::span<const core::LoadNote>)> load_note_sink{};
        // Deterministic conflict-service inputs, until the fleet entry service is wired.
        struct Entry {
            std::uint64_t tick{};
            campaign::ConflictRecord conflict;
            sim::tactical::TacticalContent content;
            campaign::ScriptRequirement script_requirement{campaign::ScriptRequirement::required};
        };
        std::vector<Entry> entries{};
        // AB-45: solo campaigns only, the players whose autofire preference is off (GameSession::set_manual_ability_players).
        // Empty keeps the session's own list: a multiplayer session already holds the agreed one.
        std::vector<sim::galactic::PlayerId> manual_ability_players{};
        // Opaque engine-owned startup services. Presentation cannot access the owning
        // campaign session; configuration refusal starts no simulation thread.
        std::shared_ptr<const CampaignServiceConfiguration> services{};
        LiveSaveOptions saves{};
        bool await_presentation{};
        // WST-73: the host plays the story's full-screen movies (START_MOVIE) and the story hears of each end when the host
        // finishes it (the recorded StoryMovieDone). No step runs while one plays, as in the original, unless another movie's
        // end started it: the galaxy runs on behind that one. Off, a movie holds nothing and ends in the next step.
        bool story_movies{};
        // Opt-in recorded solo modal policy; headless captures omit it.
        sim::galactic::SeatId interactive_seat{};
        // Real-time pacing: ticks that may be overdue before the pacer drops the missed wall time
        // (the tactical pacer's LiveSession::Options::max_catch_up, same value).
        std::uint64_t max_catch_up{5};
        // Lockstep multiplayer (GCMP-03). Pacing::real_time follows the agreed galaxy clock (a pause runs at 1x so the
        // resume can still be agreed); Pacing::driven follows advance_to(). Not combinable with `entries`, restored
        // input or pre-stamped commands, and a child battle ends the session with an error until GCMP-05 (#4361).
        std::shared_ptr<LiveGameStepDriver> step_driver{};
        // #8432: whether each ordinary galactic tick encodes and hashes its state (sim::StateHashPolicy). on_demand is for solo
        // real-time play that compares no tick hash: it saves the section encode, the scripts' sync digest and the frame-end
        // composition on every tick. A step_driver (lockstep, co-op) overrides it to always, as do battle ticks inside the
        // session. tick_hashes() then holds an empty entry per skipped tick and the last one filled from the final state.
        sim::StateHashPolicy state_hash_policy{sim::StateHashPolicy::always};
        // How many of the newest ticks tick_hashes() keeps (0: every tick since the start, which grows with the session; a run
        // that compares whole histories needs that). Local diagnostics: neither the state, the replay nor the desync check
        // reads them.
        std::size_t tick_hash_history{};
    };
    // The newest tick_cost_history parent steps are kept for the performance overlay.
    static constexpr std::size_t tick_cost_history = 4096;

    [[nodiscard]] static core::Result<std::unique_ptr<LiveGameSession>> start(
        const sim::galactic::GalacticSetup& setup, Options options);
    // Retain the exact agreed tick-zero owner. No setup or service configuration is rerun.
    [[nodiscard]] static core::Result<std::unique_ptr<LiveGameSession>> start(
        std::shared_ptr<PreparedLiveAgreement>, Options options);
    // WGS-03/68: retain the complete initialized root and its existing game.
    // This transfer creates no second GameSession and does not rerun startup.
    [[nodiscard]] static core::Result<std::unique_ptr<LiveGameSession>> start(
        campaign::CampaignRoot root, Options options);
    [[nodiscard]] static core::Result<std::unique_ptr<LiveGameSession>> start(
        std::unique_ptr<PreparedLiveCampaign>, Options options);
    [[nodiscard]] static core::Result<std::unique_ptr<LiveGameSession>> start(
        std::unique_ptr<PreparedLiveRestore>, Options options);
    // ADR-013 / WGM-U02: speed is only a wall-clock factor over 30 logical frames/s.
    // Integer nanoseconds, clamped to at least one; no simulation state reads the clock.
    [[nodiscard]] static std::chrono::nanoseconds tick_interval(sim::math::Fixed speed) noexcept;

    ~LiveGameSession();
    LiveGameSession(const LiveGameSession&) = delete;
    LiveGameSession& operator=(const LiveGameSession&) = delete;

    // Thread-safe input. Refusals are returned by rejected_orders(). Untimed input and
    // commands for the current tick drive one step even when the galaxy is paused.
    // Future input waits for its tick; paused sessions never generate empty ticks to reach it.
    void submit(LiveGameOrder order);
    // Orders that must reach the simulation in the same command boundary and in this order (one lock, one inbox append).
    void submit_batch(std::vector<LiveGameOrder> orders);
    void submit(sim::galactic::GameCommand command);
    // #9031: the shared galactic speed from an Options step (0..4, retail MNU-15; default 2 = 1x). The same SetSpeed order
    // as the clock bar, so SP and MP use one path: in MP it is agreed and applied on every peer at the same tick by the
    // human_wire policy (any active human seat, last order wins: retail has no host check, TP-MP06; the sim refuses more
    // than 2x with several humans and the clock limiter budget applies).
    // A step above 4 is ignored (retail leaves the setting unchanged, WGM-119).
    void set_galactic_speed_step(sim::galactic::SeatId seat, std::uint32_t step);
    // Admission/capture runs on the simulation thread; file completion is separate.
    [[nodiscard]] std::uint64_t request_save(LiveSaveRequest);
    // #8807: give up a save that is still waiting for its barrier (a multiplayer peer is not answering). The outcome becomes
    // failed; a barrier that still runs later saves nothing for this token. False when the token is not waiting.
    bool cancel_save(std::uint64_t token, std::string reason);
    // #8954: the match has a save barrier open (the players capture or compare the save). False without a lockstep driver.
    [[nodiscard]] bool save_barrier_open() const;
    // #8889: after a SeatLeave order for the local seat, whether it has gone out to the other seats (or the match no longer
    // sends). The viewer waits on this, for a short bound, before it stops a network match, so a deliberate leave is a
    // quit and not a lost connection. Only meaningful after that SeatLeave was submitted (a lockstep match answers false
    // until its batch is sealed). True for a session without a lockstep driver.
    [[nodiscard]] bool leave_settled() const;
    [[nodiscard]] std::vector<LiveSaveOutcome> save_outcomes() const;
    [[nodiscard]] bool wait_save(std::uint64_t token, std::chrono::milliseconds timeout) const;
    [[nodiscard]] core::Result<std::vector<LiveSaveSlot>> save_slots() const;
    [[nodiscard]] core::Result<void> delete_save(std::string_view name);
    [[nodiscard]] core::Result<std::unique_ptr<PreparedLiveRestore>> prepare_load(
        std::string_view name, bool player_load = true) const;
    // Driven mode's upper tick target. A paused galaxy still needs a due command to step.
    void advance_to(std::uint64_t tick);
    [[nodiscard]] bool wait_for(std::uint64_t tick, std::chrono::milliseconds timeout) const;
    // A campaign's scripts place its start fleets from their services, not at tick zero. A story script's first service is
    // tick 1; the next comes when more than its ServiceRate has passed (WST-54), so a script with a rate up to 0.2 s (the
    // story library's) has had both by tick 8.
    static constexpr std::uint64_t opening_ticks = 8;
    // Fresh solo real-time start with await_presentation: after staging the initial orders,
    // let the session run up to the opening boundary while the viewer builds the map.
    // It parks there (or at an earlier host request) until presentation_ready().
    void begin_opening();
    // Solo real-time play: waits for that tick, so that the first picture of the galaxy shows the placed fleets. Gives up at
    // once when the session needs its host first (a story movie, a battle, a campaign switch) or cannot run by itself. True
    // when the opening is over.
    [[nodiscard]] bool wait_for_opening(std::chrono::milliseconds limit) const;
    [[nodiscard]] LiveGameFrame frame() const;
    // WAR-115/121: filter roster/type facts at the observer boundary before presentation.
    [[nodiscard]] LiveGameFrame frame(sim::galactic::SeatId observer) const;
    // WGP-162: admitted human participants only; no unrestricted loading facts.
    [[nodiscard]] std::shared_ptr<const CampaignLoadingView> loading(sim::galactic::SeatId) const;
    // LOAD_CAMPAIGN (WST-95): the host has dealt with the published campaign_switch (it refused the target and keeps this
    // session). The session thread drops the pending request at its next turn, which lifts the save refusal. Starting the
    // named campaign needs no call: the host stops this session.
    void settle_campaign_switch();
    // Allocation-free menu polling; terminal save results are copied once.
    [[nodiscard]] LiveSaveMenuFacts save_menu_facts() const;
    [[nodiscard]] std::optional<LiveSaveOutcome> terminal_save_outcome(std::uint64_t token) const;
    [[nodiscard]] LiveGalacticEvents galactic_events_after(std::uint64_t cursor) const;
    [[nodiscard]] LiveGalacticEvents galactic_events_after(std::uint64_t cursor, sim::galactic::SeatId) const;
    // WST-58: the seat's holocron goal requests after `cursor` (0 for all retained).
    [[nodiscard]] LiveStoryPresentations story_presentation_after(std::uint64_t cursor, sim::galactic::SeatId) const;
    // The same for a display that shows the story's screen text (LiveStoryFeed::read).
    [[nodiscard]] LiveStoryPresentations read_story_presentation(const std::shared_ptr<LiveStoryTextWatch>& watch,
        const std::vector<std::uint64_t>& shown, std::uint64_t cursor, sim::galactic::SeatId);
    // WST-73, with Options::story_movies: the full-screen movie the host has to play now, until story_movie_finished() is
    // called with its cursor because it ended, was skipped or cannot be played. The next one follows in the story's order.
    [[nodiscard]] std::optional<LiveStoryMovie> story_movie() const;
    void story_movie_finished(std::uint64_t cursor);
    // True from a movie's end until the step that tells the story has run: the next movie of a chain may still follow, so the host
    // keeps its black screen. Ask before story_movie().
    [[nodiscard]] bool story_movie_settling() const;
    // GOL-21: the script particle attachments after `cursor` (the newest retained ones), in a bounded feed of their own so
    // that a script which attaches to every planet cannot push story requests out of theirs.
    [[nodiscard]] LiveParticleAttaches particle_attaches_after(std::uint64_t cursor) const;
    // #5857: true when a STORY_CLICK_GUI event of the loaded plots lists the component (case-insensitive). The HUD
    // raises a GuiClick only for such a component, so a campaign whose plots name no control sends no click command.
    [[nodiscard]] bool story_listens_for_click(std::string_view component) const;
    // WST-56/68: the extra dialog lines a story event holds as of the last published step (the tokens of Add_Dialog_Text), which
    // the goals of its dialog show. Empty for an event without any.
    [[nodiscard]] std::vector<std::string> story_extra_text(std::string_view subplot, std::string_view event) const;
    // docs/ui/tray-lua-api.md: 0 unless a loaded story script names EawrTray_On_Refresh; otherwise a number that changes
    // when this owner starts or recovers a game. The HUD submits one TrayRefresh per value, once its seat is active.
    [[nodiscard]] std::uint64_t tray_refresh_epoch() const noexcept;
    // WST-108..110: the story's speech lines as of the last published step (null without plots). The presentation plays them in
    // order and submits StorySpeechDone for each one that finishes or cannot start; a changed kill count means stop every speech
    // playing. The same pointer comes back until the lines change.
    [[nodiscard]] std::shared_ptr<const sim::galactic::story::SpeechQueue> story_speech() const;
    // WST-121: the running story battle's own speech queue, played like the galactic one and reported line by line with
    // StoryBattleSpeechDone for its conflict; null without a story battle.
    [[nodiscard]] std::shared_ptr<const LiveBattleStorySpeech> battle_story_speech() const;
    // WST-123: the story land mission waiting for its Begin (the presentation shows its banner and submits StoryLandMissionBegin);
    // null when none waits. The same pointer comes back until it changes.
    [[nodiscard]] std::shared_ptr<const campaign::PendingLandMission> pending_land_mission() const;
    // Returns a conflict-scoped feed. Stale feeds cannot start or command a later child.
    // Readiness belongs to the live pacer; it never enters GameSession's state or replay.
    [[nodiscard]] std::shared_ptr<TacticalFeed> battle_feed(sim::EntityId conflict, sim::galactic::SeatId seat);
    void battle_ready(sim::EntityId conflict);
    // Release the startup barrier after a restore or a fresh solo opening.
    void presentation_ready();
    // Reconcile saved dismissal hints while the startup barrier is still held.
    void reconcile_battle_summary(sim::galactic::SeatId, sim::EntityId acknowledged);
    [[nodiscard]] bool battle_paused(sim::EntityId conflict) const;
    [[nodiscard]] bool battle_is_ready(sim::EntityId conflict) const;
    [[nodiscard]] std::uint64_t completed_tick() const;
    // DC-3 #8377: true once a debug command was applied in this game (the GC top bar shows CHEATS). Cheap and thread-safe.
    [[nodiscard]] bool debug_used() const noexcept;
    // DC-5 #8378: the agreed setup permits debug commands (the lobby flag, or a single local human). Fixed for the game.
    [[nodiscard]] bool debug_permitted() const noexcept;
    // #10793: the highest tech level this galaxy supports (the tech cheat refuses above it).
    [[nodiscard]] std::int64_t supported_tech_level() const noexcept;
    // Wall-clock cost of each parent step after `after` (a session tick), oldest first:
    // `command-source` (the callback, which runs the GC AI) and `session-step`. Never part of a
    // snapshot, hash or replay.
    [[nodiscard]] std::vector<LiveTickCost> tick_costs_after(std::uint64_t after) const;
    // #8058: the diagnostics feed of the simulation thread (tick records, phases, markers); see LiveSession::perf_feed.
    // Off until a reader calls set_enabled(true); set_fine(true) adds the gc_profile per-tick phases.
    [[nodiscard]] core::perf_diag::SimFeed& perf_feed() noexcept;
    [[nodiscard]] std::optional<core::Diagnostic> failure() const;
    [[nodiscard]] std::vector<core::Diagnostic> rejected_orders() const;
    [[nodiscard]] std::size_t worker_count() const noexcept;
    // Lifetime observation for teardown contracts; does not expose mutable state.
    [[nodiscard]] std::weak_ptr<const void> lifetime() const noexcept;
    // Joins the simulation thread, idempotently. Last published snapshots remain readable.
    void stop();
    // stop(), then waits for the AI lane: destroying the session afterwards only joins idle threads and frees memory, so the
    // caller may do it on another thread (the viewer's campaign switch).
    void stop_for_retirement();
    // WGS-82/176/177: outer presentation owner supplies its current admission
    // gates. Copies end facts, then joins and releases solo AI/scripts before
    // publishing. Ordinary multiplayer only retains this local quit intent.
    [[nodiscard]] core::Result<std::shared_ptr<const CampaignEndView>> consume_campaign_result(
        sim::galactic::SeatId observer, bool dialog_active, bool movie_playing);
    // After stop(): every completed tick's hash (empty for a tick that skipped it, state_hash_policy on_demand) and the executed
    // command stream. The last entry, when empty, is filled from the CURRENT state: that is the last tick's hash only once the
    // session is stopped; read while it still runs, it is the hash of the state at the time of the call, not of that entry's tick.
    [[nodiscard]] std::vector<std::string> tick_hashes() const;
    [[nodiscard]] sim::galactic::GalacticReplay record() const;

private:
    class Impl;
    explicit LiveGameSession(std::shared_ptr<Impl> impl) noexcept;
    std::shared_ptr<Impl> impl_;
};

// A caller with no presentation (the headless driver, a profile harness) that drives a Pacing::driven session to `tick`.
// While a conflict that involves the human seat is pending, the paused galaxy publishes nothing until that seat answers,
// and nobody does: the run would wait out its whole timeout for a tick that cannot publish. This answers a ready
// conflict choice once per conflict (fight = false: Resolve, as a player pressing it; a conflict that refuses Resolve (forced
// tactical, a single-button alert, a queued campaign conflict) is answered with Fight, while a refused Fight is not retried as
// Resolve) and gives up on any other wait
// that stops the session tick from moving for `stall_limit`, naming it. The galaxy's own clock decides what is awaited
// (awaited_input); nothing here steps or resumes it. Child battles are played on only for a caller that passes
// UnattendedBattles.
struct UnattendedBattle {
    sim::EntityId conflict{};
    std::uint64_t loaded_tick{}; // session tick
    std::optional<std::uint64_t> ended_tick{}; // session tick at which the battle was first seen gone
    sim::galactic::PlayerId winner{}; // 0: no result was published
};
// The caller's battle policy and record, kept across calls. A child battle is unpaused and reported loaded as the viewer
// does, and its result dialog is dismissed.
struct UnattendedBattles {
    // How long a forced battle nobody is asked about may take to set up (its tick stands still); 0 = stall_limit.
    std::chrono::milliseconds setup_limit{};
    std::uint64_t tick_limit{}; // session ticks a battle may run before the advance gives up on it (0 = any)
    std::vector<UnattendedBattle> rows{};
};
struct UnattendedAdvance {
    bool reached{};   // wait_for's verdict: the tick published, or the session ended or failed (check failure())
    bool timed_out{}; // `timeout` elapsed first
    std::optional<LiveAwaitedInput> stalled; // the named wait it gave up on
    std::size_t answered{};                  // conflict choices it answered
    bool battle_over_limit{};                // the last row of UnattendedBattles ran past tick_limit
};
[[nodiscard]] UnattendedAdvance advance_unattended(LiveGameSession& live, std::uint64_t tick,
    std::chrono::milliseconds timeout, sim::EntityId& answered_conflict, bool fight = false,
    std::chrono::milliseconds stall_limit = std::chrono::seconds(20), UnattendedBattles* battles = nullptr);

} // namespace eawr::platform
