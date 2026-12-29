#pragma once

#include "battle_view_hints.hpp"
#include "eawr/presentation/ui/gc_battle_colours.hpp"
#include "eawr/presentation/ui/input_routing.hpp"
#include "eawr/presentation/ui/mp_roster.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/input_event.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::platform { class TacticalFeed; struct LiveBattleStorySpeech; }
namespace eawr::presentation::console { class BattleLink; }
namespace eawr::presentation::ui { struct SavedGameRequest; }
namespace eawr::sim::tactical {
enum class RetreatRefusal : std::uint8_t;
struct RetreatState;
}

namespace eawr::presentation::godot_backend {

namespace live_session { struct PreparedBattle; }

struct BattleContent;
struct SavedBattlePreparation;
struct SkirmishHandoff;
class EawrLoadingScreen;
class GodotShaderCache;
class LanMatch;
class TacticalHud;

// A self-contained viewer mode that renders one TED map's terrain and skydome,
// and with `--eawr-populate` also the map's static placements (P1-11). It owns
// its own renderer, VFS mount and frame loop, so the shared viewer host only
// has to parse `--eawr-map` and hand over; the mode reads `--eawr-populate`
// from the user arguments itself.
//
// A kind-2 (space) map has no terrain and is composed by SpaceEnvironment
// (E-space-primary-sky-v1): environment 0's primary sky only, under the
// explicit `--eawr-space-camera` fixed camera, with the optional
// `--eawr-space-control` negative/lifecycle controls. Land composition is
// unchanged and never reached for a space map. `--eawr-map-camera-config` on
// a space map selects the opt-in space tactical camera (P1 #30): the config is
// parsed and its Space_Mode constants loaded here, and input, focus, pointer
// exit and resize are forwarded to SpaceEnvironment.
class MapMode final {
public:
    [[nodiscard]] std::string_view failure() const noexcept;
    [[nodiscard]] bool briefing_queue_empty() const;
    [[nodiscard]] bool campaign_briefing(std::string_view event_name);
    // WST-48: a story's command-bar movie (the speaker's hologram) in the battle HUD's movie slot, and its stop.
    void play_story_movie(std::string_view movie, bool loop);
    void story_music(const char* call); // OPC-22/23: a galactic story script stops or resumes the battle's music
    void stop_story_movie();
    [[nodiscard]] bool command_bar_movie_playing() const;
    [[nodiscard]] bool battlecam_active() const;
    // BVS-01: what a save keeps of this battle's screen: its camera and control groups.
    [[nodiscard]] eawr::viewer::BattleSaveView save_view() const;
    [[nodiscard]] bool battlecam_preview() const;
    void write_command_bar_movie_report(std::ostream&) const;
    // The live battle's command bar, for a campaign parent's controls (HCB-15); null without one.
    [[nodiscard]] TacticalHud* tactical_hud() const noexcept;
    // RP-05: the campaign parent's retreat press was refused; plays the local faction's not-allowed cue.
    void retreat_refused(sim::tactical::RetreatRefusal refusal);
    // RP-06..RP-08: the campaign parent publishes the battle's retreat state each frame; the countdown line
    // of the retreating player's faction shows on the command bar's overlay.
    void update_retreat_countdown(const sim::tactical::RetreatState& state, std::uint64_t tick, bool cinematic_playing);
    // FS-R07..FS-R09, FC-R03: the campaign parent plays the retreat cinematic through this battle's camera.
    // True when this battle can play it: the map has an attacker entry marker, the Unlocked camera data loads and
    // In_Game_Cinematics allows cinematics.
    [[nodiscard]] bool retreat_cinematic_ready();
    // Once per frame while the local player's retreat escapes: the camera shot for the simulation's cinematic frame
    // `state.cinematic_frame` (published at battle tick `tick`), input locked and the battle paced at 30 frames per second. `end_retreat_cinematic`
    // returns the ordinary camera and pacing; safe to call when nothing plays.
    void update_retreat_cinematic(const sim::tactical::RetreatState& state, std::uint64_t tick);
    void end_retreat_cinematic();
    [[nodiscard]] bool retreat_cinematic_active() const noexcept;
    // The retreat's playback runs: the shot plays, or a script ended it early (TSC-16) while the escape goes on. What the
    // simulation is told follows this, so an ended shot does not shorten the retreat (FS-R05, FS-R06).
    [[nodiscard]] bool retreat_playback_running() const noexcept;
    // SK-ARR-01..SK-ARR-14: the campaign parent plays the arrival cinematic (the attacker's fleet leaving hyperspace, or
    // the defender's view) through this battle's camera at the start of a campaign space battle.
    struct ArrivalRequest final {
        bool attacker{};                 // the local player is the invader
        std::uint64_t seed{};            // presentation stand-in for the debug build's cinematic random stream (SK-ARR-09)
        sim::tactical::PlayerId defender{}; // whose star base the defender shot looks at
    };
    // True when this battle can play it: the map has an attacker entry marker and In_Game_Cinematics allows cinematics.
    [[nodiscard]] bool arrival_cinematic_ready();
    // Once per frame while the battle's first 150 ticks run (`tick` is the simulation's completed tick): the camera shot
    // for the presented frame, command bar, radar, fog and world input hidden or dropped, the battle paced at 30 frames per
    // second. After frame 149 the ordinary camera and pacing return and later calls do nothing.
    void update_arrival_cinematic(const ArrivalRequest& request, std::uint64_t tick);
    void end_arrival_cinematic();
    [[nodiscard]] bool arrival_cinematic_active() const noexcept;
    // Points the running battle's camera at a source-unit position, as a minimap press does (presentation only).
    void focus_battle(float x, float y);
    // WST-122: a story script's cinematic camera runs; Escape then belongs to the battle's story.
    [[nodiscard]] bool story_cinematic_active() const noexcept;
    // The presented cinematic frame of the last drawn shot (eye-check proof naming); empty when none plays.
    [[nodiscard]] std::optional<std::uint32_t> arrival_cinematic_frame() const noexcept;
    // Report/test: how often the battle camera was unfocused while the arrival played (the arrival must not do it).
    [[nodiscard]] std::uint32_t arrival_focus_losses() const noexcept;
    struct Options final {
        std::filesystem::path game_root;
        std::filesystem::path mod_root;
        // Optional --eawr-profile override; empty selects the installed layers.
        std::string profile;
        // Logical VFS path of the map, for example
        // "data/art/maps/_land_planet_alderaan_02.ted".
        std::string map_path;
        // UI-11: a campaign battle names its conflict planet independently of the map.
        // The HUD resolves this object identity through its effective Text_ID.
        std::optional<std::string> campaign_planet{};
        // WGP-206: the borrowed campaign battle carries a corruption mission (its win/lose HUD cue is the corruption pair).
        bool corruption_mission{};
        // HCB-61: a campaign battle's Text_Tactical_Tech value, the highest displayed technology (adjustment included)
        // among the local player's allies, prepared by the campaign host. Absent: a skirmish, which hides the label.
        std::optional<std::int64_t> campaign_displayed_tech{};
        // HCB-61: the campaign's local faction is the Consortium, which hides that label (presentation::ui::hides_technology).
        bool campaign_hides_tech{};
        // #9404: a campaign battle (space or land) shows the Mission Objectives panel: whether it is a space battle and
        // whether the local player is the conflict's defender (the debug build's primary-objective rule). Absent: a
        // skirmish or a fixture, which has no sandbox objectives.
        struct CampaignObjective final { bool space{}; bool defender{}; };
        std::optional<CampaignObjective> campaign_objective{};
        std::string campaign_briefing_movie; // prepared while the loading screen owns presentation
        std::filesystem::path report_path;
        std::filesystem::path capture_path;
        // Frames rendered before the timed window is closed and the capture is
        // taken. A fixed count keeps the recorded frame time comparable.
        std::uint32_t warmup_frames{30};
        std::uint32_t timed_frames{120};
        // Compose static placements from the scene builder. Defaults to the
        // `--eawr-populate` user argument so the shared host needs no change.
        std::optional<bool> populate;
        // Presentation-only land particle composition. The command-line
        // --eawr-map-effects off is an explicit negative control.
        bool map_effects{true};
        std::uint32_t particle_seed{20260922U};
        std::uint32_t particle_frames{60U};
        // Maximum live CPU particles across all map effect placements.
        std::uint32_t particle_capacity{8192U};
        // Effective static bind-pose selectors for tagged attached proxies.
        // An absent selector keeps that proxy unsupported in the CPU plan.
        std::optional<std::uint32_t> effect_alt;
        std::optional<std::uint32_t> effect_lod;
        std::uint32_t attached_capacity{256U};
        // Explicit CLI budgets remain hard limits. Space defaults otherwise
        // accommodate the authored population of prewarmed ambient effects.
        bool particle_capacity_explicit{};
        bool attached_capacity_explicit{};
        // --eawr-map-effect-animation <none|idle> (P1 #29). `none` places
        // attachments at the bind pose, as before. `idle` binds each land placement's
        // corpus-named idle clip and lets its sampled proxy-bone visibility
        // drive the admitted attachments (reset on return). Populated meshes
        // play the same corpus-named clip on the same clock either way (#32).
        enum class EffectAnimation : std::uint8_t { none, idle };
        EffectAnimation effect_animation{EffectAnimation::none};
        // P1-04 lighting. Empty means "take the user argument": --eawr-lighting
        // <sh|hemisphere|off> (default off), --eawr-shadows <on|off> (default
        // off) and --eawr-environment <default|map> (default: alo-viewer's
        // default environment; map: the TED record's unconfirmed candidate).
        std::string lighting;
        std::string shadows;
        std::string environment;
        // --eawr-camera-interactive (P1 #30 owner check): the map camera from
        // --eawr-map-camera-config stays live until the window is closed. No
        // capture is taken; the timed window is simply never reached.
        bool interactive{};
        // --eawr-camera-zoom with --eawr-map-camera-config: replaces the
        // config's initial (and reset) zoom. NaN marks a malformed argument.
        std::optional<float> camera_zoom;
        // R-SETUP-04: the UI enters the same live skirmish preparation as CLI options.
        std::optional<skirmish::FixtureOptions> setup;
        // Reuse the setup screen's installed-content snapshot through return.
        std::shared_ptr<const BattleContent> content;
        std::shared_ptr<GodotShaderCache> shaders;
        // #1923: the battle loading screen the host already shows (it owns the node). The live
        // battle then waits behind it for Begin (BLD-12); without one, a live battle that waits for
        // Begin builds its own.
        EawrLoadingScreen* loading{};
        bool loading_begin_barrier{true};
        // ADR-019: compose the ordinary tactical presentation over the retained child.
        bool observer_multiplayer{};
        bool movement_host{};
        std::function<std::vector<presentation::ui::mp_roster::Row>()> shared_roster{};
        sim::SeatId controller_seat{};
        std::vector<std::pair<std::uint32_t, sim::SeatId>> chat_seats{};
        std::vector<std::pair<sim::SeatId, std::string>> controller_names;
        std::vector<sim::galactic::Seat> colour_seats{};
        std::vector<sim::galactic::TeamLead> colour_teams{};
        // The look of every faction of the match (galactic player ID): the other factions' colours the mates of a side stay clear of.
        std::map<sim::galactic::PlayerId, presentation::ui::GcSideLook> colour_looks{};
        // #5130: names belong to the observer, outside deterministic battle content.
        std::vector<std::pair<sim::tactical::PlayerId, std::string>> observer_names;
        bool story_faction_names{}; // a solo story campaign's battle: AI sides are named by their faction
        std::shared_ptr<const live_session::PreparedBattle> borrowed_battle;
        std::shared_ptr<platform::TacticalFeed> borrowed_feed;
        // #6276: borrowed cached text, valid until the next call; unchanged refreshes do no owner read or formatting.
        std::function<const std::string&()> shared_pause_notice{};
        // #5355: a LAN GC battle child's shared speed changes. Called with the event identity the HUD last took; returns
        // the current one, and only when that differs fills the line ("<name> set the battle speed to 2x", or empty for
        // another clock event). Cheap (no lock, no allocation) while nothing changed. The skirmish LAN view carries its own.
        std::function<std::uint64_t(std::uint64_t known, std::string& line)> shared_speed_notice{};
        sim::tactical::PlayerId borrowed_player{1};
        // #8182: the borrowed battle is only watched (a spectating seat): no selection, orders or order controls.
        bool borrowed_view_only{};
        std::shared_ptr<LanMatch> lan;
        // MNU-41: a recording the Load Game screen chose; the live session replays it as
        // `--eawr-live-session replay --eawr-live-replay <path>` does.
        std::filesystem::path replay_input;
        std::filesystem::path battle_save_input;
        // BVS-01..BVS-04: a loaded battle's camera and control groups, from its save's optional presentation hints.
        eawr::viewer::BattleSaveView battle_save_view{};
        std::function<std::string(const presentation::ui::SavedGameRequest&)> battle_load;
        bool battle_save_keep_inputs{};
        std::shared_ptr<SavedBattlePreparation> saved_preparation{}; // see live_session::Options::saved_preparation
        // MAT-08 to MAT-12: the main-menu demo attract battle on `map_path`: the map's own forces
        // run by the AI player types `ai` names by editor player index (MAT-09), seen through the
        // map's saved camera. No HUD, no loading screen, no world input, no battle sound.
        struct Attract final {
            std::vector<std::pair<std::uint32_t, std::string>> ai;
        };
        std::optional<Attract> attract;
        // The setup screen's early preparation of this battle's first load stages (skirmish_early_prepare.hpp), if any.
        std::shared_ptr<SkirmishHandoff> early_skirmish{};
    };

    explicit MapMode(Options options);
    ~MapMode();
    MapMode(MapMode&&) noexcept;
    MapMode& operator=(MapMode&&) noexcept;
    MapMode(const MapMode&) = delete;
    MapMode& operator=(const MapMode&) = delete;

    // Mounts the profile, loads the map, builds terrain, resolves the skydome
    // and uploads everything. A false return has already written the report.
    [[nodiscard]] bool ready(godot::Node3D& host);

    // The menu owns the mode and host throughout these main-thread slices.
    // Ordinary battles keep the synchronous ready() entry point.
    enum class ReadyStatus { pending, complete, failed };
    void begin_ready(godot::Node3D& host);
    // `input_pending`: the player is interacting, so the load starts no callback this frame (LoadJob::run_for).
    [[nodiscard]] ReadyStatus advance_ready(bool input_pending = false);

    // One frame of the run. Returns the process exit code once the run has
    // finished and the report has been written.
    [[nodiscard]] std::optional<int> process(double delta);
    // The window's close request: a live space view writes its report before the engine quits.
    void close_requested();
    void input(const godot::Ref<godot::InputEvent>& event);
    [[nodiscard]] bool story_controls_locked() const noexcept;
    // DC-2: the developer console's `fps` and its multiplayer gate. `shown` empty toggles; the result is the overlay's
    // new state, empty when this battle cannot show one.
    [[nodiscard]] std::optional<bool> perf_overlay(std::optional<bool> shown);
    [[nodiscard]] bool console_multiplayer() const noexcept;
    // DC-6 viewer attachment (#9035): the running skirmish battle (space or land) as the console's battle link; its facts are
    // empty while no battle takes commands. Owned by the mode, valid while the mode lives.
    [[nodiscard]] presentation::console::BattleLink& console_battle();
    void observe_pointer(const godot::Ref<godot::InputEvent>& event, presentation::ui::InputFocus pointer_focus);
    // #9910: a reinforcement unit is held out of the pool (the GUI drag keeps the mouse focus until the left release).
    [[nodiscard]] bool pool_drag_held() const noexcept;
    void focus(bool focused);
    [[nodiscard]] bool pointer_left();
    [[nodiscard]] bool pointer_confine_allowed(bool allow_movie = false) const;
    [[nodiscard]] bool test_battle_input_live() const;
    void set_pointer_blocked(bool blocked);
    void viewport_changed(float width, float height);

    // The in-game menu (MNU-19): Escape and the HUD's options button open it. A parent that has a
    // menu of its own (the campaign) hands its opener here and the battle builds none.
    void set_menu_handler(std::function<void()> handler);
    // WST-121/122: a story battle's speech and Escape. `speech` reads the battle's speech queue (null without one); the battle
    // plays its lines and hands each finished one to `report`; Escape during the story cinematic calls `escape` (and opens no
    // menu). A parent without a story leaves them unset.
    struct StoryHooks {
        // WST-37: a left click on a command-bar control; the battle's story plot hears it when one of its events names it.
        std::function<void(const std::string&)> click;
        std::function<std::shared_ptr<const platform::LiveBattleStorySpeech>()> speech;
        std::function<void(sim::EntityId conflict, std::uint64_t line)> report;
        std::function<void()> escape;
    };
    void set_story_hooks(StoryHooks hooks);
    // Quit Game was confirmed in a multiplayer battle's menu: after the results the host shows the
    // main menu instead of the screen the battle came from. Valid once process() has returned.
    [[nodiscard]] bool leave_to_menu() const noexcept;
    // Makes the resolved XML objects this battle gave back after its load again, so the next battle's load finds them:
    // for a worker, any time before or after this mode goes; ends early once the flag is set. Empty when it gave none back
    // or loaded a catalog of its own.
    [[nodiscard]] std::function<void(const std::atomic<bool>&)> resolved_xml_rebuild();

    // The demo attract (Options::attract): what the runner and its test read from the battle.
    struct AttractStatus final {
        bool live{};                   // a session is up
        bool paused{};                 // the session's pause (MAT-05)
        bool hud{};                    // a HUD exists (MAT-19: never)
        bool battle_input{};           // a selection and order input exists (WGUI-76: never)
        std::uint64_t latest_tick{};   // the newest completed tick
        std::size_t units{};           // units the session drew at the first sample
        std::size_t moved{};           // of them, those that left their first-sample position
        std::size_t damaged{};         // of them, those with less hull than at the first sample
        std::size_t lost{};            // of them, those no longer in the battle (destroyed)
        std::size_t alive{};           // units in the newest sampled snapshot
        std::size_t joined{};          // of those, units the first sample did not hold (MAT-15 refills)
        // The attract camera (placeholder for the battle camera, #3005): its eye now, its eye at the
        // first update and the updates so far; render basis.
        std::array<float, 3> camera_eye{};
        std::array<float, 3> camera_first_eye{};
        std::size_t camera_updates{};
        // MAT-18: the battle's sound gate. Refused = speech, announcement and GUI events and queued
        // speech kept off the voice path; queued and started must stay 0 (nothing reached it).
        std::uint64_t speech_refused{};
        std::uint64_t speech_queued{};
        std::uint64_t speech_started{};
        // MAT-18: 3D sound events refused before the queue (retail's multiplier 0); started stays 0.
        std::uint64_t sfx_3d_refused{};
        std::uint64_t sfx_3d_started{};
        // MAT-18: every battle event class is refused, including 2D death effects.
        std::uint64_t audio_events_refused{};
        std::uint64_t audio_events_admitted{};
        std::uint64_t audio_events_started{};
        std::uint64_t audio_deaths_2d_refused{};
        std::uint64_t audio_sample_loads{};
    };
    [[nodiscard]] AttractStatus attract_status();
    // Cheap read of the battle's presented sim tick (0 without a live session); probes poll it every frame.
    [[nodiscard]] double attract_presented_tick() const;
    // MAT-05: holds or releases the battle (the start timeout). A no-op without a session.
    void set_attract_paused(bool paused);

private:
    struct State;
    std::unique_ptr<State> state_;
};

// Makes a left battle's resolved XML objects again on a worker, for the next battle's load. Its end stops and joins it.
struct XmlRebuild;
// Before `left` goes: ends the rebuild that runs and starts the one for `left`, if it gave objects back.
void start_xml_rebuild(std::shared_ptr<XmlRebuild>& running, MapMode& left);

} // namespace eawr::presentation::godot_backend
