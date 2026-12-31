#pragma once

#include "eawr/sim/galactic/story_goals.hpp"
#include "eawr/platform/collision_debug_overlay.hpp"
#include "eawr/platform/land_debug_overlay.hpp"

#include "eawr/diagnostics/memory_capacity.hpp"
#include "eawr/platform/story_request.hpp"

#include "eawr/core/diagnostic.hpp"
#include "eawr/core/perf_diag/sim_feed.hpp"
#include "eawr/core/result.hpp"
#include "eawr/sim/state_hash.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/content.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/fog_cells.hpp"
#include "eawr/sim/tactical/land_duel.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/land_garrison_pointer.hpp"
#include "eawr/sim/tactical/land_notices.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/tactical/victory.hpp"
#include "eawr/sim/tactical/visibility.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

// A live tactical session for the game build (#80, docs/simulation.md "Game build"): the
// session steps on its own simulation thread, worker 0 of a #276 pool, and hands the caller
// only immutable snapshots. Orders enter through submit() as command values and become the
// next tick's replay input, so a live run records exactly the replay that reproduces it.
// This header names no session type: presentation may include it (UI-07 boundary).
namespace eawr::platform {

// Scripts that run beside the world (#79, live_scripts.hpp).
struct LiveScripts;

// The scripts' load and reports (#79): Lua instructions per tick and the distinct diagnostics.
struct LiveScriptReport {
    std::uint64_t ticks{};
    std::int64_t max_instructions{};   // in one tick, all instances
    std::int64_t total_instructions{};
    std::vector<std::string> diagnostics; // distinct "code message", first seen first, at most 64
};

// legacy #6634 (HCB-75): one injected Letter_Box_In / Letter_Box_Out (Options::debug_letterbox). `in` raises the cinematic bands (and
// hides the game GUI) over `seconds` (0 = at once), otherwise lowers them. The viewer receives it as a story request.
struct LiveLetterboxRequest {
    std::uint64_t tick{}; // the tick whose script service made the call
    bool in{};
    double seconds{};
};

struct LiveSubObjectHideRequest {
    sim::EntityId entity{};
    bool hidden{};
    std::string name;
    bool sub_object{true};
    };

// A tactical script's story cinematic camera, letterbox, screen fade or environment call (docs/behaviour/tactical-story-cinematic.md). Local
// presentation only, like the letterbox: not part of the world, the replay, a save or a hash, and a headless replay makes none.
struct LiveStoryRequest {
    std::uint64_t tick{}; // the tick whose script service made the call
    StoryRequest request;
};

struct LiveStoryPresentationRequest {
    // lock_controls: Lock_Controls. story: a story battle's objective or screen-text event (WST-47/48), as the galactic HUD
    // takes it from the session's story feed.
    enum class Kind { lock_controls, story };
    Kind kind{};
    std::uint64_t tick{};
    bool locked{};
    sim::galactic::story::PresentationEvent event{};
};

// An audio, music, movie, camera, fog, GUI, radar-blip or particle call of a battle script (docs/behaviour/object-presentation-calls.md):
// the Lua call name, then its arguments as text. Local presentation only, like the story requests: not part of the world, the replay, a
// save or a hash. The viewer plays or draws them; a viewer that takes none (headless) loses nothing.
struct LivePresentationCall {
    std::uint64_t tick{}; // the tick whose script service made the call
    std::string name;
    std::vector<std::string> arguments;
};

// The script calls the battle's audio takes, in one queue so a play followed by a stop stays in that order
// (docs/behaviour/object-presentation-calls.md): the object sound calls, music, speech, volume and the voice switches.
[[nodiscard]] inline bool is_script_audio_call(const std::string_view name) {
    return name == "Play_SFX_Event" || name == "Stop_SFX_Event" || name == "Play_Music" || name == "Stop_All_Music"
        || name == "Resume_Mode_Based_Music" || name == "Stop_All_Speech" || name == "Master_Volume_Restore"
        || name == "Allow_Localized_SFX" || name == "Weather_Audio_Pause" || name.starts_with("SFXManager.Allow_");
}

// One order for the session's command queue (scripted and debug orders; a local player's input
// arrives through Options::command_source instead). The issuer is the commanding player; the
// units are nonzero and strictly increasing. Without `tick` the order is stamped with the next
// tick to execute when the simulation thread takes it; with one it is held until that tick is
// next, and a tick that has already executed rejects it (EAWR-SIM-0307). Held orders take their
// issuer's next sequence only when their tick comes, after that tick's command_source commands,
// so a preloaded later order never blocks the issuer's earlier input.
struct LiveOrder {
    sim::tactical::PlayerId issuer{};
    std::vector<sim::EntityId> units;
    sim::tactical::CommandPayload payload;
    std::optional<std::uint64_t> tick;
    std::optional<std::uint64_t> issue_sequence{}; // local ordering only, assigned by submit
};

// Only declined orders return to the producer. Both other outcomes retire their reservations.
// Commands carry producer keys. Standalone sessions also report the next free sequence after
// interleaving held orders. Campaign child keys come from the parent session instead.
struct PausedCommandResult {
    std::vector<sim::tactical::PlayerCommand> ran, declined, refused;
    std::map<sim::tactical::PlayerId, std::uint64_t> next_sequence;
};
using PausedCommandDone = std::function<void(PausedCommandResult)>;

// The two newest published ticks and when the newest was published. `previous` equals
// `latest` until a second tick completes.
struct LiveFrame {
    std::shared_ptr<const sim::tactical::TacticalSnapshot> previous;
    std::shared_ptr<const sim::tactical::TacticalSnapshot> latest;
    std::chrono::steady_clock::time_point latest_published{};
};

// A read-only copy of land motion at one completed simulation tick.
struct LiveLandMemberMotion {
    sim::EntityId entity{};
    sim::tactical::LandWalkState state{};
    sim::math::Fixed speed{}, maximum_speed{}, turn_rate_limit{}, facing{}, transition_frame{};
    sim::math::Vec2 position{}, path_target{};
    bool has_path_target{};
    bool turning{}, spread_out{}, stop_point{};
    sim::math::Fixed heading_error{}, turn_fraction{};
    bool has_motion_input{}, has_turn_fraction{};
    // #6976 B: the member's squad speed (steady while the team moves; the member's own speed follows its formation
    // slot and wobbles). The walk/move choice reads this one, as retail reads the team's walk speed.
    sim::math::Fixed team_speed{};
    bool has_team_speed{};
    // #7251: the member's squad root (0 without a squad). The roster grows after tick zero when a reinforcement company lands,
    // so the view reads each member's squad from the motion frame instead of a start-time list.
    sim::EntityId squad_object{};
    // Integral logical ticks in the current DEPLOY or UNDEPLOY, including a held pose.
    std::uint64_t deployment_ticks{};
    std::uint8_t stop_variant{};
    sim::math::Fixed stop_frame{}, stop_step{};
    std::uint8_t pivot_clip{};
    std::uint32_t pivot_elapsed{};
    std::optional<sim::tactical::LandDuelPose> duel{};
    bool recovering{}, recovery_started{};
    sim::math::Fixed deployment_frame{}; // LDA-03. Automatic switches retain the fractional clip cursor.
    bool flight_path_started{};
};
// LC-51, LR5-05..18. Owner status, never a render instance. Waiting is hidden.
// The session-wide sequence would disclose other players' arrivals. Leave it and
// the passenger identities out of the presentation copy.
struct LiveLandLanding {
    enum class Phase : std::uint8_t { waiting = 0, landing = 1, unloading = 2, departing = 3 };
    sim::tactical::PlayerId owner{};
    sim::tactical::TypeId company{};
    sim::math::Vec2 point{};
    sim::math::Fixed yaw{}, transport_z{};
    std::uint64_t created_frame{};
    Phase phase{};
    std::uint64_t phase_frame{}, hold_until{};
    std::uint32_t phase_length{}, groups_done{};
};
struct LiveLandTransport {
    LiveLandLanding state;
    const units::LandLandingData* transport{}; // borrowed from the viewer's immutable land content
};
struct LiveLandMotion {
    std::uint64_t tick{};
    std::vector<LiveLandMemberMotion> members;
    std::vector<LiveLandLanding> landings;
    std::vector<sim::tactical::LandTroopDrop> troop_drops;
    std::vector<sim::tactical::LandBeamView> casts; // WLAB-42/67/68: one row per caster that plays a casting clip
    // Replace the entire sample. A missed tick or an unresolved model has no substitute.
    void bind_landings(std::uint64_t presented, sim::tactical::PlayerId player,
        const sim::tactical::LandSessionContent& content, std::vector<LiveLandTransport>& output) const;
};

// #558: what one completed tick cost the simulation thread, in wall-clock milliseconds. `phases`
// names the parts that add up to `total_ms` ("step": the session's tick, scripts included; "fog":
// the fog copy for the world; "land-motion": the land motion copy, present only in a land session and
// not part of "fog"); any producer of a sim phase timing appends its own entry. Presentation
// reads them for the performance overlay; they never enter a snapshot, a hash or the replay.
struct LivePhaseCost {
    std::string name;
    double ms{};
};
struct LiveTickCost {
    std::uint64_t tick{};
    double total_ms{};
    std::vector<LivePhaseCost> phases;
};
// The row for the next tick of a cost history kept to `limit` rows: once the history is full, its oldest row leaves it and
// comes back emptied with its phase buffer, so a long session records its costs without a new buffer per tick.
[[nodiscard]] inline LiveTickCost next_tick_cost(std::deque<LiveTickCost>& history, const std::size_t limit) {
    LiveTickCost row;
    if (history.size() < limit || history.empty()) return row;
    row = std::move(history.front());
    history.pop_front();
    row.tick = 0;
    row.total_ms = 0.0;
    row.phases.clear();
    return row;
}

// #494: one player's fog cells after a completed tick (FogCells::values, row by row), for the fog
// drawn in the world. Immutable shared rows keep earlier ticks alive without copying cells.
struct LiveFog {
    std::uint64_t tick{};
    sim::tactical::FogRules rules{};
    sim::tactical::PlayerId player{};
    std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> values;
    bool revealed_all{}; // V-20: the player's whole map is revealed; nothing is fogged for it, outside the grid included
};

// SND-40: immutable attack metadata captured before the snapshot history can evict it.
// Only authored base types opt in; these presentation values never enter replay hashes.
struct LiveBaseAttack {
    sim::EntityId target{};
    sim::tactical::TypeId type{};
    sim::tactical::PlayerId owner{};
    sim::tactical::PlayerId attacker{};
    sim::math::Vec3 position{};
};

// BA-64: retained while the parent lives; independent of snapshot-history eviction.
struct LiveHardpointLoss {
    sim::EntityId unit{};
    sim::tactical::TypeId type{};
    sim::tactical::PlayerId owner{};
    std::uint32_t hardpoint{};
    bool weapon{};
    bool weapons_remaining{};
    std::vector<std::uint32_t> standing;
};

// The events of one completed tick that the battle view presents (LiveEventLog).
struct LiveTickEvents {
    std::uint64_t tick{};
    std::vector<sim::tactical::Event> events;
    std::vector<sim::tactical::CombatEvent> combat_events;
    std::vector<sim::tactical::AsteroidImpact> asteroid_impacts;
    std::vector<LiveBaseAttack> base_attacks{};
    std::vector<LiveHardpointLoss> hardpoint_losses{};
    std::vector<sim::tactical::DamageChange> damage_changes{};
    // BA-65: only this completed tick's losses, before snapshot history eviction.
    std::vector<sim::tactical::BattleLoss> unit_losses{};
    std::vector<sim::tactical::LandNotice> land_notices{}; // BA-L-04
    std::vector<sim::tactical::LandDuelWin> duel_wins{}; // LDU-04
};

// What events_after() hands back: the ticks with presented events in (after, through], oldest
// first (ticks without any are left out), and, when the log's bounds dropped ticks with events
// in that range before they were read, the newest tick of the range they may have been in:
// never past `through`, since a dropped tick the reader did not ask for is not its loss.
struct LiveEvents {
    std::vector<LiveTickEvents> ticks;
    std::optional<std::uint64_t> lost_through;
};

// The session's presentation event log (#370): the events the battle view consumes, kept apart
// from the snapshot history so a presentation stall longer than that history still plays every
// hit and death. Projectile hits and expirations (impact and terminal-pose effects),
// hardpoint and unit destructions (explosions, death clones) and the spin-aways of killed craft
// (#447: their start and end explosions) are kept; orders, target
// acquisitions, ordinary shots and victories are not, since the view reads shots and the outcome from
// the snapshots and the rest not at all. SND-40 separately retains sparse base attack metadata
// for opted-in types, including owner/type/position at notification time. Two bounds, the oldest ticks going first past either:
// - `ticks`: only the events of the newest `ticks` completed ticks;
// - `bytes`: the kept records' size, counted as sizeof(LiveTickEvents) per kept tick plus
//   sizeof(Event) or sizeof(CombatEvent) per kept event (on x64: 56 + 40 or 104 bytes). A
//   tick whose own record exceeds it is dropped alone, the older ticks kept.
// The worst-case memory is therefore `bytes` of records plus the heap's per-block overhead of
// at most two vectors per kept tick (each kept tick counts at least 96 bytes, so the overhead
// stays below a third of `bytes`). A dropped tick that held events is remembered, so
// after() reports the gap instead of skipping it. Not thread-safe: LiveSession guards it.
class LiveEventLog final {
public:
    struct Bounds {
        std::size_t ticks{18000};           // ten minutes of battle at 30 ticks a second
        std::size_t bytes{std::size_t{16} << 20U}; // 16 MiB: about 160,000 hits
    };

    explicit LiveEventLog(Bounds bounds) noexcept;

    // Whether the battle view consumes the event.
    [[nodiscard]] static bool presented(const sim::tactical::Event& event) noexcept;
    [[nodiscard]] static bool presented(const sim::tactical::CombatEvent& event) noexcept;
    // The bytes a kept record counts against Bounds::bytes.
    [[nodiscard]] static std::size_t record_bytes(const LiveTickEvents& record) noexcept;

    // Keeps the presented events of the snapshot's tick, then applies the bounds. Snapshots
    // come in completed-tick order.
    void record(const sim::tactical::TacticalSnapshot& snapshot,
        std::span<const sim::tactical::AsteroidImpact> asteroid_impacts = {},
        std::span<const sim::tactical::TypeId> base_types = {},
        std::span<const sim::tactical::DamageChange> damage_changes = {},
        std::span<const sim::tactical::LandNotice> land_notices = {},
        std::span<const sim::tactical::LandDuelWin> duel_wins = {});
    // The kept ticks in (after, through], and the newest dropped tick in that range, if any.
    [[nodiscard]] LiveEvents after(std::uint64_t after, std::uint64_t through) const;
    [[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }
    [[nodiscard]] std::size_t size() const noexcept { return records_.size(); }

private:
    void drop_front();

    Bounds bounds_;
    std::deque<LiveTickEvents> records_; // oldest first
    // Sparse presentation-only due ticks, bounded by Bounds::ticks and erased after delivery.
    std::set<std::uint64_t> ability_due_ticks_;
    std::size_t bytes_{};
    // The oldest and the newest dropped tick that had events: a range asked after the log
    // dropped them lost what lies between, conservatively.
    std::optional<std::uint64_t> dropped_from_;
    std::optional<std::uint64_t> dropped_through_;
};

// A caller-owned admission driver on the simulation thread. The platform retains
// snapshots, scripts, fog and event publication; a driver may hold a due tick.
struct LiveStepContext {
    bool advance_allowed{true};
    std::function<std::uint64_t()> completed_tick;
    std::function<std::string()> state_hash;
    std::function<std::vector<std::uint8_t>()> canonical_state;
    std::function<core::Result<void>(std::span<const sim::tactical::PlayerCommand>)> install;
    std::function<std::shared_ptr<const sim::tactical::TacticalSnapshot>()> snapshot;
    std::function<core::Result<void>()> step;
    std::function<std::vector<sim::tactical::DepartureControl>()> departures{};
    // Executed input after step(), including engine-side AI and script commands.
    std::function<core::Result<std::vector<std::uint8_t>>()> canonical_input{};
    // Agreed pacing changes are applied by the admission driver at their tick.
    // This changes wall cadence only; the logical step remains 1/30 second.
    std::function<void(std::uint32_t)> set_target_rate{};
    // Simulation-owner-only: fresh local content/scripts, no replay presentation events.
    std::function<core::Result<std::shared_ptr<LiveStepContext>>()> rebuild{};
    std::function<core::Result<void>()> activate{};
    // World hash of the completed tick without the script/AI part; empty = state_hash() is already cheap.
    std::function<std::string()> world_hash{};
    // TP-MP01: agreed control boundaries may advance while the world is held.
    std::function<void()> rebase_pacing{};
    // DC-7 #8374: the debug commands the battle executed from an ordinal on (the per-cheat announcement reads them).
    std::function<std::vector<sim::tactical::DebugUseRecord>(std::uint64_t)> debug_uses{};
    // Only populated when a driver requests the completed tick's bytes under phase tracing.
    struct EncodingCost { std::size_t bytes{}; double ms{}; };
    std::optional<EncodingCost> check_encoding{};
};
using LiveStepDriver = std::function<core::Result<bool>(
    LiveStepContext&, std::span<const sim::tactical::PlayerCommand>, std::uint64_t now_ms)>;

class LiveSession final {
public:
    // TM-02: target rates clamp to 1..1000 and use whole millisecond intervals.
    // Exposed so pacing contracts can check the decision without measuring host speed.
    [[nodiscard]] static std::chrono::milliseconds tick_interval(std::uint32_t target_rate) noexcept;

    // WR-13: nonblocking preview query. Busy simulation returns no verdict; presentation
    // keeps its last preview until the next frame. The authoritative command always rechecks.
    [[nodiscard]] std::optional<bool> reinforcement_point(sim::tactical::PlayerId player,
        sim::tactical::TypeId type, const sim::math::Vec3& point, std::optional<sim::math::Fixed> facing_yaw = {}) const;
    // #10000: the same verdict, waiting for the simulation thread to finish its tick: the drop of a reinforcement (one
    // event), so a verdict the preview kept for a moved point never decides a drop. Never called per frame.
    [[nodiscard]] bool reinforcement_point_wait(sim::tactical::PlayerId player,
        sim::tactical::TypeId type, const sim::math::Vec3& point, std::optional<sim::math::Fixed> facing_yaw = {}) const;
    // WHE-40: counts retain the logical purchase identity after deployment.
    struct ProductionView {
        sim::tactical::ProductionCounts counts;
        std::shared_ptr<const sim::tactical::TacticalSnapshot> snapshot;
    };
    // Counts and ledger are read under one session lock, at the same completed tick.
    [[nodiscard]] ProductionView production_view(sim::tactical::PlayerId player,
        sim::tactical::TypeId type) const;
    // Called under the session lock. Read the local scheduler only, never re-enter this session.
    using PendingLandBuys = std::function<std::vector<sim::tactical::TypeId>(std::uint64_t)>;
    // Include the live seller verdict in the same read as the card counts.
    [[nodiscard]] std::pair<ProductionView, bool> land_research_view(sim::tactical::PlayerId player,
        sim::EntityId seller, sim::tactical::TypeId type, const PendingLandBuys& pending) const;
    enum class Pacing : std::uint8_t {
        // The simulation thread keeps one tick due every wall-clock interval of the target rate
        // (1000 / target whole milliseconds, docs/behaviour/tactical-time-controls.md TM-02).
        // When it falls more than max_catch_up ticks behind it resets its clock instead of
        // spiralling.
        real_time,
        // The simulation thread steps only up to the tick advance_to() names, as fast as it
        // can. Captures and tests use it: which frame shows which tick no longer depends on
        // the host's speed.
        driven,
    };
    struct Options {
        // Threads of the pool, the simulation thread included (1 to 256).
        std::size_t workers{1};
        Pacing pacing{Pacing::real_time};
        // Real-time pacing's target in logical frames per wall-clock second (TM-01 to TM-03:
        // 10, 20, 30, 45, 60 or 120), 1 to 1000; set_target_rate() changes it.
        std::uint32_t target_rate{30};
        // Test knob: a ceiling on real-time pacing (0 = none), so a fixture can stand in for a machine that cannot
        // reach a requested rate. Pacing only: what a tick does is unchanged.
        std::uint32_t max_rate{};
        std::uint64_t max_catch_up{5};
        // Snapshots kept for snapshot_at(), newest first; at least 2.
        std::size_t history{64};
        // The event log's bounds (LiveEventLog): the ticks of presented events kept for
        // events_after(), apart from the snapshot history (at least `history`), and the bytes
        // those records may hold. The defaults keep ten minutes of battle and at most 16 MiB
        // of records (below 22 MiB with the heap's overhead), whatever the event rate.
        std::size_t event_history{LiveEventLog::Bounds{}.ticks};
        // Sorted authored starbase/orbital types requesting durable SND-40 notifications.
        std::vector<sim::tactical::TypeId> base_attack_types{};
        std::size_t event_bytes{LiveEventLog::Bounds{}.bytes};
        // Called on the simulation thread right before each step with the tick about to run
        // (UI-07: CommandScheduler::take). Its commands are submitted in order with the keys
        // they carry, never restamped; refusals go to rejected_orders(). It must outlive the
        // simulation thread: stop() the session before destroying what it reads.
        std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t next_tick)> command_source{};
        // TM-10a: called on the simulation thread
        // on every pass while the battle is paused, in a solo session. It returns the queued purchases, cancels and call-ins of the local
        // player (keyed to the completed tick, in issue order); each runs in the paused frame (TacticalSession::
        // execute_in_paused_frame): the new queue, credits and any births appear in a new snapshot,
        // with no world tick. Unset: they wait in command_source for the next tick, as before.
        std::function<std::vector<sim::tactical::PlayerCommand>(std::uint64_t completed_tick)> paused_command_source{};
        // Called with the simulation locked before publication. Do not call back into the session.
        PausedCommandDone paused_command_done{};
        // Untimed solo economy orders share the UI producer's issue order, including across hand-back.
        std::function<std::uint64_t()> reserve_issue_sequence{};
        // Scripts beside the world (#79): the world steps inside their scripted session, whose
        // commands join the replay; the tick hashes stay the world's.
        std::shared_ptr<const LiveScripts> scripts{};
        LiveStepDriver step_driver{};
        // TP-MP04: playback-only admission of a recorded session journal. The
        // world commands still come exclusively from the ordinary replay source.
        LiveStepDriver recorded_step_driver{};
        // #494: the player whose fog cells each kept tick carries (fog_at()); none keeps no fog history.
        std::optional<sim::tactical::PlayerId> fog_player{};
        // WBF-05/10: publish tick zero while presentation finishes loading. This
        // gate is installed before the simulation thread starts, avoiding a first-tick race.
        bool initially_paused{};
        // Development perf trace only: named executor wall times, never canonical state.
        bool measure_phases{};
        // Extra callback timeline and typed jobs, only with the explicit diagnostic flag.
        bool detailed_profile{};
        // Cheap cadence samples only: no phase scopes, callbacks or per-entity timers.
        bool cadence_profile{};
        // Load-time diagnostic side channel, called synchronously before the
        // simulation thread starts. Recovery never calls a presentation sink.
        std::function<void(std::span<const core::LoadNote>)> load_note_sink{};
        // Whether each tick's state is encoded and hashed (sim::StateHashPolicy). on_demand is for a
        // solo real-time session nobody compares per tick: steps skip the encode and the hash, and
        // tick_hashes() holds an empty entry for every skipped tick except the last, which is hashed
        // from the final state. A step driver (lockstep) always hashes, whatever is asked here;
        // require_tick_hashes() switches a running session back to always.
        sim::StateHashPolicy state_hash_policy{sim::StateHashPolicy::always};
        // Skirmish battle saves (docs/checkpoint-format.md "Skirmish battle saves"): once tick `save_at`
        // (1 or later) has completed, the simulation thread saves the battle (LiveScripts::save) before
        // the next tick runs and hands the bytes, or why it could not, to `save_sink` on that thread.
        // Solo sessions with scripts only: no step driver.
        std::optional<std::uint64_t> save_at{};
        std::function<void(std::uint64_t tick, core::Result<std::vector<std::uint8_t>> checkpoint)> save_sink{};
        // Diagnostics (legacy #6634): letterbox requests injected as if a tactical script had made them in the service of
        // the tick each names, through the same path (text arguments, parsing, the request list). Scripted sessions only.
        std::vector<LiveLetterboxRequest> debug_letterbox{};
        // Diagnostics (docs/behaviour/tactical-story-cinematic.md): story calls injected as if a tactical script had made them in
        // the service of the tick each names, through the same path (the staged text arguments of the three story verbs, parsed
        // by the session). `verb` is the verb of story_presentation.hpp. Scripted sessions only.
        struct DebugStory {
            std::uint64_t tick{};
            std::string verb;
            std::vector<std::string> arguments;
        };
        std::vector<DebugStory> debug_story{};
        std::vector<LiveStoryPresentationRequest> debug_story_lock{};
        // Standalone human seat only. Independent of map reveal and fog history.
        std::optional<sim::tactical::PlayerId> land_landing_player{};
        // The standalone land command source's human. Unattended lobby rows can also be marked human.
        std::optional<sim::tactical::PlayerId> local_land_player{};
    };

    // The pool size of the game build: the hardware threads minus the Godot main and render
    // threads, at least one.
    [[nodiscard]] static std::size_t game_worker_count() noexcept;

    // Creates the session from its setup and content tables (TacticalSession::create) and
    // starts the simulation thread. The tick-zero snapshot is published before it returns.
    // `victory` is the skirmish's victory rules (#77); without them no outcome is decided.
    // `fog` binds the map's fog grid (#495); without it visibility is the exact range test.
    // `abilities` is its ability table (#76); without it no unit has abilities. A unit ability is
    // switched by an order whose payload is a sim::tactical::AbilityPayload (docs/behaviour/
    // space-abilities.md AB-50 for the command bar); the snapshots carry each instance's
    // AbilityStatus list.
    // `economy` is the skirmish's economy (#530); without it nothing is bought.
    // `map_box` is the space map's box, the fighter grids' low corner (WDF-05).
    [[nodiscard]] static core::Result<std::unique_ptr<LiveSession>> start(
        const sim::tactical::TacticalSetup& setup,
        std::span<const sim::tactical::SensorProfile> sensors,
        const sim::tactical::DurabilityTable& durability,
        const sim::tactical::MotionTable& motion,
        const sim::tactical::CombatTable& combat,
        Options options,
        const sim::tactical::VictoryRules& victory = sim::tactical::VictoryRules{},
        const std::optional<sim::tactical::FogRules>& fog = std::nullopt,
        const sim::tactical::AbilityTable& abilities = sim::tactical::AbilityTable{},
        const sim::tactical::EconomyRules& economy = sim::tactical::EconomyRules{},
        const sim::tactical::MapBox& map_box = sim::tactical::MapBox{});
    // The same with the content as one value (TacticalSession::create).
    // This live adapter binds the tables above; content.retreat is not configured.
    [[nodiscard]] static core::Result<std::unique_ptr<LiveSession>> start(
        const sim::tactical::TacticalSetup& setup, const sim::tactical::TacticalContent& content, Options options);
    // Playback uses the same validated initializer as headless replay, including
    // in-tick object-script ability uses. Recorded player commands are supplied
    // at their ticks before command_source and held live orders, so interactive
    // input can precede future recorded commands. No live scripts/step driver.
    // The caller validates content against replay.setup.content_identity and must
    // not also supply the recorded commands through command_source.
    // Supplied keys are preserved; exact-key collisions are ordinary refusals.
    // As in the setup overload, content.retreat is not configured by this adapter.
    [[nodiscard]] static core::Result<std::unique_ptr<LiveSession>> start(
        const sim::tactical::TacticalReplay& replay, const sim::tactical::TacticalContent& content, Options options);
    // Starts from a skirmish battle save of the battle `setup` describes (LiveScripts::restore, so
    // Options::scripts must restore): the session begins at the saved tick with the saved world and AI,
    // with no ticks re-run. Solo only: no step driver. tick_hashes() holds an empty entry for every
    // tick before the saved one; record() is the whole battle from tick zero.
    [[nodiscard]] static core::Result<std::unique_ptr<LiveSession>> start(std::span<const std::uint8_t> checkpoint,
        const sim::tactical::TacticalSetup& setup, const sim::tactical::TacticalContent& content, Options options);

    ~LiveSession();
    LiveSession(const LiveSession&) = delete;
    LiveSession& operator=(const LiveSession&) = delete;

    // Thread-safe. Queues the order for the simulation thread, which submits it before its
    // next step. Recovery staging refuses admission immediately; later simulation
    // refusals are reported by rejected_orders().
    core::Result<void> submit(LiveOrder order);
    [[nodiscard]] std::optional<core::Diagnostic> submission_notice() const;
    // Driven pacing: lets the simulation thread step until `tick` has completed.
    void advance_to(std::uint64_t tick);
    // #459 time controls (docs/behaviour/tactical-time-controls.md). Thread-safe; they change
    // only when ticks run, never what a tick does (TP-02). While paused no tick runs in either
    // pacing; orders still queue for the next tick (TM-10). A new target rate, like a resume,
    // restarts the real-time clock at the current tick, so no tick is made up or skipped
    // (TP-01). Rates outside 1 to 1000 are clamped.
    void set_paused(bool paused);
    void set_target_rate(std::uint32_t frames_per_second);
    [[nodiscard]] bool paused() const;
    // #453 (docs/behaviour/battle-end.md BEP-02): the session never steps past `tick`; a later
    // call can only lower the limit. wait_for() on a later tick then times out.
    void halt_at(std::uint64_t tick);
    [[nodiscard]] std::optional<std::uint64_t> halt_tick() const;
    // Blocks until `tick` has completed, the session failed or stopped, or `timeout` passed.
    [[nodiscard]] bool wait_for(std::uint64_t tick, std::chrono::milliseconds timeout) const;

    [[nodiscard]] LiveFrame frame() const;
    // Immutable startup membership of land members and their commandable squad roots.
    // #7251: (member, squad root) for every land member of the newest published motion frame, reinforcement companies included.
    [[nodiscard]] std::vector<std::pair<sim::EntityId, sim::EntityId>> land_roster() const;
    // One completed-world read on a land command click only. Never polled by hover.
    [[nodiscard]] bool land_passenger_exit_open(sim::EntityId host, sim::EntityId occupant) const;
    [[nodiscard]] std::vector<sim::EntityId> land_garrison_units(sim::tactical::PlayerId player,
        sim::EntityId host, sim::tactical::OrderKind order, std::span<const sim::EntityId> selected) const;
    // LR8-20: the answer of TacticalSession::land_garrison_pointer, or nothing while the battle is stepping; a
    // pointer question never waits for it.
    [[nodiscard]] std::optional<sim::tactical::LandGarrisonPointer> land_garrison_pointer(sim::tactical::PlayerId player,
        sim::EntityId host, std::span<const sim::EntityId> selected) const;
    [[nodiscard]] std::optional<LiveLandMotion> land_motion() const;
    // R-SEL-03: the map light the battle started in (TacticalSession::land_light).
    [[nodiscard]] std::uint32_t land_light() const;
    // LC-48: whole companies still charged before passenger handoff. Only the
    // configured landing owner and the economy snapshot's exact tick qualify.
    [[nodiscard]] std::uint64_t land_reserved_population_at(std::uint64_t tick, sim::tactical::PlayerId player,
        const sim::tactical::LandSessionContent& content) const;
    // Copies retained completed-tick motion in ascending order, strictly after tick.
    [[nodiscard]] std::vector<LiveLandMotion> land_motion_after(std::uint64_t tick) const;
    // Interpolation can already see the next snapshot. Return the riders first appearing
    // in that snapshot separately, even on a repeated frame with no new motion to play.
    std::size_t land_motion_through(std::uint64_t after, std::uint64_t through, std::vector<LiveLandMotion>& output,
        std::vector<sim::EntityId>* next_riders = nullptr) const;
    // WLAB-17: local physical admission for the exact HUD snapshot. The caller
    // also checks visibility, control, content binding and the published slot.
    [[nodiscard]] bool land_deploy_allowed(std::uint64_t tick, sim::EntityId root, sim::EntityId member) const;
    // WLAB-03/06/07: exact local Hunt holders at this published tick, in member order.
    [[nodiscard]] bool land_hunt_allowed(std::uint64_t tick, sim::EntityId root,
                                         std::span<const sim::EntityId> holders, bool active) const;
    // Read-only debug copy of the land movement state (squad paths, slot targets, states) for the viewer overlay. Takes the
    // session lock only if free; null when it is busy or the world is not land. Nothing flows back into the simulation.
    [[nodiscard]] std::shared_ptr<const sim::tactical::LandOverlayData> land_overlay() const;
    // #12420, the same read-only try-lock copies for the collision and navmesh overlays. Null while the session is busy, and
    // when nothing changed since what the caller drew: the completed tick, or the grid's revision for the same mask and radius.
    [[nodiscard]] std::shared_ptr<const sim::tactical::CollisionOverlayData> collision_overlay(
        sim::tactical::CollisionOverlayFilter filter, std::optional<std::uint64_t> drawn_tick) const;
    [[nodiscard]] std::shared_ptr<const sim::tactical::LandNavOverlayData> land_nav_overlay(
        sim::tactical::LandNavLayer layer, std::optional<std::uint64_t> drawn_revision) const;
    // The movement class and radius `object`'s path requests use; waits for the session (one console command, never per frame).
    [[nodiscard]] std::optional<sim::tactical::LandNavLayer> land_nav_layer(sim::EntityId object) const;
    // The same for the last unit of a selection (follow_land_nav_layer). A frame does not `wait`: false while the session is busy.
    [[nodiscard]] bool follow_land_nav_layer(std::span<const sim::EntityId> selection, bool wait,
        std::optional<sim::tactical::LandNavLayer>& layer) const;
    // A kept snapshot of that completed tick, or null.
    [[nodiscard]] std::shared_ptr<const sim::tactical::TacticalSnapshot> snapshot_at(std::uint64_t tick) const;
    // L1.2: every kept snapshot at one instant (one lock; ticks are unique), for a reader on another thread that must see
    // the history as of a frame's start. `snapshot_in` answers like snapshot_at() over that copy.
    using SnapshotHistory = std::vector<std::shared_ptr<const sim::tactical::TacticalSnapshot>>;
    [[nodiscard]] SnapshotHistory history_copy() const;
    [[nodiscard]] static std::shared_ptr<const sim::tactical::TacticalSnapshot> snapshot_in(
        const SnapshotHistory& history, std::uint64_t tick) noexcept;
    // #494: Options::fog_player's cells after that kept tick, or null (no fog_player, a session
    // without fog rules, or a tick that left the history).
    [[nodiscard]] std::shared_ptr<const LiveFog> fog_at(std::uint64_t tick) const;
    // The presented events of the completed ticks in (after, through], oldest first (LiveEventLog).
    [[nodiscard]] LiveEvents events_after(std::uint64_t after, std::uint64_t through) const;
    [[nodiscard]] std::uint64_t completed_tick() const;
    // DC-7 #8374: the debug commands the battle executed from an ordinal on, for the per-cheat announcement of a watched replay.
    // Nonblocking like reinforcement_point(): nullopt while the simulation thread holds the world (ask again next frame).
    [[nodiscard]] std::optional<std::vector<sim::tactical::DebugUseRecord>> debug_use_records(std::uint64_t from_ordinal) const;
    // #558: the cost of the completed ticks after `after`, oldest first; only the newest
    // tick_cost_history ticks are kept.
    static constexpr std::size_t tick_cost_history = 4096;
    [[nodiscard]] std::vector<LiveTickCost> tick_costs_after(std::uint64_t after) const;
    // #8058: the diagnostics feed of this session's simulation thread (tick records, phases, markers). Off until a
    // reader calls set_enabled(true) (coarse) and, for the per-barrier rows, set_fine(true): the runtime form of
    // Options::measure_phases. One reader thread at a time. Never read by the simulation.
    [[nodiscard]] core::perf_diag::SimFeed& perf_feed() noexcept;
    // Set once a step fails or the simulation thread throws (the exception is caught there,
    // never escapes the thread); the simulation thread then stops stepping.
    [[nodiscard]] std::optional<core::Diagnostic> failure() const;
    // Orders the session refused at submission, and the warnings of executed commands whose
    // unit orders were rejected, in the order they happened.
    [[nodiscard]] std::vector<core::Diagnostic> rejected_orders() const;
    [[nodiscard]] std::size_t worker_count() const noexcept;
    // One past every command sequence the session accepted from `player`: where a local command
    // scheduler continues after a battle was loaded (0 for a fresh session's player).
    [[nodiscard]] std::uint64_t next_sequence(sim::tactical::PlayerId player) const;

    // A player's save (#3989): the simulation thread saves the battle between two ticks, at once when
    // it is paused or between ticks, otherwise right after the running tick, and hands the bytes (or
    // why it could not) to `sink` on that thread with the completed tick. A newer request replaces one
    // not yet taken. A battle without the AI host's save, or one under a step driver, reports a failure.
    using SaveSink = std::function<void(std::uint64_t tick, core::Result<std::vector<std::uint8_t>> checkpoint)>;
    void request_save(SaveSink sink);
    // Diagnostic const query serialized with stepping by the existing session mutex.
    [[nodiscard]] diagnostics::MemoryCapacity memory_capacity() const;
    // The scripts' load and diagnostics so far; empty without scripts.
    [[nodiscard]] LiveScriptReport script_report() const;
    [[nodiscard]] std::vector<LiveSubObjectHideRequest> take_sub_object_hide_requests();
    // The story cinematic, letterbox, fade and environment requests made since the last call, in script order. Never blocks on a running step.
    [[nodiscard]] std::vector<LiveStoryRequest> take_story_requests();
    [[nodiscard]] std::vector<LiveStoryPresentationRequest> take_story_presentation_requests();
    // The object-presentation calls (audio, camera, fog, radar blips, particles) made since the last call, in script order.
    // The audio calls (is_script_audio_call) are not among them: they stay queued for take_audio_calls, which the battle audio asks.
    [[nodiscard]] std::vector<LivePresentationCall> take_presentation_calls();
    [[nodiscard]] std::vector<LivePresentationCall> take_audio_calls();

    // Stops and joins the simulation thread; idempotent. The session keeps its last state.
    void stop();
    // After stop(): the state hash of every completed tick, tick 1 first, and the replay of
    // the run (setup, final tick = completed tick, every submitted command).
    // Under state_hash_policy on_demand the entries of the ticks that skipped their hash are empty
    // (the last one is filled from the final state); require_tick_hashes() before a tick keeps it.
    [[nodiscard]] std::vector<std::string> tick_hashes() const;
    // The explicit request for per-tick hashes: every tick that has not started yet is encoded and
    // hashed, as under the always policy. A tick that already ran without its hash stays empty
    // (its state is gone); blocks while a step holds the session. Idempotent.
    void require_tick_hashes();
    [[nodiscard]] sim::tactical::TacticalReplay record() const;
    // Once failure() is set (#615): the replay through the failed tick, its commands included
    // (TacticalSession::record_through_next_tick), which a headless run replays into the same
    // failure. Safe while the stopped simulation thread is still joined or not.
    [[nodiscard]] sim::tactical::TacticalReplay failure_record() const;

private:
    [[nodiscard]] static core::Result<std::unique_ptr<LiveSession>> start_impl(
        const sim::tactical::TacticalSetup& setup, const sim::tactical::TacticalContent& content,
        Options options, const sim::tactical::TacticalReplay* replay);
    class Impl;
    explicit LiveSession(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

// The per-tick state hashes of a replay run headless on the calling thread (InlineExecutor)
// with the given content tables: what a live run's hashes must equal (#80).
[[nodiscard]] core::Result<std::vector<std::string>> headless_tick_hashes(
    const sim::tactical::TacticalReplay& replay,
    std::span<const sim::tactical::SensorProfile> sensors,
    const sim::tactical::DurabilityTable& durability,
    const sim::tactical::MotionTable& motion,
    const sim::tactical::CombatTable& combat,
    const sim::tactical::VictoryRules& victory = sim::tactical::VictoryRules{},
    const std::optional<sim::tactical::FogRules>& fog = std::nullopt,
    const sim::tactical::AbilityTable& abilities = sim::tactical::AbilityTable{},
    const sim::tactical::EconomyRules& economy = sim::tactical::EconomyRules{},
    const sim::tactical::MapBox& map_box = sim::tactical::MapBox{});
[[nodiscard]] core::Result<std::vector<std::string>> headless_tick_hashes(
    const sim::tactical::TacticalReplay& replay, const sim::tactical::TacticalContent& content);

} // namespace eawr::platform
