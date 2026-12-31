#pragma once

#include "eawr/platform/tactical_feed.hpp"
#include "eawr/presentation/camera/script_scroll.hpp"
#include "eawr/presentation/camera/arrival_camera.hpp"
#include "eawr/presentation/camera/retreat_camera.hpp"
#include "eawr/presentation/camera/story_cinematic.hpp"
#include "eawr/presentation/camera/tsw_camera.hpp"
#include "eawr/presentation/lighting/light_change.hpp"
#include "eawr/presentation/terrain/terrain.hpp"
#include "eawr/presentation/camera/retreat_flight.hpp"
#include "eawr/presentation/ui/time_controls.hpp"
#include "eawr/presentation/ui/unit_cards.hpp"
#include "eawr/presentation/ui/compact_player_roster.hpp"
#include "eawr/sim/tactical/retreat.hpp"
#include "eawr/presentation/console/battle.hpp"
#include "attract_camera.hpp"
#include "battle_story_text.hpp"
#include "collision_overlay_view.hpp"
#include "battlecam_auto_fov.hpp"
#include "gpu_memory_trace.hpp"
#include "battlecam_chase.hpp"
#include "battlecam_lag.hpp"
#include "battlecam_pose_guard.hpp"
#include "battlecam_preview_input.hpp"
#include "battlecam_subject.hpp"
#include "battlecam_rotation_filter.hpp"
#include "battlecam_selection.hpp"
#include "battlecam_shots.hpp"
#include "battlecam_tec.hpp"
#include "interface_switch.hpp"
#include "land_battle_scene.hpp"
#include "land_fog_grid.hpp"
#include "land_overlay_view.hpp"
#include "land_deploy_zone_view.hpp"
#include "map_mode_assets.hpp"
#include "minimap_squadrons.hpp"
#include "options_screen.hpp"
#include "script_radar_blips.hpp"
#include "load_job.hpp"
#include "diag_hub_host.hpp"
#include <chrono>
#include <future>
#include <map>
#include <set>
#include <string>

namespace eawr::core::tick_profile { struct Recording; }
namespace eawr::presentation::shader_activation { struct Generation; }

namespace eawr::presentation::godot_backend {

struct ShaderActivationReceipt;
using namespace map_mode_detail;

// The UI-05 font cache mounted from `directory` (empty when it is missing).
[[nodiscard]] presentation::ui::FontCache load_hud_font_cache(const std::filesystem::path& directory);

// `--eawr-perf-overlay on|off` (map_mode_hud.cpp, #558): an error message, or empty with `requested`
// set when the overlay starts shown. The F3 key shows it in any run either way.
[[nodiscard]] std::string parse_perf_overlay_argument(const godot::PackedStringArray& arguments, bool& requested);

// `--eawr-hud tactical|off` and its options (map_mode_hud.cpp); an error message,
// or empty with `hud` set when the HUD is drawn: when asked for, and by default in
// a live session. `faction_given` says whether --eawr-hud-faction chose the variant.
[[nodiscard]] std::string parse_hud_arguments(const godot::PackedStringArray& arguments, bool live_session,
                                              std::optional<TacticalHud::Options>& hud, bool& faction_given);

struct MapMode::State final {
    explicit State(Options value);
    ~State();

    Options options;
    float mesh_detail{1.0F};
    godot::Node3D* pointer_host{};
    bool pointer_blocked{};
    struct ReadyLoad;
    std::shared_ptr<ReadyLoad> ready_load;
    ReadyStatus ready_status{ReadyStatus::pending};
    std::unique_ptr<GodotRenderer> renderer;
    // E-space-primary-sky-v1: a kind-2 map is composed by SpaceEnvironment;
    // the land members below stay unused for it. The populated placements
    // (P1-11 #32) outlive it, since it releases them on its renderer.
    // --eawr-live-session (#80): declared before the population and the space
    // view, whose hooks point at it, so it outlives them.
    LiveSessionView::Options live_options;
    std::unique_ptr<LiveSessionView> live_session;
    // DC-6 #9035: the console's battle link over live_session and battle (MapMode::console_battle), made on first use.
    struct ConsoleLink;
    std::unique_ptr<presentation::console::BattleLink> console_link;
    // #660: keep one capture target through impact; a later volley never steals the camera.
    std::optional<std::uint64_t> followed_projectile;
    std::unique_ptr<SpacePopulation> space_population;
    std::unique_ptr<LandBattleScene> land_population;
    std::optional<LandFogGrid> land_fog;
    // Land movement debug overlay (F4; default off): order targets, paths, slot targets by squad state.
    std::unique_ptr<LandOverlayView> land_overlay;
    // #12420: the console's `collision` and `navmesh` overlays of this battle; off until typed, never saved.
    presentation::console::CollisionDraw collision_draw;
    std::unique_ptr<CollisionOverlayView> collision_overlay;
    presentation::console::NavmeshDraw nav_draw;
    std::optional<sim::tactical::LandNavLayer> nav_layer; // what `navmesh` draws; none while it waits for a first selected unit
    std::unique_ptr<LandNavOverlayView> nav_overlay;
    // The last selected unit's layer, kept in every land battle: it outlives the selection, and the command may come later.
    std::optional<sim::tactical::LandNavLayer> nav_last_selected;
    std::vector<sim::EntityId> nav_selection; // the selection it was read from
    void follow_nav_selection(bool wait);
    [[nodiscard]] bool set_collision_draw(const presentation::console::CollisionDraw& draw);
    [[nodiscard]] std::optional<std::string> set_navmesh_draw(const presentation::console::NavmeshDraw& draw);
    void sync_debug_draw();
    [[nodiscard]] std::string debug_draw_json() const;
    std::unique_ptr<LandDeployZoneView> land_deploy_zones; // #7190: the legal ground while the reinforcement pane is open
    std::vector<sim::RenderInstance> land_static_instances;
    std::vector<std::string> land_pose_trace;
    std::vector<std::string> land_landing_trace;
    std::optional<std::uint64_t> land_transport_last_submitted_tick;
    std::vector<std::string> land_pad_trace; // #7192: structure and capture-point owner/drawn rows
    std::uint64_t land_deploy_zone_frames{}; // #7190: frames that marked the legal ground, and the most points marked
    std::size_t land_deploy_zone_rings{};
    std::vector<LandDeployZoneView::Ring> land_deploy_cache; // the points marked now, rebuilt when the marking starts and once a second
    std::optional<sim::tactical::TypeId> land_preview_type;
    std::uint64_t land_deploy_cache_tick{};
    bool land_deploy_marked{}; // LDZ-01: the last frame marked the legal ground
    std::optional<std::uint64_t> land_trace_tick;
    std::optional<std::uint64_t> land_pad_trace_tick;
    // Report counters (#5835 PR2): member-ticks that showed the ATTACK / ATTACKIDLE clip, counted once per presented tick.
    std::uint64_t land_attack_samples{}, land_attack_idle_samples{};
    std::optional<std::uint64_t> land_clip_tick;
    // WLEN-44: the wind disturbance inputs of each land type (none for a type without WIND_DISTURBANCE), read once; the game
    // frame the scene's disturbances were last made for, and that frame's list.
    std::map<sim::tactical::TypeId, std::optional<particles::WindDisturbanceSource>> land_wind_sources;
    bool land_wind_sources_read{};
    std::optional<std::uint64_t> land_wind_tick;
    std::vector<particles::WindDisturbance> land_wind;
    [[nodiscard]] bool feed_land_wind();
    // #6144: the land session (loading screen, prepare, start) runs before the static composition so the composition can
    // see the start's removed records. ready_land_live then continues from the prepared session.
    [[nodiscard]] bool ready_land_session(Node3D&, const assets::Map&);
    [[nodiscard]] bool begin_land_session(Node3D&, const assets::Map&);
    [[nodiscard]] bool ready_land_live(Node3D&, const assets::Map&, std::vector<sim::RenderInstance>&, sim::AssetId&, sim::EntityId&,
                                       const EnqueueLoadStep* enqueue = nullptr);
    // The scene of a land battle, once the interface is there.
    [[nodiscard]] bool compose_land_live(Node3D&, const assets::Map&, std::vector<sim::RenderInstance>&, sim::AssetId&, sim::EntityId&,
                                         const EnqueueLoadStep* enqueue);
    [[nodiscard]] bool finish_ready_land_live(bool complete_loading = true);
    void complete_land_loading();
    [[nodiscard]] std::optional<int> process_land_live(double delta, const core::tick_profile::Recording& ui_recording);
    // Land submit cost for the perf trace (space reads its own view's): the snapshot copy plus renderer submit this frame,
    // and the transforms that submit sent. Only written with --eawr-perf-trace.
    double land_submit_ms{};
    std::uint64_t land_submit_sent{};
    std::size_t land_submit_pieces{};
    bool space_populate_reject_upload_test{};
    std::string space_populate_reject_upload_model;
    bool particle_reject_resource_test{};
    std::optional<SpacePopulation::Options::DebugShip> space_place_object;
    // --eawr-space-place-at, repeatable (#70 movement evidence).
    std::vector<SpacePopulation::Options::PlacedShip> space_place_at;
    // --eawr-space-hardpoint-state, for the debug ship only (#136).
    std::vector<std::pair<std::string, scene::HardpointState>> space_hardpoint_states;
    // --eawr-map-idle-offset <ticks> (#145 space, #157 land): 30 Hz ticks
    // added to the populated idle clock, so a fixed capture shows a later
    // moment.
    std::optional<std::uint32_t> idle_offset;
    std::unique_ptr<SpaceEnvironment> space;
    // #638: the pool the live battle's particle systems step on; declared before the objects
    // that use it, so it goes last.
    std::unique_ptr<ParticleWorkers> particle_workers;
    // L1.3: the particle lane over `particle_workers` (null: land battles, no battle). Declared after the pool it
    // borrows; ~State shuts it down before any owner a lane job reads dies.
    std::unique_ptr<ParticleLane> particle_lane;
    // #82: the local player's selection and orders on the live session; declared after the
    // session, the population and the space view, so it goes first.
    std::unique_ptr<BattleInput> battle;
    // Hidden, full, then compact on successive player-list key presses.
    presentation::ui::PlayerRosterView roster_display_state{presentation::ui::PlayerRosterView::hidden};
    std::uint64_t roster_presses_seen{};
    std::vector<std::optional<std::array<std::uint8_t, 3>>> battle_chat_colours;
    bool story_controls_locked{};
    std::unique_ptr<BattleStoryText> battle_story_text; // a story battle's objectives and screen text (WST-47/48)
    std::optional<viewer::galactic::StoryTextColours> story_text_colours; // WGP-208, read once from the game constants
    std::optional<double> advisor_character_seconds; // WGUI-68, read once; negative: no advisor popup
    std::optional<float> story_text_reveal_rate; // WGP-197, read with the colours
    // BHR-06: the battle scripts' radar blips by name, each at its point or on its object, pulsing from when it was added.
    viewer::ScriptRadarBlips script_blips;
    // #80: the live battle's shots, hits and explosions; released with the population, declared
    // after the session it reads.
    std::unique_ptr<BattleEffects> battle_effects;
    // #84: the live battle's sound; `--eawr-audio on|off` (default on when interactive).
    std::unique_ptr<BattleAudio> battle_audio;
    void prepare_battle_audio(Node3D& host, const EnqueueLoadStep& queue, const assets::Map* land_map = nullptr);
    std::string audio_argument;
    // RP-06/RP-07: the retreat countdown line is rebuilt only when the faction, the phase or the tick changes;
    // the parsed faction presentation and its localized text are read once per faction.
    struct RetreatCountdownCache {
        std::string faction;
        ui::RetreatFactionPresentation presentation;
        std::string text;
        bool shown{};
        sim::tactical::RetreatPhase phase{};
        std::uint64_t tick{};
    } retreat_countdown;
    std::unique_ptr<UnitEmitters> unit_emitters;
    std::optional<PerfTrace> perf_trace;  // --eawr-perf-trace (#601)
    // #638: the main thread's ms in this frame's unit emitters, battle effects and breakoff props.
    double particle_ms{};
    // L1.3: last frame's lane job (see PerfTrace::Frame); the lane thread writes none of these, the join does.
    double lane_wall_ms{}, lane_start_delay_ms{}, lane_join_wait_ms{};
    std::uint32_t lane_violations{};
    double lane_main_help_ms{}, lane_retirement_ms{};
    std::size_t lane_main_help_tasks{};
    double emitter_frame_ms{};
    double effects_frame_ms{};
    double debris_frame_ms{};
    double hud_ms{};
    double minimap_prepare_ms{}, minimap_sync_ms{};
    hud_trace::Laps hud_laps{};
    [[nodiscard]] double* hud_lap_slots() noexcept { return perf_trace ? hud_laps.data() : nullptr; }
    // Hand-offs to the command shell's panels; those made while the shell was hidden, in all and in this frame.
    std::uint64_t panel_syncs{}, panel_syncs_hidden{};
    std::size_t hidden_panel_syncs{};
    void note_panel_sync();
    // What the production panel last took of the events it must not miss while a camera shot hides it.
    presentation::ui::ReinforcementPaneEvents pane_events;
    double audio_ms{};
    double fog_ms{};
    std::uint64_t perf_trace_tick{};  // the newest tick whose cost the perf trace wrote
    std::unique_ptr<DebrisProps> debris_props;  // #391
    std::unique_ptr<LiveFogView> live_fog;      // #494
    std::string space_camera;
    std::string space_sweep;  // --eawr-space-sweep (evidence only, #6972)
    bool render_scene_entered{};  // this battle set the viewport's space scene (#6972); the destructor leaves it
    std::string space_control;
    // --eawr-space-fog-admit (repeatable): the caller-declared XML element
    // types a space fog run composes as synthetic units (P1-07 #28).
    std::vector<std::string> space_fog_admit;
    std::filesystem::path map_camera_config_path;
    std::filesystem::path map_camera_unlocked_capture_path;
    std::unique_ptr<eawr::viewer::MapCameraBridge> map_camera;
    std::string map_camera_config_sha256;
    std::string map_camera_bindings_sha256;
    std::string map_camera_tactical_xml_sha256;
    std::string map_camera_gameconstants_xml_sha256;
    std::vector<camera::FieldProvenance> map_camera_constant_sources;
    std::vector<camera::AppliedOverride> map_camera_constant_overrides;
    std::uint64_t map_camera_focus_notifications{};
    std::uint64_t map_camera_resize_notifications{};
    bool map_camera_selftest{};
    bool map_free_selftest{};
    bool map_camera_terminal_baseline_test{};
    bool map_camera_terminal_hold_test{};
    // Space map only: the terminal pan is released right after its step.
    bool map_camera_terminal_release_test{};
    bool map_free_terminal_hold_test{};
    bool map_free_terminal_release_test{};
    bool map_free_terminal_forward_held_at_step{};
    bool map_camera_settle_started{};
    std::uint32_t map_camera_settle_frames{};
    std::uint64_t map_camera_steps_at_freeze{};
    Node3D* map_camera_host{};
    Vector2i map_camera_window_size{};
    std::vector<std::byte> map_camera_terminal_before;
    std::size_t map_camera_terminal_changed_pixels{};
    bool map_camera_resize_active_at_capture{};
    std::array<float, 3> map_camera_mark{};
    bool map_camera_focus_pan_moved{};
    bool map_camera_resize_pan_moved{};
    bool map_camera_edge_pan_moved{};
    float map_camera_zoom_mark{};
    float map_camera_yaw_mark{};
    float map_camera_pitch_mark{};
    float map_camera_orbit_radius_mark{};
    std::uint64_t map_camera_generation_mark{};
    std::vector<std::pair<std::string, bool>> map_camera_checks;
    FixedCamera map_camera_initial_frame;
    std::array<float, 3> map_free_mark{};
    std::uint64_t map_free_generation_mark{};
    std::vector<std::pair<std::string, bool>> map_free_checks;
    std::shared_ptr<const vfs::Vfs> filesystem;
    std::shared_ptr<const shader_activation::Generation> shader_generation;
    std::shared_ptr<const ShaderActivationReceipt> shader_receipt;
    std::optional<FogMode> fog;
    std::uint64_t fog_renderer_stream{};
    std::vector<std::filesystem::path> fog_paths;
    std::vector<std::string> fog_expected_hashes;
    std::optional<std::uint32_t> fog_team;
    std::optional<std::uint64_t> fog_revision;
    std::optional<std::uint64_t> fog_tick;
    // --eawr-model-cache-load-budget <MiB|off>: replaces the RAM-scaled strong model-cache budget during load.
    std::optional<std::uint64_t> model_cache_load_budget_override;
    bool fog_paint_requested{};
    bool fog_inject_input{};
    bool fog_conflict_test{};
    std::shared_ptr<const sim::RenderSnapshot> fog_conflict_snapshot;
    std::uint32_t fog_ignored_inputs{};
    std::filesystem::path fog_paint_evidence;
    std::map<std::string, std::string> fog_paint_hashes;
    std::map<std::string, std::uint64_t> fog_paint_uploads;
    std::map<std::string, std::uint64_t> fog_paint_updates;
    std::vector<std::string> fog_unsupported;
    std::vector<std::string> fog_uncomposed;
    void refresh_fog_snapshots();

    // P2-20a (#83): the tactical HUD shell over the map, when asked for.
    std::optional<TacticalHud::Options> hud_options;
    // MAT-10: the demo map's saved camera, drawn as a locked view (MapMode::Options::attract).
    std::optional<skirmish::AttractCamera> attract_camera;
    std::optional<eawr::viewer::MapCameraSource> ready_space_camera;
    // The saved camera supplies the initial view before a battlecam subject is available.
    std::optional<AttractCamera> attract_motion;
    std::array<float, 3> attract_first_eye{};
    std::array<float, 3> attract_last_eye{};
    std::size_t attract_camera_updates{};
    double attract_movie_wait{}; // #8105: seconds until the next try to start the attract's movie mode
    DemoCameraTries attract_tries; // TSC-16: whose request the attract's movie mode is
    // attract_status(): each unit's first-sampled position (raw Q24 x, y, z) and hull.
    struct AttractSample final {
        std::array<std::int64_t, 3> position{};
        std::int64_t hull{};
    };
    std::map<sim::EntityId, AttractSample> attract_baseline;
    bool hud_faction_given{};
    std::unique_ptr<TacticalHud> hud;
    // TOGGLE_INTERFACE: follows the process-wide switch into hud; reset before hud (~State).
    struct HudInterfaceFollower final : InterfaceFollower {
        explicit HudInterfaceFollower(State& owner) : owner_(owner) {}
        void follow_interface(bool hidden) override;
        State& owner_;
    } hud_interface_follower{*this};
    InterfaceSwitch::Subscription interface_follow;
    // The in-game menu (MNU-19): built on first use under the battle's host, as a game_menu page of
    // the options screen. The pointer is only trusted while its instance id is valid.
    EawrOptionsScreen* game_menu{};
    int64_t game_menu_id{};
    bool game_menu_warm_done{};
    bool game_menu_prewarm_failed{};
    // The menu's build and theme steps run in the frames after Begin, not in the load. An Escape before they end is held and opens the menu the moment they do.
    bool game_menu_deferred{};
    bool game_menu_open_wanted{};
    godot::Node3D* menu_host{};
    std::function<void()> menu_handler;
    StoryHooks story_hooks;
    std::uint64_t story_speech_reported{}; // without battle audio, the newest line already reported
    bool menu_open{};
    std::uint32_t game_menu_opens{};
    std::uint64_t shown_save_failures{};
    std::optional<std::chrono::steady_clock::time_point> save_notice_until{};
    bool menu_paused{}; // the menu paused the battle and resumes it when it closes
    bool leave_to_menu{};
    // Escape / the options button. False when the battle is not in a state that has a menu.
    bool prepare_game_menu(bool finish);
    // The load asks for the menu's prewarm: queued as load steps, or (the default) left for service_deferred_game_menu.
    void plan_game_menu_prewarm(godot::Node3D& host);
    void service_deferred_game_menu();
    bool open_game_menu();
    // Once per frame: a closed menu resumes the battle, and a confirmed Quit Game leaves it.
    void service_game_menu();
    void free_game_menu();
    // #3989: the in-game menu's Save writes to this folder (--eawr-save-dir or --eawr-galactic-save-dir, else the
    // user data folder's saves, as the front end's Load list reads), with the camera and the map as its hints.
    std::filesystem::path save_directory;
    [[nodiscard]] std::filesystem::path player_save_directory() const;
    [[nodiscard]] bool save_battle(const std::string& name, bool overwrite);
    [[nodiscard]] eawr::viewer::BattleSaveView save_view() const;
    [[nodiscard]] std::optional<std::array<float, 2>> game_menu_point(const std::string& name) const;
    godot::Control* lan_overlay{};
    godot::Control* lan_incident{};
    LanRecoveredNotice lan_recovered_notice;
    // Builds the HUD when asked for; false with `failure` set when the shell
    // cannot be read.
    // `finish`: also tie it to the battle. Without it the caller calls finish_build_hud() once the battle is there.
    [[nodiscard]] bool build_hud(godot::Node3D& host, const std::optional<std::string>& context_name,
                                 const EnqueueLoadStep* enqueue = nullptr, bool finish = true);
    [[nodiscard]] bool finish_build_hud(godot::Node3D& host);
    // #558: the performance overlay (docs/ui/perf-overlay.md), built the first time it is shown.
    // `--eawr-perf-overlay on` shows it from the first frame; the F3 key toggles it in any run.
    bool perf_requested{};
    godot::Node3D* perf_host{};
    EawrPerfOverlay* perf{};
    std::shared_ptr<FontProvider> perf_fonts;
    std::uint64_t perf_last_tick{};
    // #8058 P4: ties the battle's diagnostics feed to the hub; declared after live_session so it detaches first.
    DiagBinding diag_binding{DiagOwner::tactical};
    void set_perf_overlay(bool shown);
    // #4043: the network model behind the overlay's network section, the 5 s godot.log summary and the report. Runs for
    // every online or LAN match whether or not the overlay is shown; it reads wall-clock timers and local transport
    // observations only.
    presentation::ui::PerfStats net_stats;
    std::uint64_t net_last_tick{};
    double net_log_clock{};
    std::optional<presentation::ui::NetPerfReport> net_report;
    void sync_net_perf(double delta);
    [[nodiscard]] std::string net_perf_json() const;
    // Once per presented frame, before the view draws: hands the overlay the new tick costs.
    void sync_perf_overlay();
    // The report's "perf_overlay" line (always there: a run without the overlay reports it hidden).
    [[nodiscard]] std::string perf_report_json() const;
    // #453, #459: hands the live battle's time panel and outcome to the HUD. Called right after
    // each live frame, so a capture of that frame shows them.
    void sync_battle_hud();
    // #8182: a spectating battle view hides every order control again after a sync shows them (see sync_* in map_mode_hud.cpp).
    void apply_view_only();
    // #1923 (docs/behaviour/loading-screen.md): the battle loading screen, the host's or one built
    // here under the battle's host, the honest progress behind its bar, and the Begin that
    // dismisses it and starts the battle (BLD-10 to BLD-13).
    EawrLoadingScreen* loading{};
    std::string loading_failure;
    presentation::ui::LoadProgress load_progress;
    void open_loading_screen(godot::Node3D& host, const assets::Map& map);
    void load_report(std::size_t stage, std::uint64_t done, std::uint64_t total);
    void begin_battle();
    // #455: hands the live battle to the HUD's minimap (what the local player sees, the fog
    // revealers of the local team, the camera's outline). Called right after each live frame.
    void prepare_minimap_squadrons();
    void sync_minimap();
    // #425, #454, #530: the command bar's card slots (the selection's unit cards, or the station's
    // build buttons while it is the production object, PU-60) and the ability bar.
    void sync_cards();
    void sync_command_cards();
    [[nodiscard]] bool command_panels_update() const;
    std::optional<std::string> hud_shortcut_keys; // the order shortcuts the command bar shows (#9031: the effective keys)
    // The unit tables' type names by session type ID (filled once).
    void fill_type_names();
    // #530 (PU-63 to PU-68): the build queue, credits, pool pane and population from the local
    // player's economy, and the pool slots' types for a pick.
    void sync_production();
    std::vector<sim::tactical::TypeId> pool_types;
    std::vector<std::uint64_t> pool_tokens;
    EawrProductionPanel::View production_view;
    presentation::ui::PoolLayoutCache production_pool_cache;
    presentation::ui::BuildMenuCache production_menu_cache;
    // LC-98: the occupant cards shown after the selected host's card, and each occupant's host.
    struct PassengerCards {
        presentation::ui::CardLayout layout;
        std::vector<presentation::ui::CardUnit> display;
        std::map<sim::EntityId, sim::EntityId> hosts;
    } passenger_cards;
    // #944: the hero roster revision the HUD's tray last showed (none yet).
    std::optional<std::uint64_t> hero_tray_revision;
    std::optional<std::pair<sim::EntityId, sim::tactical::TypeId>> encyclopedia_world_hover;
    bool encyclopedia_ui_hover{};
    std::array<std::vector<sim::tactical::QueueEntry>, sim::tactical::build_queue_count> production_queues;
    std::uint64_t minimap_syncs{};
    // #848 (docs/behaviour/foc-battle-selection.md V-5a to V-5g): the battle UI in the overview
    // levels x1 and x2. Once per live frame, after the camera took this frame's level and before
    // the battle input draws: hides what the level hides and starts the fade on a level change.
    void sync_overview_ui();
    [[nodiscard]] std::vector<BattlecamCandidate> movie_candidates();
    [[nodiscard]] bool cinematics_allowed();
    [[nodiscard]] bool begin_movie_shot(const LiveSessionView::VisibleUnit& subject);
    // `held_rotation`: the subject's model rotation when its model is not drawn (a destroyed subject, battlecam_subject.hpp).
    [[nodiscard]] std::optional<AttractCameraPose> movie_pose(const LiveSessionView::VisibleUnit& subject,
        const std::optional<RotationMatrix>& held_rotation = std::nullopt) const;
    [[nodiscard]] std::optional<float> movie_fov() const; // the shot's keyed or automatic angle, in game (horizontal) degrees
    [[nodiscard]] std::optional<float> movie_roll() const; // BCAM-29: authored roll, radians
    void enter_unit_preview();
    void set_movie_mode(bool on, bool immediate = false);
    void advance_movie(double delta);
    // #6448 J1: re-evaluate the battlecam pose from the poses the live step just composed. Returns whether a pose was
    // applied (false when the subject is not visible: the shot keeps its last pose).
    bool apply_movie_pose();
    // #9831 BCAM-08: the pose of the target unit of a hardpoint or frigate shot (live, in the pose table but not visible, or its last pose).
    [[nodiscard]] std::optional<BattlecamSubjectPose> movie_target_pose(sim::EntityId entity) const;
    // #6448 J1: the post-live camera hook (see EnvironmentView::set_finalize_camera): subject-attached camera inputs
    // (battlecam pose, follow focus) read the frame's own poses. True when it moved one.
    [[nodiscard]] bool finalize_camera();
    bool finalize_camera_installed{};
    sim::EntityId movie_subject{};
    BattlecamRandom movie_random{static_cast<std::uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count())};
    BattlecamShot movie_shot{};
    std::optional<TecSequence> movie_tec;
    struct MovieHardpoint final { std::uint32_t fire_bone{}, attachment_bone{}; sim::EntityId target{}; };
    std::optional<MovieHardpoint> movie_hardpoint;
    sim::EntityId movie_frigate_target{};
    // BCAM-30: the hardpoint shot's automatic field of view. `movie_base_fov` is the game's field of view when the shot began;
    // the hardpoint view (distance, target box half-extent length) is written by each pose and read by the fov of that frame.
    mutable BattlecamAutoFov movie_auto_fov;
    float movie_base_fov{BattlecamAutoFov::fallback_degrees};
    mutable float movie_hardpoint_distance{}, movie_hardpoint_extent{};
    std::array<std::array<float, 3>, 3> movie_tec_rotation{};
    std::array<float, 3> movie_anchor{};
    double movie_elapsed{};
    std::uint32_t movie_shake_seed{}; // BCAM-25: drawn from movie_random (presentation only) at each shot start
    // #6563: the battlecam's low-passed subject rotation (battlecam_rotation_filter.hpp). `mutable`: movie_pose is a pure
    // read of the frame's poses; the filter is the camera's own frame-to-frame state, committed once per frame.
    mutable BattlecamRotationFilter movie_rotation_filter;
    BattlecamPoseGuard movie_pose_guard; // K1204b: the last good pose of the shot (battlecam_pose_guard.hpp)
    // #9831 BCAM-08: the subject's last resolved pose and unit, so a subject that leaves the visible-unit list (out of sensor range,
    // destroyed) is still followed; reset with each shot.
    std::optional<BattlecamSubjectPose> movie_subject_cache;
    std::optional<LiveSessionView::VisibleUnit> movie_subject_unit;
    mutable std::optional<BattlecamSubjectPose> movie_target_cache; // the same for the hardpoint / frigate shot's target unit
    mutable BattlecamLag movie_lag; // BCAM-24: smoothed camera position of the current shot; reset at each shot start
    mutable BattlecamOvershoot movie_overshoot; // BCAM-27: look-ahead history of the aim point; reset at each shot start
    mutable sim::EntityId movie_rotation_subject{};
    double movie_rotation_dt{}; // this frame's presentation step for the filter; 0 while the battle is paused
    bool movie_key_down{}, movie_tab_down{};
    bool movie_preview{}, preview_key_down{};
    // FS-R07..FS-R09, FC-R03: the campaign retreat cinematic. The marker geometry is read from the map when the space
    // battle is built; the Unlocked camera data on first use. Presentation only: the simulation owns the frame k.
    struct RetreatCinematic final {
        std::optional<presentation::camera::RetreatCameraInput> geometry; // entry marker, no station yet
        std::optional<presentation::camera::RetreatCameraInput> arrival_geometry; // the arrival camera's marker (nearest the first defender)
        std::optional<presentation::camera::Constants> unlocked;
        bool unlocked_tried{};
        bool active{};
        bool ended_by_script{}; // TSC-16: the shot is over but the escape goes on: its flight stays drawn, no camera returns
        std::optional<std::array<float, 3>> station; // the station point, kept after the station is destroyed (FS-R09 cache)
        std::uint32_t frame{};
        std::uint64_t tick{}; // the battle tick that published `frame`
        bool roster{true}; // a ship shot plays (the retreat roster is not empty)
        // FC-R04: the retreating faction's flight numbers, read once per retreating player.
        presentation::camera::RetreatFlightRates rates;
        std::optional<sim::tactical::PlayerId> rates_player;
    } retreat_cinematic;
    [[nodiscard]] presentation::camera::RetreatFlightRates read_retreat_flight_rates(const std::string& faction) const;
    void apply_retreat_flight(const sim::tactical::RetreatState& state);
    void read_retreat_entry(const assets::Map& map);
    [[nodiscard]] bool retreat_cinematic_ready();
    void update_retreat_cinematic(const sim::tactical::RetreatState& state, std::uint64_t tick);
    void end_retreat_cinematic();
    void end_retreat_shot(bool immediate); // the camera, UI and pacing part
    bool apply_retreat_pose();
    // SK-ARR-01..SK-ARR-14: the campaign arrival cinematic at the start of a space battle. Presentation only: the camera
    // is a function of the presented battle tick; the simulation neither reads nor hears of it.
    struct ArrivalCinematic final {
        bool active{};
        bool finished{}; // played, refused or ended for this battle: it never restarts
        std::optional<presentation::camera::ArrivalCameraInput> input;
        std::optional<std::uint32_t> frame; // the presented frame of the last pose applied
        std::uint32_t focus_losses{};       // focus(false) calls while it played: the camera must stay focused (SK-ARR-06)
    } arrival_cinematic;
    [[nodiscard]] bool arrival_cinematic_ready();
    void update_arrival_cinematic(const MapMode::ArrivalRequest& request, std::uint64_t tick);
    void end_arrival_cinematic(bool immediate = true);
    bool apply_arrival_pose();
    // TSW-16: the tactical super weapon's power-up cinematic. Started by the sequence's `tsw_power_up_started` event, a function
    // of the presented battle tick from the event's tick; it needs the object drawn (its model box) and ends by itself.
    // Presentation only: the simulation neither reads nor hears of it.
    // The model's first fire bone in the model's own space: its position and the direction of its first axis. Resolved once
    // per super weapon object when the battle shows it (not at the power-up, so the shot starts without a model read).
    struct TswDishBone final {
        std::array<float, 3> position{};
        std::array<float, 3> forward{};
    };
    struct TswCinematic final {
        std::map<sim::tactical::TypeId, std::optional<TswDishBone>> bones; // by object type; nullopt: no such bone
        std::set<sim::EntityId> seen;                                      // the super weapon objects already resolved
        bool active{};
        std::uint64_t start_tick{};         // the battle tick the power-up was accepted in (cinematic frame 0)
        std::uint64_t handled_tick{};       // the newest power-up event tick already looked at
        std::optional<presentation::camera::TswCameraInput> input;
    } tsw_cinematic;
    // TSC-01..TSC-14: a tactical script's story cinematic camera, screen fades and environment calls
    // (docs/behaviour/tactical-story-cinematic.md). The session hands over the requests the script service made; the camera is a
    // function of the presented battle tick and the requests (presentation::camera::StoryCinematic) and drives the same movie-camera
    // path the battle cameras use. Presentation only: no state, no hash, no replay byte, nothing saved (a restored battle starts
    // without one).
    struct StoryCinematicState final {
        presentation::camera::StoryCinematic camera;
        std::uint64_t requests{};              // calls handled in this battle (the report)
        std::uint64_t environment_requests{};  // Set_New_Environment / Set_Cinematic_Environment calls (TSC-12: drawn on land, kept in space)
        std::optional<std::int64_t> environment_index;
        bool environment_cinematic{};
    } story_cinematic;
    void apply_story_requests();
    void apply_cinematic_mode(bool start); // TSC-16
    presentation::camera::ScriptScroll script_scroll; // OPC-20: the script scroll of the tactical camera
    bool step_script_scroll();
    bool apply_story_pose();
    void end_story_cinematic(bool immediate = true);
    void end_cinematic_by_script(); // TSC-16: whatever runs, the letterbox included
    void update_tsw_cinematic();
    void resolve_tsw_dish_bones();
    [[nodiscard]] static std::optional<TswDishBone> read_tsw_dish_bone(const LiveSessionView& live,
        sim::tactical::TypeId type, const vfs::Vfs& filesystem);
    bool apply_tsw_pose();
    void end_tsw_cinematic(bool immediate = true);
    // A campaign or super weapon cinematic owns the camera, the battle UI and the world input.
    [[nodiscard]] bool cinematic_owns_camera() const noexcept {
        return retreat_cinematic.active || arrival_cinematic.active || tsw_cinematic.active || story_cinematic.camera.active();
    }
    // --eawr-perf-movers diagnostics (report path only; nothing reads it without the trace): what aimed the drawn camera.
    struct PerfCameraNote final {
        std::optional<std::array<double, 3>> input; // the subject position the camera was last aimed at (SOURCE)
        std::uint64_t shot_id{};                   // shots and previews started so far
        std::string shot_type;
        bool shot_cut{};                           // set when a shot starts or the preview jumps; cleared when a movers row is written
        std::array<double, 2> preview_input{};     // #9895: relative pointer motion handled by the C preview since the last row (pixels)
    } perf_camera;
    // --eawr-perf-screenshot-frames: the trace frame recorded last frame, whose picture is read back at the start of this one.
    std::optional<std::uint64_t> perf_screenshot_pending;
    void write_perf_screenshot();
    float preview_azimuth{}, preview_elevation{30.0F}, preview_distance{}, preview_radius{}, preview_extent{};
    // The rotation the preview turns its offset by this frame (set by movie_pose); the pointer step reads it (#9895).
    mutable PreviewRotation preview_rotation{{{1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}}};
    bool preview_pointer_plain{false}; // the pointer step's near-vertical gate memory (#9895): the plain mapping is held until clear of the cone
    std::optional<std::array<float, 7>> movie_weights;
    std::optional<bool> in_game_cinematics;
    std::string overview_level;
    presentation::ui::OverviewUi overview_ui;
    bool distance_fog_shown{true};
    std::unique_ptr<OverviewFadeView> overview_fade;
    // The report's "overview_ui" object.
    [[nodiscard]] std::string overview_report_json() const;
    // The report's "minimap_outline" object: the MM-09 reference height and the units it was taken from.
    [[nodiscard]] std::string minimap_outline_report_json() const;
    // MM-09: the reference plane's height, the mean Z of the lobby players' units at the first frame.
    std::optional<double> minimap_height;
    // The units that set minimap_height (type name, Z), for the report's "minimap_outline".
    std::vector<std::pair<std::string, double>> minimap_height_units;
    MinimapSquadrons<sim::EntityId, sim::tactical::TypeId> minimap_squadrons;
    std::map<sim::tactical::TypeId, std::string> minimap_type_names;
    std::map<sim::tactical::TypeId, std::size_t> minimap_land_companies;
    std::map<sim::tactical::TypeId, std::array<double, 3>> minimap_hazard_sizes;
    std::vector<presentation::ui::MinimapBackground> minimap_backgrounds;
    // MM-22/23: the land map's playable box and environment number, read at load.
    std::optional<std::array<double, 4>> minimap_land_playable;
    std::int32_t minimap_land_environment{-1};
    std::optional<FixedCamera> minimap_background_camera;
    std::array<double, 3> minimap_background_reference{};
    void collect_minimap_background(const scene::Placement&, const assets::Model&, const assets::Map&, const FixedCamera&);

    std::string profile;
    std::vector<std::string> layers;
    std::string map_hash;
    std::string map_kind;
    bool semantic_complete{};

    std::uint32_t chunk_count{};
    std::uint64_t vertex_count{};
    std::uint64_t triangle_count{};
    std::uint32_t uploaded_surfaces{};
    std::vector<SlotRecord> slots;

    std::string skydome_object;
    std::string skydome_model_path;
    std::string skydome_model_hash;
    std::string skydome_status{"absent"};
    bool skydome_drawn{};
    std::size_t skydome_dome_surfaces{};
    std::size_t skydome_sun_surfaces{};
    std::size_t skydome_scrolling_surfaces{};
    // Surfaces of the sky model the land sky path did not draw, each with its cause.
    std::vector<std::string> skydome_skipped;
    // The sky dome and sun instances (#8643), rendered once into the scene's sky cube after the first submit.
    std::vector<sim::EntityId> skydome_entities;
    std::string sky_cube_status{"not_requested"};
    std::uint32_t sky_cube_attempts{};
    double sky_cube_capture_ms{0.0};
    std::optional<std::array<std::array<float, 3>, 6>> sky_cube_means;
    void ensure_sky_cube();

    std::string water_status{"unsupported"};
    std::string water_cause;
    std::uint64_t water_records{};
    std::string nebula_status{"not_applicable"};
    std::uint64_t environment_records{};

    // P1-06 #27 land look: blend layers, sky surfaces, approximate water and
    // the default framing (land_look.hpp).
    land_look::TerrainBlendReport terrain_blend;
    bool ground_relief{true}; // the choice, off only for checks; a scene without lights draws none, nor does a map whose relief textures were refused
    // A developer's check: this one of the relief's two textures counts as refused.
    GodotRenderer::PairRefusal ground_relief_refusal{GodotRenderer::PairRefusal::none};
    bool ground_relief_unpacked{}; // the same: they are not compressed
    [[nodiscard]] GodotRenderer::TextureArrayStorage relief_storage() const {
        return ground_relief_unpacked ? GodotRenderer::TextureArrayStorage::unpacked : GodotRenderer::TextureArrayStorage::blocks;
    }
    // The ground's colour textures stay block-compressed on the card (#12877): a quarter of the memory, and a faster load.
    GodotRenderer::TextureArrayStorage ground_colours{GodotRenderer::TextureArrayStorage::blocks};
    [[nodiscard]] bool draws_ground_relief() const { return ground_relief && policy != lighting::Policy::off; }
    land_look::WaterComposition water;
    land_look::WaterLook water_look{land_look::WaterLook::standard}; // the choice
    // What the choice means on this map and card: set before the ground and the objects are uploaded, which join the mirror picture.
    land_look::WaterLook water_drawn{land_look::WaterLook::soft_shore};
    land_look::WaterRefusal water_refusal{land_look::WaterRefusal::none};
    std::uint32_t water_mirror_edge{}; // 0: the game's own size
    std::uint32_t water_mirror_made{}; // the size the picture was asked for with; 0: there is none
    std::string requested_view;
    std::optional<float> requested_zoom;
    std::optional<float> requested_yaw;
    std::optional<std::array<float, 2>> requested_target;
    float water_capture_time{};
    std::string camera_view{"overview"};
    std::string camera_view_cause;
    std::optional<land_look::TacticalDefault> tactical;
    bool benchmark{};

    FixedCamera camera;
    // Normalized half-extents of the terrain's projected footprint under the
    // top-down capture camera, which is what makes the coverage check
    // attributable to terrain rather than to "something drew".
    float footprint_half_width{};
    float footprint_half_height{};
    float unlocked_changed_pixel_coverage{};

    // P1-11 static placements. The scene is the builder's output; everything
    // below it is presentation composition of that output.
    bool populate{};
    std::unique_ptr<MapParticleProvider> particles;
    particles::MapEffectPlan attached_plan;
    // P1 #29 --eawr-map-effect-animation idle: the clip bound for each
    // placement with an admitted or bind-hidden-bone attachment, the owners
    // handed to the provider, and the reserved drain headroom.
    struct AttachedClip final {
        const scene::Placement* placement{};
        std::string status;
        std::string detail;
    };
    std::map<std::uint64_t, AttachedClip> attached_clips;
    std::vector<AttachedRide> attached_rides; // of the current plan, until the provider has them (sync_space_attached)
    MapOwnerInput attached_owners;
    std::size_t attached_budget{};
    bool attached_budget_reported{}; // the load notes for points without a budget are out
    // The mount layer that supplies the map (the source of its load notes); empty when the file system has no record.
    [[nodiscard]] std::string map_layer_id() const;
    std::size_t attached_drain_headroom{};
    std::string attached_animation_failure;
    [[nodiscard]] bool effect_animation_idle() const {
        return options.effect_animation == Options::EffectAnimation::idle;
    }
    // `hardpoints`: the space path, where each placed object's XML
    // HardPoints decide its damage emitters (#136). A hardpoint takes its
    // state from the population; one it has not composed is intact, so its
    // emitters are hidden. A marker placement attaches nothing (#284).
    void build_attached_plan(scene::VfsAssetCache& cache, const SpacePopulation* hardpoints = nullptr);
    // Space: re-plans the attached effects over the composed population
    // scene with its hardpoint states and has the provider follow (#136).
    [[nodiscard]] bool sync_space_attached(Node3D& host, SpacePopulation& population);
    // The report's populate.attached_effects for the current plan.
    [[nodiscard]] SpacePopulation::AttachedEffects space_attached_effects() const;
    // Binds one Player per relevant placement to its corpus-named idle clip.
    // Admitted records become owners; bind-hidden-bone records are only
    // watched. A placement without a usable clip keeps the static path.
    template <class Candidates> void bind_attached_clips(const Candidates& candidates) {
        for (const auto& candidate : candidates) {
            const std::uint64_t ordinal = candidate.placement->scene_ordinal;
            const auto relevant = [ordinal](const particles::MapEffectRecord& record) {
                return record.scene_ordinal == ordinal
                    && (record.status == particles::MapEffectStatus::admitted
                        || record.cause == particles::MapEffectCause::hidden_bone);
            };
            if (std::none_of(attached_plan.records.begin(), attached_plan.records.end(), relevant)) continue;
            AttachedClip clip;
            clip.placement = candidate.placement;
            const std::string& path = candidate.placement->idle_animation;
            if (candidate.placement->idle_animation_status != "corpus_naming_observed" || path.empty()) {
                clip.status = "clip_absent";
                clip.detail = "idle_animation_status is " + candidate.placement->idle_animation_status;
            } else if (auto decoded = assets::load_animation(*filesystem, path); !decoded) {
                clip.status = "clip_decode_failed";
                clip.detail = core::format_diagnostic(decoded.error());
            } else if (auto player = animation::Player::create(*candidate.model, &decoded.value()); !player) {
                clip.status = "clip_binding_failed";
                clip.detail = core::format_diagnostic(player.error());
            } else if (auto exact = particles::map_owner_sample(player.value(), 0); !exact) {
                // The owner clock needs an integral frame rate (exact n/30 s).
                clip.status = "clip_rate_unsupported";
                clip.detail = core::format_diagnostic(exact.error());
            } else {
                clip.status = "bound";
                const std::size_t clip_index = attached_owners.clips.size();
                attached_owners.clips.push_back({ordinal,
                    std::make_shared<const animation::Player>(std::move(player.value()))});
                for (std::size_t index = 0; index < attached_plan.records.size(); ++index) {
                    const particles::MapEffectRecord& record = attached_plan.records[index];
                    if (!relevant(record)) continue;
                    const std::size_t bone = candidate.model->proxies[record.proxy_ordinal].bone;
                    if (record.status == particles::MapEffectStatus::admitted) {
                        attached_owners.owned.push_back({index, clip_index, bone,
                            candidate.placement->transform->matrix});
                    } else {
                        attached_owners.watched.push_back({index, clip_index, bone});
                    }
                }
            }
            attached_clips.emplace(ordinal, std::move(clip));
        }
        // One drain generation of headroom per owner, inside the budget the
        // admission plan was given; otherwise fail closed with no owner.
        std::vector<std::size_t> capacities;
        for (const auto& owned : attached_owners.owned) {
            capacities.push_back(attached_plan.records[owned.plan_index].capacity);
        }
        const auto headroom = particles::map_owner_headroom(capacities, particles::map_owner_max_draining);
        if (!headroom || !particles::map_owner_capacity_fits(
                attached_plan.allocated_capacity, *headroom, attached_budget)) {
            attached_animation_failure = "drain_headroom_exhausted: admitted attached capacity "
                + std::to_string(attached_plan.allocated_capacity) + " plus drain headroom "
                + (headroom ? std::to_string(*headroom) : std::string("(overflow)"))
                + " exceeds the attached budget " + std::to_string(attached_budget);
            attached_owners = {};
            return;
        }
        attached_drain_headroom = *headroom;
        attached_owners.live_capacity_limit = attached_plan.allocated_capacity + *headroom;
    }
    std::uint64_t particle_changed_outside{};
    // Idle-clip owners and static placements accounted empty at capture.
    std::size_t particle_owners_empty{};
    std::size_t particle_placements_empty{};
    std::size_t particle_placements_outside_view{};
    std::size_t particle_placements_subpixel_heat{};
    std::size_t particle_placements_hidden{}; // behind scenery, while the same effect shows at another point
    bool particle_evidence_verified{};
    std::size_t particle_rids_after_release{};
    std::size_t particle_resources_after_release{};
    std::size_t particle_rids_at_capture{};
    std::size_t particle_resources_at_capture{};
    std::size_t particle_fog_consumers_at_capture{};
    std::size_t particle_fog_consumers_after_release{};
    bool particle_fog_bound_at_capture{};
    void release_particles();
    std::shared_ptr<const data::Catalog> catalog;
    std::optional<scene::Scene> scene;
    std::uint64_t renderer_assets{};
    std::uint64_t surfaces_uploaded{};
    std::uint64_t surfaces_unsupported{};
    std::uint64_t surfaces_failed{};
    std::uint64_t unit_instances{};
    std::size_t removed_land_placements{}; // #6144: scene placements the live land start removed
    std::size_t session_owned_land_placements{}; // #6992: marker placements the session draws as owned pads and structures
    std::uint64_t skinned_instances{};
    std::string first_surface_failure;
    // #32 team colour: a colorizing surface is uploaded once per team colour
    // its placements need, with Colorization bound to that colour.
    std::uint64_t team_colour_variants{};
    std::map<std::string, std::uint64_t> team_colour_by_status;
    std::map<std::string, std::array<std::uint8_t, 3>> team_colour_factions;
    // #32 unit idle clips: a drawn placement whose corpus-named idle clip
    // binds plays it on its skinned instances. #157: each placement plays its
    // clip by the retail rule (idle_clips.hpp) from its own start frame. The
    // clock is the particle owners' (sample n at frame n + 1, held after the
    // last particle frame, plus --eawr-map-idle-offset) so captures are
    // deterministic; the live view runs it on real time and never holds.
    struct AnimatedInstance final {
        sim::EntityId entity{};
        sim::AssetId asset{};
        std::size_t idle{};  // index into idle_placements
    };
    std::vector<std::shared_ptr<const animation::Player>> unit_clips;
    std::vector<IdlePlacement> idle_placements;
    std::vector<AnimatedInstance> animated_instances;
    std::vector<sim::AssetId> effect_clock_assets;
    std::optional<std::uint32_t> effect_sample;
    std::map<std::string, std::uint64_t> unit_clip_status;
    // Object id -> its bound clip, playback and placement count, for the report.
    struct IdleObject final {
        std::string clip;
        animation::IdlePlayback playback{};
        std::uint64_t placements{};
    };
    std::map<std::string, IdleObject> idle_objects;
    // Object id -> the Idle_Anim_00_Rate_Mod text that did not parse (rate 1 kept).
    std::map<std::string, std::string> idle_rate_rejected;
    std::uint64_t idle_sample_failures{};
    double idle_clock_seconds{};
    std::uint64_t units_animated{};
    std::optional<std::uint32_t> unit_sample;
    [[nodiscard]] bool fail_ready(std::string message);
    void parse_ready_arguments(std::string& lighting_argument, std::string& shadows_argument, std::string& environment_argument, std::string& bloom_argument, std::string& fog_argument_error);
    [[nodiscard]] bool configure_ready_options(std::string& lighting_argument, std::string& shadows_argument, std::string& environment_argument, std::string& bloom_argument, std::string& fog_argument_error);
    // With `defer_placement_catalog` and shared content, the object type catalog (a resolve of every object) is left empty here:
    // the map worker builds it before it reads the map (the load step that joins the worker is the first to use it).
    [[nodiscard]] bool mount_ready_content(godot::Node3D& host, assets::ObjectTypeCatalog& placement_catalog, std::string& catalog_failure,
                                           bool defer_placement_catalog = false);
    [[nodiscard]] bool configure_ready_camera(Node3D& host, const assets::Map& map, const terrain::Mesh& mesh, const assets::Vec3f& minimum, const assets::Vec3f& maximum);
    [[nodiscard]] bool activate_land_camera(Node3D& host, const assets::Map& map, eawr::viewer::MapCameraSource source);
    [[nodiscard]] bool prepare_ready_particles(Node3D& host, const assets::Map& map);
    [[nodiscard]] bool ready_space(Node3D& host, const assets::Map& map,
                                   const assets::ObjectTypeCatalog& catalog, const std::string& catalog_failure,
                                   const EnqueueLoadStep& enqueue = {});
    [[nodiscard]] bool finish_ready_space(bool ready);
    // At the end of a battle's load: gives back the objects the load merged in the catalog's cache.
    void release_resolved_xml();
    std::vector<data::ResolvedId> resolved_xml_dropped; // what it gave back, written by the worker
    std::future<void> resolved_xml_release; // its end waits for the worker
    void install_land_move_trace_log();
    [[nodiscard]] bool ready_land_population(const assets::Map& map, std::vector<sim::RenderInstance>& instances,
                                             sim::AssetId& next_asset, sim::EntityId& next_entity,
                                             std::optional<assets::Vec3f> land_fog_rgb);
    [[nodiscard]] std::string terrain_material_program() const;
    void record_terrain_slots(const terrain::Mesh& mesh);
    [[nodiscard]] bool upload_terrain_surface(const terrain::Mesh& mesh, const terrain::Chunk& chunk,
                                             const terrain::Surface& surface, const MaterialDescription& terrain_material,
                                             const assets::Texture& unused_texture, std::vector<sim::RenderInstance>& instances,
                                             sim::AssetId& next_asset, sim::EntityId& next_entity);
    [[nodiscard]] bool upload_terrain_surfaces(const terrain::Mesh& mesh, const MaterialDescription& terrain_material,
                                              const assets::Texture& unused_texture, std::vector<sim::RenderInstance>& instances,
                                              sim::AssetId& next_asset, sim::EntityId& next_entity);
    void compose_skydome(const assets::Map& map, const assets::ObjectTypeCatalog& catalog,
                         const std::string& catalog_failure, const land_look::TextureLookup& lookup_texture,
                         sim::AssetId& next_asset, sim::EntityId& next_entity, std::vector<sim::RenderInstance>& instances);

    void pose_units(std::uint32_t sample);
    // Render-basis bounds of each drawn placement, for the attributable
    // coverage check.
    struct Bounds final {
        std::array<float, 3> minimum{};
        std::array<float, 3> maximum{};
        bool casts_shadow{true};
        std::vector<sim::EntityId> shadow_pieces; // its shadow meshes, when these cast
        bool left_out{}; // one of them was left out of the picture with shadows (DEV-64)
    };
    std::vector<Bounds> unit_bounds;
    std::optional<GodotRenderer::CasterReachStats> far_casters; // as they stood in that picture
    // The picture called `name` was just taken: when it is the one with shadows, which casters did it leave out?
    void note_left_out_casters(const std::string& name);
    std::optional<lighting::caster_reach::Ground> caster_ground; // of a land map: only what stands near the ground in view casts (DEV-64)
    terrain::GroundHeights shadow_ground; // for measure_shadows, of a still picture with shadows only
    std::shared_ptr<const sim::RenderSnapshot> terrain_snapshot;
    std::vector<std::byte> populated_png;
    std::string terrain_only_capture_hash;
    std::uint32_t comparison_frames{};
    std::uint64_t units_projected{};
    std::uint64_t units_with_coverage{};
    std::uint64_t units_expected_hidden{};
    std::uint64_t units_expected_visible{};
    bool fog_unit_submissions_verified{};
    std::uint64_t changed_inside_pixels{};
    std::uint64_t changed_outside_pixels{};
    std::uint64_t outside_pixels{};
    bool unit_evidence_verified{};

    // P1-04 lighting.
    lighting::Policy policy{lighting::Policy::off};
    bool shadows{};
    std::string environment_choice{"default"};
    // #201: --eawr-bloom <on|off> (default on). On, the scene blooms with
    // environment 0's parameters, or the loader defaults for a map without an
    // environment record.
    bool bloom{true};
    // #307: the default bloom was left off because the lighting policy is off.
    bool bloom_skipped_unlit{};
    std::optional<lighting::bloom::SceneBloom> scene_bloom;
    // The renderer took it (a RenderingDevice backend), so the main capture blooms.
    bool scene_bloom_applied{};
    // --eawr-environment-record N (#225): the TED environment record the land
    // view uses, an index into the map's environment list. Retail draws one per
    // battle at random (R-SEL-03); an eye check picks the one a retail capture
    // drew. It selects the skydome and, with --eawr-environment map, the
    // lighting, shadow colour and wind. Default 0; a space map takes only 0.
    // `battle` instead of a number, and a land battle started from the menus: the record the battle itself drew.
    std::optional<std::uint32_t> environment_record_argument;
    bool battle_light{};
    // The map's records, kept for a change of light in a land battle (R-SEL-06..08), and which one is drawn.
    std::vector<assets::EnvironmentDescriptor> land_lights;
    lighting::LightChange light_change;
    std::uint64_t light_changes{};
    std::uint32_t drawn_light{}; // the battle's draw, before a record that cannot be read is passed over
    land_look::TextureLookup cloud_texture_lookup;
    // --eawr-environment-change <tick>:<record>: a test's script call, made once at that battle tick.
    std::optional<std::pair<std::uint64_t, std::uint32_t>> light_change_test;
    // Reads the record's lights and fog and, `with_sky_motion`, its wind and clouds. False and nothing changed for a record
    // whose lights cannot be read.
    [[nodiscard]] bool read_light(const assets::EnvironmentDescriptor& record, bool with_sky_motion);
    void choose_start_light(const assets::Map& map);
    void change_light(std::uint32_t record, bool with_sky_motion);
    std::uint32_t environment_record{};
    std::string environment_record_name;
    lighting::Environment environment{lighting::alo_viewer_default_environment()};
    // #147 foliage wind: the environment record's wind with
    // --eawr-environment map (R-WX-01), none otherwise (the scene default).
    // Tree.fx and Grass.fx surfaces bend under it on the effect clock that
    // pose_units hands every other moving surface (W-09).
    std::optional<lighting::wind::EnvironmentWind> wind;
    float wind_clock_seconds{};
    std::uint64_t wind_tree_surfaces{};
    std::uint64_t wind_grass_surfaces{};
    std::uint64_t wind_widened_placements{};
    // The map's cloud shadows (docs/behaviour/map-cloud-layer.md): the same record's layer and the mounted effects that read
    // it. Both empty without --eawr-environment map or without a usable texture; then nothing is darkened.
    std::optional<lighting::CloudLayer> cloud_layer;
    std::optional<lighting::EffectCloudReaders> cloud_readers;
    float cloud_clock_seconds{};
    std::uint64_t cloud_clock_frames{}; // the admitted battle frames already in it
    void set_up_cloud_layer(const land_look::TextureLookup& lookup);
    void change_cloud_layer(lighting::CloudLayer next);
    void advance_clouds();
    void advance_wind(std::uint32_t sample);
    GodotRenderer::LightingState configured_lighting;
    GodotRenderer::LightingState other_lighting;
    bool skydome_casts_shadows{true};
    std::vector<std::string> models_without_shadow_mesh;  // placed scenery models that cast no shadow
    std::vector<std::string> models_casting_from_shadow_mesh; // the shadow mesh casts, not what is seen
    struct Phase final {
        std::string name;
        std::function<void(State&)> apply;
        bool terrain_only{};
        bool started{};
    };
    std::deque<Phase> phases;
    std::map<std::string, std::vector<std::byte>> captures;
    // #201: the name of the configured frame the comparisons attribute
    // against. Bloom spreads light past what drew it, so with bloom the
    // comparison phases render without it, after a "bloom_off" phase that
    // redraws the configured scene without bloom; the main capture keeps it.
    [[nodiscard]] std::string configured_frame() const {
        return captures.contains("bloom_off") ? "bloom_off" : "configured";
    }
    std::map<std::string, std::string> capture_hashes;
    std::uint64_t shadow_regions{};
    std::uint64_t shadow_region_pixels{};
    double shadow_region_luminance_on{};
    double shadow_region_luminance_off{};
    double shadow_control_luminance_on{};
    double shadow_control_luminance_off{};
    std::uint64_t shadow_hull_pixels{};
    std::uint64_t shadow_hull_darkened{};
    std::uint64_t shadow_control_pixels{};
    std::uint64_t shadow_control_darkened{};
    std::string shadow_criterion;
    std::string shadow_evidence_status{"not_requested"};
    struct PolicyLuminance final {
        double mean{};
        double saturated_fraction{};
        std::uint64_t pixels{};
    };
    std::map<std::string, PolicyLuminance> policy_luminance;
    std::string policy_evidence_status{"not_requested"};

    std::shared_ptr<const sim::RenderSnapshot> snapshot;
    std::uint32_t frame{};
    std::chrono::steady_clock::time_point timing_start{};
    double timed_seconds{};
    void record_frame_trace(double delta, const core::tick_profile::Recording& ui_recording);
    void update_attract_camera(double delta, const std::optional<int>& finished);
    // The tether (TT-7) and a script's camera scroll (OPC-20: one step per call). Only finalize_camera calls it, so that each runs
    // once per frame (#9892).
    bool step_player_camera();
    bool update_follow_camera(const std::optional<int>& finished);
    [[nodiscard]] bool advance_map_camera(double delta);
    [[nodiscard]] std::optional<int> process_comparison_capture();
    [[nodiscard]] std::optional<int> draw_map_frame(double delta);
    [[nodiscard]] std::optional<int> capture_map_frame();
    std::string capture_hash;
    // The final read-back's size, reported beside the camera identity.
    std::optional<std::array<std::uint32_t, 2>> capture_size;
    float inside_coverage{};
    float outside_coverage{};
    bool evidence_verified{};
    bool completed{};
    std::string status{"failed"};
    std::string failure;

    [[nodiscard]] bool write_report() const;
    void write_report_scene(std::ostream& output) const;
    void write_report_lighting(std::ostream& output) const;
    void write_report_fog(std::ostream& output) const;
    void write_report_population(std::ostream& output) const;
    void write_report_camera(std::ostream& output) const;
    void write_report_effects(std::ostream& output, std::uint64_t particle_allocation, std::uint64_t particle_live_at_capture) const;

    [[nodiscard]] bool verify_capture(const CaptureResult& capture);
    [[nodiscard]] bool verify_unlocked_capture(const CaptureResult& capture);
    struct PlacementComposition;
    [[nodiscard]] bool prepare_live_population(Node3D& host, const assets::Map& map, std::optional<eawr::viewer::MapCameraSource>& space_camera_source, std::vector<std::uint32_t>& session_records, const EnqueueLoadStep* queue);
    // Set when an attract load has run the live-population sections as steps and re-enters ready_space.
    bool live_population_prepared{false};
    bool space_finalize_pending{};
    [[nodiscard]] SpacePopulateHook make_population_hook();
    void expect_battle_memory(const BattleFiles& files);
    void note_battle_picture() const; // what the main view holds, once the battle has drawn
    // The picture targets, light lists and shadow map of the main view with these settings.
    [[nodiscard]] std::uint64_t battle_picture_bytes(const RenderSettings& settings, std::uint32_t width, std::uint32_t height) const;
    BattleMemoryHold battle_memory;
    void collect_capture_variants(scene::VfsAssetCache& cache, PlacementComposition& work);
    void collect_placement_colours(PlacementComposition& work);
    void upload_placement_surfaces(scene::VfsAssetCache& cache, PlacementComposition& work, sim::AssetId& next_asset, float wind_speed);
    void compose_placement_instances(scene::VfsAssetCache& cache, PlacementComposition& work, std::vector<sim::RenderInstance>& instances, sim::EntityId& next_entity);
    [[nodiscard]] bool compose_placements(const assets::Map& map,
        std::vector<sim::RenderInstance>& instances, sim::AssetId& next_asset,
        sim::EntityId& next_entity, std::optional<assets::Vec3f> land_fog_rgb);
    [[nodiscard]] bool verify_units(const std::vector<std::byte>& populated,
        const std::vector<std::byte>& terrain_only);
    void write_attached_owner(std::ostream& output, std::size_t index,
        const particles::MapEffectRecord& record) const;
    [[nodiscard]] bool verify_particles(const std::vector<std::byte>& with_effects,
        const std::vector<std::byte>& without_effects);
    [[nodiscard]] bool fog_can_reveal(const Bounds& bounds) const;
    [[nodiscard]] std::array<float, 2> project(const std::array<float, 3>& point) const;
    [[nodiscard]] GodotRenderer::LightingState lighting_state(lighting::Policy which, float max_distance) const;
    [[nodiscard]] std::vector<std::uint8_t> unit_mask(int32_t width, int32_t height) const;
    void measure_shadows();
    void measure_policies();
    [[nodiscard]] std::optional<int> finish();
    void camera_selftest_tick();
    void free_selftest_tick();
    // Reads and hashes the map camera config and its bindings, and loads the
    // mode's constants from the effective VFS. Empty `failure` on success.
    [[nodiscard]] std::optional<eawr::viewer::MapCameraSource> load_map_camera(
        camera::Mode mode, std::string& failure, const eawr::viewer::MapCameraConfig* generated = nullptr) const;
    // #5355 (TP-MP06): the shared battle speed line: who changed it (five presentation seconds) and, while it is not 1x,
    // what really runs. Presentation only; the label is written only when the notice text changed.
    godot::Control* speed_notice{};
    godot::Control* cheats_marker{}; // DC-4 #8372: the "CHEATS" label shown once the battle used debug commands
    void update_cheats_marker();
    // #10014: the debug ID viewer. A small label at the pointer names the hovered unit or structure: `#<id> <type> (<faction>)`, the
    // id `kill <id>` and `selected` use. Built on the first hover that may show it; nothing exists before that. The copy chord (Ctrl+Shift+C, a key press) copies the id.
    // #10137: `debug_ids_on` is the console's switch of this battle: off until typed, never saved.
    bool debug_ids_on{};
    godot::Control* debug_id_label{};
    bool debug_id_copy_requested{}; // set by MapMode::input on the chord, taken by update_debug_id_label
    void update_debug_id_label();
    presentation::ui::SharedSpeedNotice speed_notice_text;
    void update_speed_notice(bool running, const LanView& lan, const std::optional<platform::TacticalFeed::AgreedPacing>& agreed);
    std::string shown_child_pause_notice; // #6276: skip unchanged child pause label writes
};

} // namespace eawr::presentation::godot_backend
