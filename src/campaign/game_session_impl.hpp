#pragma once

#include "eawr/campaign/game_session.hpp"
#include "eawr/sim/tactical/admission.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace eawr::campaign {
class StoryBattleRuntime;
class LateCampaignGlobals;
namespace galactic = sim::galactic;
namespace tactical = sim::tactical;
namespace authoritative = script::authoritative;
namespace game_session_detail {
void put(std::vector<std::uint8_t>& bytes, std::uint64_t value, std::size_t size);
void overwrite(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint64_t value, std::size_t size);
void put_digest(std::vector<std::uint8_t>& bytes, const std::string& digest);
core::Result<std::string> conflict_hash(const ConflictRecord& record);
std::string combined_hash(const std::string& galaxy, const std::string& world,
    const std::string& scripts, const std::string& context);
// #8432: EAWR_GALACTIC_NATIVE_ORACLE names a trace file; a run with it hashes every tick whatever the hash policy.
bool native_oracle_requested();
} // namespace game_session_detail
using game_session_detail::put;
using game_session_detail::overwrite;
using game_session_detail::put_digest;
using game_session_detail::conflict_hash;
using game_session_detail::combined_hash;

class GameSession::Impl {
public:
    explicit Impl(galactic::GalacticSession session);
    struct ChildTimelinePublication {
        ModeTimelineSnapshot snapshot;
        bool retired{};
    };
    struct TimelinePublication {
        ModeTimelineSnapshot galaxy{{SessionMode::galaxy, 0}, 0, 0};
        std::optional<ModeTimelineSnapshot> child, historical;
        // Process-local stable child slots, allocated at entry/restore only.
        std::shared_ptr<ChildTimelinePublication> child_slot, historical_slot;
    };
    std::shared_ptr<TimelinePublication> timelines = std::make_shared<TimelinePublication>();
    ChildTimelineTech child_tech;
    core::Result<void> update_galaxy_timeline(const std::optional<galactic::PlayerEconomySetup>& inputs);
    core::Result<void> update_child_timeline();
    static std::string with_timeline(const std::string& base, const TimelinePublication& publication, bool ai_sync = false);
    galactic::GalacticSession galaxy;
    std::optional<authoritative::ScriptedGalacticSession> scripts;
    galactic::GalacticSession::ControlEffectsHandler control_observer;
    StoryNoticeHandler story_handler;
    bool reconstructing_native_notices{};
    std::map<galactic::PlanetId, std::string> story_planets;
    std::map<galactic::PlayerId, std::string> story_factions;
    std::map<galactic::TypeId, std::string> story_types; // WST-31: fleet contents by authored type name
    std::set<galactic::TypeId> story_heroes; // WST-31: the types that count as heroes for STORY_MOVE (named heroes)
    std::set<galactic::TypeId> story_destroy_noticed; // WST-34: hero or selectable types, for STORY_TACTICAL_DESTROY
    std::vector<std::string> story_market_items; // WST-113: black-market item names by registration ordinal (1-based)
    // WST-44: the plots of the story missions the campaign's plots link to (LINK_TACTICAL parameter 7), by upper-cased plot
    // file name, and the configuration the galactic plots were installed with (a mission's engine uses the same tables).
    std::map<std::string, std::vector<galactic::story::SubPlotDef>> story_missions;
    galactic::story::Config story_config;
    // Campaign owner format 8 (story intake): saved, mandatory owner fields, empty until the story battle (WST-50/114) and the
    // land-mission Begin (WST-123) fill them; a game without story plots must keep them empty.
    std::optional<GameSession::StoryBattleRequest> pending_story_battle; // WST-50: queued by the next step's conflict tail
    bool pending_battle_end{}; // WST-114: a skipped battle-end screen closes at the next story service, after its flag poll
    std::optional<PendingLandMission> pending_land_mission; // WST-123: waiting for its Begin
    core::Result<bool> skip_story_mission(galactic::story::Triggered& record); // WST-116
    core::Result<void> play_story_mission_won(const std::string& winner_faction, const std::string& file); // WST-116
    bool request_story_battle(galactic::story::Triggered& record, bool replaying); // WST-50
    core::Result<std::optional<StoryBattleHooks>> story_battle_hooks(const ConflictRecord& record); // WST-45/55
    core::Result<void> finish_story_battle(const BattleResult& result, const BattleAiTypes& controllers); // WST-51/62
    StoryBattleService story_battle_service;
    std::shared_ptr<StoryBattleRuntime> child_story; // the plot of the story battle child, made with the child
    std::vector<GameStoryNotice> story_notices; // current publication only, never saved/hashed
    // WST-20: a replay repeats a reward's world effects before the story reaches that reward. The notices they raise wait here
    // under the reward's trigger sequence, and the reward tells them when it runs in the same step.
    struct HeldStoryNotice {
        std::optional<GameStoryNotice> notice; // absent: `landing`, or `player`'s assigned tech level
        galactic::PlayerId player{};
        std::int64_t tech{};
        std::optional<galactic::GalacticSession::LandingStoryNotice> landing{};
    };
    struct RewardNotices {
        std::vector<HeldStoryNotice> replayed;
        std::vector<galactic::PoliticalControlEffect> conquests; // live and replay, after the reward's base losses
        std::shared_ptr<const galactic::GalacticSnapshot> at_count, at_balance;
    };
    std::map<std::uint64_t, RewardNotices> reward_notices;
    std::map<galactic::PlayerId, std::int64_t> starting_tech; // a replay's levels before the rewards of the first story service
    [[nodiscard]] std::optional<std::uint64_t> replayed_reward() const; // the reward whose world effect a replay is repeating now
    core::Result<void> tell_reward_notices(std::span<HeldStoryNotice> notices);
    // WST-57: a replay lands a script's Invade from the journal before its scripts run. The landing waits here, and the plots hear it
    // at the script's own Invade, among its Story_Events. The order came at the frontier the landing carries: from the scripts that
    // run at the end of the step reaching it, or from a resident script at the start of the next step (GFS-02). A landing that
    // neither orders again is told once both have run.
    struct HeldScriptLanding {
        std::uint64_t frontier{};
        galactic::PlanetId planet{};
        std::vector<sim::EntityId> transports;
        galactic::GalacticSession::LandingStoryNotice landing;
    };
    std::vector<HeldScriptLanding> script_landings;
    core::Result<bool> repeat_script_landing(galactic::PlanetId planet, std::span<const sim::EntityId> transports); // false in a live step
    core::Result<void> tell_script_landings(bool all); // those of an earlier frontier, or all
    core::Result<void> story_notice(GameStoryNotice notice);
    core::Result<bool> story_landing(const galactic::GalacticSession::LandingStoryNotice& landing); // WST-118: true when a plot took it over or refused it
    // WGCH-134: tells every plot that a hero action of `player` landed on the planet, then which type landed (none when empty).
    core::Result<void> story_hero_landed(galactic::PlayerId player, galactic::PlanetId planet, std::string hero);
    // GuiClick and CorruptionDialogOpened commands share the per-seat/tick bound; never saved or hashed.
    std::uint64_t gui_click_tick{};
    // DC-3 #8377: set when a gated debug-console envelope is applied. Hashed and saved only once used (see hash(), section 23).
    galactic::DebugUsedLatch debug_used;
    std::map<galactic::SeatId, unsigned> gui_clicks_this_tick;
    // #683: the live plot engine; absent when the campaign names no plots. Fed by story_notice and the
    // assigned-technology notice, serviced once per galaxy step (GFS-15).
    std::optional<galactic::story::Engine> story_engine;
    std::shared_ptr<const bool> story_plot_alive = std::make_shared<const bool>(true); // appliers hold a weak_ptr: they fail cleanly once this Impl is gone
    std::vector<galactic::story::Triggered> story_triggers; // current publication only
    // WST-58: the holocron goals per plot owner. Checkpointed after the plot state but outside the state digest on
    // purpose: a goal row exists only because a digested plot event triggered once, so it carries no state a peer
    // could disagree on. The presentation vector is the current publication only.
    std::map<galactic::story::Player, galactic::story::Goals> story_goals;
    std::vector<galactic::story::PresentationEvent> story_presentation;
    std::vector<GameParticleAttach> particle_attaches; // GOL-21, as story_presentation
    void apply_story_dialog(const galactic::story::Triggered& record);
    galactic::GalacticSession::TechnologyNoticeHandler technology_handler; // caller's, run after the story saw the notice
    std::vector<std::string> story_notes; // published once as diagnostics of the next step
    std::vector<std::string> script_warnings; // LOAD_CAMPAIGN refusals: published once as EAWR-SCRIPT warnings of the next step
    std::optional<CampaignSwitchRequest> campaign_switch;       // pending until the host settles it (WST-95); never saved or hashed
    std::optional<CampaignSwitchRequest> campaign_switch_fresh; // the request recorded by the current step: published with its tick
    bool campaign_switch_request(galactic::story::Triggered& record);
    std::vector<std::string> entry_notes; // passengers an entry left out; same publication, never saved or hashed
    std::vector<std::string> return_notes; // kept reinforcements the galaxy could not place (TL-20); same publication
    std::vector<core::Diagnostic> load_diagnostics; // #10670: what a load-barrier control change reports; published by the next step
    core::Result<void> bring_story_reinforcements(const sim::PartitionExecutor&); // TL-20, as each creation runs
    [[nodiscard]] bool records_pad_children();
    [[nodiscard]] core::Result<void> record_pad_children(std::span<const tactical::StandingPadChild> before,
        std::span<const std::pair<sim::EntityId, tactical::PlayerId>> gone);
    std::vector<std::string> entry_infos; // entry facts worth an info line (the AI slots' difficulty); same publication
    std::vector<std::string> hero_notes; // #10031: one line per hero respawn decision (scheduled, refused, placed, erased); same publication
    // #8171: a multiplayer battle whose entry was refused and went to the auto-resolver. The decision itself is saved state
    // (the admission's route becomes instant_auto and every human side's vote becomes Auto-Resolve, so the per-tick route
    // recompute agrees and a save keeps the solver); this map makes the call on the decision tick (the vote command's call and
    // the conflict tail's) step the solver once, and skips the entry on later ticks. Never saved or hashed.
    std::map<sim::EntityId, std::uint64_t> entry_fallback; // conflict -> the tick of the decision
    StoryRewardApplier story_rewards;
    DebugVerbApplier debug_verbs; // DC-5 #8378
    std::function<BattleAiTypes()> battle_ai_types;
    std::shared_ptr<AiControlSwitch> ai_control_switch = std::make_shared<AiControlSwitch>();
    const sim::PartitionExecutor* executor{}; // the running step's, for rewards applied inside it
    std::set<std::string> story_reported;     // refusal texts already published (diagnostics only, never saved)
    core::Result<void> apply_story_rewards(unsigned depth = 0);
    // Whether this step repeats a recording, its scripts and story included. The world itself ends its replay inside the recording's
    // last step, once that step's effects ran; asking it later would pay that step's rewards a second time.
    [[nodiscard]] bool repeats_recording() const { return world().repeats_recording(); }
    // WST-31: one orbit link or bounce as the plots' notices. `drain`: the link belongs to a running reward, so what each
    // notice triggers runs before the next one, `drain` deep.
    core::Result<void> story_fleet_notice(const galactic::GalacticSession::FleetStoryNotice& arrival, std::optional<unsigned> drain);
    core::Result<void> story_construct_notice(const galactic::GalacticSession::ConstructStoryNotice& built); // WST-33
    // WST-31/33: either notice of a creation; `drain` as above.
    core::Result<void> story_creation_notice(const galactic::GalacticSession::StoryCreationNotice& notice, std::optional<unsigned> drain);
    std::vector<galactic::GalacticSession::StoryCreationNotice> story_start_notices; // told before the first story service, then empty
    core::Result<bool> story_speech_request(galactic::story::Triggered& record, bool replaying, unsigned depth); // WST-74/108
    core::Result<void> story_speech_done(const galactic::story::SpeechLine& line); // WST-109
    bool story_full_movie_request(galactic::story::Triggered& record, bool replaying); // WST-73: START_MOVIE
    core::Result<void> story_movie_done(std::uint64_t movie);          // WST-39/73: STORY_MOVIE_DONE
    core::Result<void> end_unwatched_story_movie();                    // WST-73
    // The triggers of a movie's end in this step (the `sequence` range after first..second): a movie one of them starts does not
    // hold the galaxy (WST-73). Set by a report and cleared when the story's rewards are applied; never saved.
    std::pair<std::uint64_t, std::uint64_t> movie_end_triggers{};
    bool force_click_request(galactic::story::Triggered& record);
    bool input_gate_request(galactic::story::Triggered& record);
    bool story_pause_request(galactic::story::Triggered& record, bool replaying); // #7826
    bool story_victory_request(galactic::story::Triggered& record, bool replaying); // WST-45
    galactic::story::RewardResult apply_victory_reward(const galactic::story::Reward& reward, const sim::PartitionExecutor& workers);
    bool story_hud_request(galactic::story::Triggered& record);
    core::Result<bool> story_select_planet(galactic::story::Triggered& record, bool replaying); // WST-38/76
    bool story_force_respawn(galactic::story::Triggered& record, bool replaying); // WST-143
    bool story_objective_request(galactic::story::Triggered& record);
    bool story_goal_request(galactic::story::Triggered& record);
    bool story_text_request(galactic::story::Triggered& record);
    void story_movie_request(const galactic::story::Triggered& record, std::string movie, std::string_view loop); // WST-48
    bool story_movie_reward(galactic::story::Triggered& record); // WST-48: COMMANDBAR_MOVIE, STOP_COMMANDBAR_MOVIE
    // #236: the plot that last set LOCK_CONTROLS / SCROLL_LOCK for a seat's owner (owner, sub-plot, reward). A lock must
    // never outlive its plot: when that sub-plot stops being active the session publishes the release. Local, never saved.
    std::set<std::tuple<galactic::story::Player, std::string, std::string>> story_locks;
    void release_ended_story_locks();
    // Sub-plots whose script had a thread end in an uncaught error since the last release: their locks end too.
    std::set<std::string> failed_story_plots;
    // WST-20 (3)/55: the engine's Lua callbacks, forwarded to the story scripts before the rewards are applied.
    std::shared_ptr<const GalacticStoryScripts> story_scripts;
    std::uint64_t story_call_sequence{};
    // #10521: the triggers a seat's click caused and that are not applied yet (the `sequence` range after..through), so a
    // forced press among them presses that seat's screen only. Local presentation routing: never saved, hashed or replayed.
    struct ClickedTriggers {
        std::uint64_t after{}, through{};
        std::uint32_t seat{};
    };
    std::vector<ClickedTriggers> clicked_triggers;
    core::Result<void> forward_story_calls();
    // docs/ui/tray-lua-api.md: queue the tray callback of the seat's player scripts while the step's orders execute:
    // EawrTray_On_Click for a clicked component, EawrTray_On_Refresh (null component) for a returned screen.
    core::Result<void> forward_tray_call(sim::galactic::PlayerId, sim::SeatId, const std::string* component);
    // #9324: whether the campaign runs a scoring script, and the engine's call of its Reset_Tactical_Stats by name when an auto-resolve begins.
    bool has_scoring_script() const noexcept;
    core::Result<void> call_scoring_reset();
    [[nodiscard]] core::Result<void> call_scoring_neutralized(galactic::TypeId victim, galactic::PlayerId neutralizer,
        galactic::TypeId neutralizer_type);
    // #7075 (WGEP-132): what the galaxy told the scoring script this step; finish_step queues the calls and empties it.
    std::vector<galactic::GalacticSession::ScoringNotice> scoring_notices;
    [[nodiscard]] core::Result<void> call_scoring_notices();
    core::Result<void> tech_assigned(galactic::PlayerId player, std::int64_t level, std::int64_t previous);
    // WST-33/34: the balances and starbases when a step began, kept only while a plot holds STORY_ACCUMULATE or
    // STORY_DESTROY_BASE. Control can consume a base loss before the story service compares the remaining changes.
    struct StoryStepStart {
        std::map<galactic::PlayerId, sim::math::Fixed> credits;
        struct Starbase { galactic::PlayerId owner{}; std::uint32_t level{}; };
        std::map<galactic::PlanetId, Starbase> starbases;
    };
    struct StoryStepChanges {
        std::vector<std::pair<galactic::PlanetId, galactic::PlayerId>> lost_starbases; // with the owner each had
        std::vector<std::pair<galactic::PlayerId, std::int64_t>> balances;             // whole credits
    };
    std::map<std::pair<std::uint64_t, std::uint64_t>, StoryStepChanges> story_step_journal; // by tick and round; replay only
    StoryStepStart* story_step{}; // shared by control notifications and the story service until this step ends
    static constexpr std::uint64_t reward_telling = std::uint64_t{1} << 63; // marks a reward's sequence as a telling's round
    StoryStepStart story_step_start();
    StoryStepChanges take_story_step_changes(StoryStepStart& start);
    core::Result<void> tell_story_step_changes(const StoryStepChanges& changed);
    core::Result<bool> story_step_changes(StoryStepStart& start, std::uint64_t round,
        const RewardNotices* reward = nullptr);
    core::Result<void> replay_story_step_changes(std::span<const std::uint8_t> payload);
    core::Result<void> service_story(StoryStepStart& start);
    static std::string with_story(const std::string& base, const std::string& story);
    core::Result<void> conquest_notices(std::span<const galactic::PoliticalControlEffect> effects);
    core::Result<void> control_notices(std::span<const galactic::PoliticalControlEffect> effects,
        std::span<const galactic::Planet> planets);
    core::Result<void> battle_story(galactic::PlanetId planet, BattleLayer layer,
        galactic::PlayerId winner, galactic::PlayerId loser);
    GalacticAiServices native_ai;
    core::Result<void> battle_notice(GalacticAiBattleKind kind, const ConflictRecord& conflict,
        const BattleResult* result = nullptr, bool automatic = false);
    core::Result<void> bind_battle_galaxy(); // GalacticAiServices::bind_battle_galaxy; nothing without a battle or its service
    mutable std::optional<std::uint64_t> native_oracle_session;
    core::Result<std::string> native_hash() const;
    static std::string with_native(const std::string& base, const std::string& native);
    const galactic::GalacticSession& world() const;
    galactic::GalacticSession& world();
    core::Result<std::string> galaxy_hash(bool final_barrier = false);
    std::uint64_t tick{};
    AutoResolveOutcomeServices outcome_services;
    std::array<std::optional<AutoResolveOutcomeApplication>, 8> outcome_history{};
    std::size_t outcome_record_index{};
    std::map<galactic::CommandOrderKey, galactic::GameCommand> pending;
    std::map<galactic::SeatId, std::pair<std::uint64_t, std::uint64_t>> last;
    std::vector<galactic::GameCommand> executed;
    // #4058: history before this boundary is not kept; the next boundary (a save or load happened) is applied at the
    // start of the next step so a capture or recapture right after either still sees the window it belongs to.
    HistoryBase history;
    std::optional<HistoryBoundary> scheduled_base;
    std::map<sim::SeatId, std::uint64_t> network_producer_sequences;
    std::vector<std::uint8_t> network_resume_state;
    void rebase_history();
    struct Child {
        ConflictRecord conflict;
        authoritative::ScriptedTacticalSession session;
        std::map<tactical::PlayerId, std::uint64_t> sequences;
        std::map<sim::EntityId, tactical::PlayerId> killers;
        std::string galaxy_hash, script_hash, conflict_hash;
        sim::StateHash world_hash;
        // Observation only: never enters deterministic state or recording.
        std::shared_ptr<const void> lifetime{std::make_shared<const int>(0)};
        bool owns_pause{};
        std::vector<PendingBattleInput> controller_inputs;
        // #8454, observation only: the battle script faults already logged for this battle (code, message), bounded.
        static constexpr std::size_t max_reported_script_faults = 64;
        std::set<std::pair<std::string, std::string>> reported_script_faults;
        // TL-20: the galactic objects the story battle's Reinforce_Unit creations made, saved with the child. The scan
        // cursors (executed commands read, creations met) are observation only: a restore starts them at zero again.
        std::vector<StoryReinforcementObject> story_reinforcements;
        std::size_t reinforcement_scan{}, reinforcements_seen{};
        std::string context_hash() const;
    };
    struct Layer {
        ConflictLayerServices services;
        bool installed{};
        std::shared_ptr<GalacticParentQueryFactory> parent_queries = std::make_shared<GalacticParentQueryFactory>();
        bool queries_installed{};
    };
    std::array<Layer, 2> layers;
    Layer& layer(BattleLayer value);
    const Layer& layer(BattleLayer value) const;
    bool assembling_layers();
    ConflictLayerServices& services(const ConflictRecord& value);
    core::Result<bool> tactical_selection(const ConflictRecord&, bool requested, bool forced) const;
    core::Result<authoritative::ScriptScheduler> scripts_for(const ConflictRecord& record,
        ScriptRequirement requirement = ScriptRequirement::required);
    std::optional<Child> child, staged;
    bool restoring_child{}; // inactive reconstruction only; suppress tactical service
    std::optional<tactical::TacticalReplay> last_battle;
    std::set<sim::EntityId> ended;
    std::shared_ptr<sim::StateHasher> hasher;
    sim::StateHashPolicy hash_policy{sim::StateHashPolicy::always}; // #8432
    HeroDefeatResolver hero_resolver;
    GameSession::AutoResolveRegistryReset auto_resolve_reset; // #9324
    std::shared_ptr<GameSession::ChildGlobals> child_globals = std::make_shared<GameSession::ChildGlobals>(); // #8532
    std::shared_ptr<LateCampaignGlobals> late_globals; // #13067: what a battle prepared before the link publishes to
    galactic::HeroPlacement hero_placement;
    galactic::HeroStructureResolver hero_structures;
    LiveHeroReturns live_hero_returns;
    StorySpawner story_spawner; // TL-20: a story battle reinforcement's galactic object
    TacticalReturnState return_state;
    std::optional<BattleResult> latest_result;
    std::optional<ConflictRecord> latest_context;
    AutoResolver auto_resolver;
    ForecastService forecast_service;
    std::map<galactic::CommandOrderKey, ForecastTicket> forecast_orders;
    // #14121: the local forecast of a networked battle prompt, with everything that can change its solve while the prompt is
    // open. Presentation only: never saved, hashed or sent.
    struct RoomPrompt {
        struct Fleet {
            galactic::FleetId id{};
            galactic::PlayerId owner{};
            std::vector<galactic::FleetMember> members;
            friend bool operator==(const Fleet&, const Fleet&) = default;
        };
        struct Control { // who commands the two sides: the difficulty bonus and the retreat rule follow it
            sim::EntityId conflict{};
            galactic::AutoResolveSelection rule;
            std::array<bool, 2> human{};
            BattleAiTypes ai;
            friend bool operator==(const Control&, const Control&) = default;
        };
        Control control;
        std::vector<ConflictForce> forces;
        std::vector<Fleet> fleets;
        std::shared_ptr<const RoomForecast> solve; // null while it waits for an earlier solve to end
        std::map<galactic::PlayerId, ForecastPoll> cards;
    };
    RoomForecastService room_forecast_service;
    static std::function<void(const std::string&)> default_room_forecast_check(); // a debug build reports, others compare nothing
    std::function<void(const std::string&)> room_forecast_check{default_room_forecast_check()};
    std::optional<RoomPrompt> room_prompt;
    // The last solve started, kept until it ends: releasing a running one would wait for it. No second one starts beside it.
    std::shared_ptr<const RoomForecast> room_solve;
    RoomPrompt::Control room_control(const ConflictRecord&, const galactic::AutoResolveSelection&) const;
    ForecastPoll room_forecast(const ConflictRecord&, const galactic::AutoResolveSelection&, galactic::PlayerId);
    void close_room_forecast();
    void check_room_forecast(const ConflictRecord&, const galactic::AutoResolveSelection&, const AutoResolveOutcomeApplication&) const;
    ConflictViability conflict_viability; // #9636 follow-up: unset in sessions without the live adapters
    // A recorded solo change leaves the replay header and any admitted battle alone.
    std::optional<galactic::AutoResolveSelection> solver_override;
    std::map<sim::EntityId, galactic::AutoResolveSelection> pinned_rules;
    AutoResolveStateWriter auto_state_writer;
    std::shared_ptr<const AutoResolverInputs> resolver_inputs;
    // #14030: a switch during play asked for the modern profiles; their notes are handed out once (presentation only).
    bool resolver_notes_wanted{}, resolver_notes_reported{};
    AutoResolveStateReader auto_state_reader;
    AutoResolveProgressReader auto_progress;
    AutoResolveWithdrawal auto_withdraw;
    std::shared_ptr<const AutoResolveOutcomeApplication> latest_auto_outcome;
    VoteProgress vote_progress;
    PendingBattleAlertReader pending_alert;
    ConflictGate conflict_gate;
    // #9377 / GFS-18: the single-player conflict zoom-in. `zoom_released` is the conflict the presentation reported done
    // (ConflictZoomDone, a recorded command; not saved: a restored waiting conflict is zoomed and reported again).
    sim::EntityId zoom_released{};
    // Multiplayer is excluded until its separate two-peer capture; solo Begin can zoom either human side.
    [[nodiscard]] bool conflict_zoom_applies(const ConflictRecord& conflict) const;
    [[nodiscard]] bool conflict_zoom_waiting() const;
    [[nodiscard]] bool unprompted_battle_waiting() const noexcept;
    bool conflict_services{};
    std::optional<RecordedAdmission> admission;
    std::vector<RecordedAdmission> queued_admissions, waiting_admissions;
    CorruptionMissionService corruption_mission_service;
    CorruptionMissionReadiness corruption_mission_readiness;
    core::Result<void> queue_conflict(ConflictRecord, Arbitration);
    std::vector<RecordedAdmission> admissions;
    std::multimap<std::uint64_t, RecordedAdmission> replay_admissions;
    std::map<galactic::PlayerId, bool> votes;
    std::optional<std::uint64_t> multiplayer_vote_timeout, vote_started;
    bool vote_default_tactical{true}, bypass_auto_resolve{}; // content constants, see set_auto_resolve_tags
    galactic::PlayerId withdrawing_player{};
    bool conflict_pause{};
    galactic::SeatId interactive_seat{};
    sim::EntityId summary_conflict{};
    void refresh_system_hold();
    core::Result<void> release_summary();
    core::Result<void> hold_summary(sim::EntityId conflict, galactic::PlayerId invader, galactic::PlayerId defender);
    static std::string with_summary(const std::string& base, galactic::SeatId observer, sim::EntityId conflict);
    std::optional<core::Diagnostic> failure;
    std::vector<RecordedConflict> conflicts;
    std::vector<galactic::GameCommand> load_fixups;
    std::multimap<std::uint64_t, galactic::GameCommand> replay_fixups;
    std::vector<sim::galactic::PlayerId> manual_ability_players; // AB-45
    std::map<std::uint64_t, ConflictRecord> replay_conflicts;
    std::map<sim::EntityId, RecordedConflict> replay_selected;
    const galactic::Seat* seat(const galactic::SeatId id) const;
    bool human_side(const galactic::PlayerId owner) const;
    // Co-op (owner deviation 2026-10-30): the agreed roster has at most one human side, so no human opposes another and
    // the pre-battle vote never expires. Derived from the sealed seat control, identical on every peer; not stored.
    // ADR-020: the battle's controller policy from the seat table (a no-op outside a campaign).
    void derive_controllers(ConflictRecord&) const;
    bool untimed_votes() const;
    tactical::PlayerId player(const galactic::SeatId id) const;
    tactical::CampaignReserveAdmission reserve_admission(const tactical::PlayerId owner) const;
    core::Result<void> refresh_battle_seats(bool initial_policy = true);
    bool departs_battle(const galactic::GameCommand& command, tactical::PlayerId leaving_player) const;
    core::Result<void> change_battle_control(const galactic::GameCommand& command, tactical::PlayerId leaving_player, bool departure,
        std::vector<core::Diagnostic>& diagnostics);
    bool role_pending() const;
    // D11: the length of the join countdown in session ticks: the room's battle vote timeout, else a default of 30 seconds (owner 11-23; only the join countdown keeps it, the vote reads AutoResolveVoteDefaultTimeOut since 2026-11-30).
    std::uint64_t join_timeout_ticks() const;
    std::string queued_context(std::string digest) const;
    std::string child_context_hash() const;
    core::Result<std::string> base_hash(bool final_barrier = false);
    core::Result<std::string> hash();
    // The inputs of hash(), named, for a refusal that reports which one differs (never called on the success path).
    std::string hash_components();
    BattleResult result() const;
    // FL-23: for every squadron with living craft, whether it survives the battle.
    [[nodiscard]] std::map<sim::EntityId, bool> squadron_refill() const;
    // DEV-43 (#9634): whether `seat`'s side may retreat from the open prompt now; the same decision for the view and the command.
    [[nodiscard]] bool pending_retreat_room_off() const;
    // WAR-01: the room chose "always" and no campaign gate forces the waiting battle to be fought (WAR-03).
    [[nodiscard]] bool room_auto_resolves() const;
    // The auto-resolve rules of an admitted conflict: the pin it took when a solo player changed them, else the current ones.
    [[nodiscard]] galactic::AutoResolveSelection auto_resolve_rule(sim::EntityId conflict) const;
    // #14112: a land conflict that waits for its human side with Auto-Resolve and, for the invader, "Call off the attack". Only
    // under the modern rules, only while no provider can fight it, and never for a mission or a story battle. Decided from the
    // agreed session state alone.
    [[nodiscard]] bool land_prompt(const ConflictRecord&) const;
    // Turns the admission's land answer into its recorded route.
    void settle_land_route(const ConflictRecord&, Arbitration&) const;
    core::Result<void> call_off_invasion();
    PendingRetreatOffer pending_retreat_offer(const galactic::Seat* issuer, std::vector<sim::EntityId>* roster = nullptr,
        PendingRetreatRules* rules_out = nullptr) const;
};

} // namespace eawr::campaign
