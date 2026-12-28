#pragma once

#include "attract_runner.hpp"
#include "battle_cursor.hpp"
#include "camera_input.hpp"
#include "effect_mode.hpp"
#include "font_mode.hpp"
#include "galactic/galactic_mode.hpp"
#include "input_routing_mode.hpp"
#include "lan_lobby_mode.hpp"
#include "map_mode.hpp"
#include "front_end_mode.hpp"
#include "options_mode.hpp"
#include "skirmish_setup_mode.hpp"
#include "ui_gallery_mode.hpp"
#include "shader_probe_mode.hpp"
#include "unit_mode.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/stop_thread.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/camera/camera.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/presentation/ui/input_routing.hpp"
#include "eawr/presentation/ui/build_label.hpp"
#include "eawr/sim/snapshot.hpp"

#include <iosfwd>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>

#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace eawr::presentation::godot_backend {

struct SavedBattlePreparation;
class EawrConsoleOverlay;

class ViewerHost final : public godot::Node3D {
    GDCLASS(ViewerHost, godot::Node3D)

public:
    ViewerHost();
    ~ViewerHost() override;

    // CPU-only engine test seam; uses the production prewarm array builder.
    static godot::Dictionary prewarm_mesh_layout(bool skinned);

    void _ready() override;
    void _process(double delta) override;
    // Engine input and lifecycle callbacks (UI-07 #304, docs/ui/ui-layer.md
    // §3.3). The GUI sees every event before the world: _input only takes the
    // pointer while the world holds a button (a drag keeps its motion and
    // release over the HUD), and _unhandled_input hands what the GUI left to
    // the world through the routing policy (modal dialogs and a focused edit
    // box block it). The world routes only to the explicit opt-in tactical
    // interaction (`--eawr-camera-interactive`), a map mode's camera or the
    // routing self-test; every other mode, including the frozen #22 fixed
    // capture, drops them unread.
    void _input(const godot::Ref<godot::InputEvent>& event) override;
    void _unhandled_input(const godot::Ref<godot::InputEvent>& event) override;
    void _notification(int what);

protected:
    static void _bind_methods();

private:
    struct Options;
    void read_host_options(const godot::PackedStringArray& arguments);
    bool configure_preview_render_overrides(const godot::PackedStringArray& arguments);
    void apply_preview_render_overrides();
    static void write_window_title(const std::string& title);
    void reapply_window_title();
    void apply_window_icon();
    eawr::presentation::ui::OwnedTitle window_title_;
    // The settings file whose sibling keeps this player's window place (#8382); empty for evidence runs.
    std::optional<std::filesystem::path> window_memory_settings_;
    void record_render_categories();
    std::optional<int> preview_vsync_;
    std::optional<int> preview_max_fps_;
    void ready_battle_setup();
    void begin_front_end_startup();
    unsigned startup_splash_frames_{};
    bool startup_splash_pending_{};
    bool ready_requested_mode();
    void ready_replay_scene();
    void process_campaign_frame(const double delta);
    void process_battle_frame(const double delta);
    void process_battle_setup_frame();
    void process_camera_exercise_frame(const double delta);
    void process_atlas_exercise_frame();
    void process_renderer_exercise_frame();
    void process_replay_frame();
    // Presentation-only screen-space atlas overlay. It owns its own canvas
    // RIDs and never contributes to the 3D scenario or the material routes.
    struct AtlasOverlay;
    // Presentation-only tactical camera exercise. It resolves the XML-sourced
    // camera model at one zoom and applies it to this run's capture camera. It
    // deliberately never touches the frozen P1-01 fixed-capture framing.
    struct TacticalCameraRun;
    // Opt-in P1-09 interaction on top of the tactical camera run. It owns a
    // separate interactive camera and never writes capture_camera_. It also
    // hosts the project-authored free-flight camera, entered by toggle.
    struct CameraInteraction;
    // Opt-in exploratory MC-50 Hull preview only: selection identity,
    // bounds-fitted framing and capture evidence.
    struct ModelPreview;
    bool load_scene();
    bool load_replay();
    bool start_renderer_runtime_exercise(const std::shared_ptr<GodotShaderCache>& shaders);
    bool start_atlas_overlay();
    bool start_tactical_camera();
    bool start_camera_interaction();
    void publish_camera_viewport(float width, float height);
    void on_viewport_size_changed();
    void on_map_viewport_size_changed();
    // CU-15: the front end's pointer is the game's own art too (POINTER_NORMAL), at the player's pointer size.
    void service_menu_pointer(double delta);
    void on_startup_viewport_size_changed();
    void on_skirmish_start();
    void on_battle_frame_drawn();
    void on_setup_frame_drawn();
    // The world layer, then the camera: #82's selection and orders go before
    // the camera path here.
    void route_world_input(const godot::Ref<godot::InputEvent>& event);
    // DC-2 (#8371): the developer console. Nothing exists until the first open (no overlay node, no bridge, no
    // process callback); closed, the cost is one key-event check against the cached console key in _input.
    struct ConsoleBridge;
    [[nodiscard]] bool console_toggle_pressed(const godot::Ref<godot::InputEvent>& event);
    void refresh_console_settings();
    void open_console();
    // A text control took keyboard focus: held camera keys are cancelled, as
    // on a window focus loss, so none keeps moving while the user types.
    void on_gui_focus_changed(godot::Control* control);
    // A modal dialog opened or closed since the last call: the world's pointer capture is
    // released and its held input cancelled (ModalHoldGuard). Runs before every event and
    // every frame, so a hold never outlives the edge by an event or a frame.
    void sync_modal_holds();
    void cancel_held_world_input();
    [[nodiscard]] bool step_camera_interaction(double delta);
    // Free flight inside the opt-in interaction (schema v2 `free` context).
    [[nodiscard]] bool toggle_free_camera();
    [[nodiscard]] bool step_free_camera(
        const eawr::viewer::camera_input::StepIntent& intent, float seconds);
    [[nodiscard]] bool advance_camera_selftest();
    [[nodiscard]] bool verify_atlas_capture(const CaptureResult& capture);
    void release_atlas_overlay();
    bool apply_animation_pose(const std::shared_ptr<const sim::RenderSnapshot>& snapshot);
    [[nodiscard]] bool verify_runtime_capture(const CaptureResult& capture);
    [[nodiscard]] bool verify_draw_capture(const CaptureResult& capture);
    [[nodiscard]] bool verify_preview_capture(const CaptureResult& capture);
    [[nodiscard]] bool write_report(std::string_view status);
    void write_report_camera(std::ostream& output);
    void write_report_scene(std::ostream& output);
    void stop(int exit_code);
    void close_active_modes();
    // The in-game menu's Quit Game (or the campaign score's Main Menu): the running campaign is freed
    // and the front end shows its main menu.
    void leave_campaign_to_menu();
    // #9636: a galactic-mode error never closes the program. The campaign is freed (its last save stays as it was) and the
    // menu the run came from shows the error. False when this run has no menu behind the campaign: the caller then ends.
    [[nodiscard]] bool return_failed_campaign(const std::string& reason);
    // LOAD_CAMPAIGN (WST-95): the running campaign is freed and the campaign a plot named is started through the same
    // launcher the campaign setup screen uses (FrontEndMode::launch_campaign); a refused start shows its reason on the main menu.
    void switch_campaign(const campaign::CampaignSwitchTarget& target);
    // #1923: the skirmish Start shows the battle loading screen, then prepares the battle behind it
    // once the screen has drawn (EawrLoadingScreen::frames).
    void open_skirmish_loading();
    void start_skirmish_battle();
    void fail_skirmish_start();
    std::string queue_saved_battle(const presentation::ui::SavedGameRequest& request);
    std::string queue_saved_battle_checked(const presentation::ui::SavedGameRequest& request);
    void open_saved_battle_loading();
    void start_saved_battle();
    struct PendingBattleSave final {
        std::filesystem::path path;
        std::string map;
        viewer::BattleSaveView view;
        bool from_front_end{};
        bool fresh_front_end{};
        // What the queue step built for this save, for the battle's first load stage (skirmish_prepare.hpp).
        std::shared_ptr<SavedBattlePreparation> prepared;
    };
    std::optional<PendingBattleSave> pending_battle_save_;
    // The campaign prepared ahead of Start (solo_preparation.hpp); every other start cancels it first.
    std::shared_ptr<class SoloPreparation> solo_preparation_;
    void cancel_solo_preparation();
    void cancel_early_preparations(); // the campaign's and the skirmish's: every start but the two screens' own Start
    // The single-player skirmish prepared ahead of Start (skirmish_early_prepare.hpp): offered every setup-screen frame, handed
    // to the battle at Start; any other start, and any screen but the setup screen, cancels it.
    std::shared_ptr<class SkirmishPreparation> skirmish_preparation_;
    std::shared_ptr<struct SkirmishHandoff> pending_early_skirmish_;
    void cancel_skirmish_preparation();
    void offer_skirmish_preparation();
    bool saved_loading_prepared_{};
    bool saved_battle_from_front_end_{};
    // MNU-41: the Load Game page chose a recording; the replay mode takes the window over.
    void start_replay_battle(const UiGalleryMode::ReplayRequest& request, bool interactive);

    std::unique_ptr<Options> options_;
    std::unique_ptr<ConsoleBridge> console_bridge_;
    EawrConsoleOverlay* console_{};
    std::int64_t console_key_code_{};
    bool console_enabled_{true};
    std::uint64_t console_settings_generation_{~std::uint64_t{}};
    std::string active_content_profile_{"remake"};
    // `--eawr-map` is a self-contained mode that owns its own renderer and
    // frame loop; this host only parses the option and hands over.
    std::unique_ptr<MapMode> map_mode_;
    // Makes the left battle's resolved XML objects again beside its teardown and the setup screen, for the next Start.
    // The next one, or the host's end, stops and joins it.
    std::shared_ptr<struct XmlRebuild> xml_rebuild_;
    void remake_battle_xml(); // before the battle goes
    std::unique_ptr<SkirmishSetupMode> skirmish_setup_;
    // `--eawr-front-end`: the menus in front of skirmish_setup_ (which it shares its load with).
    std::unique_ptr<FrontEndMode> front_end_;
    // CU-15: the menus' pointer (decoded a step per frame once the setup content is mounted; it yields to a battle's and the galaxy's).
    std::shared_ptr<const BattleContent> menu_cursor_content_;
    std::deque<LoadStep> menu_cursor_steps_;
    std::unique_ptr<BattleCursor> menu_cursor_;
    godot::Node3D* skirmish_battle_host_{};
    // Owned by skirmish_battle_host_ (freed with it).
    EawrLoadingScreen* skirmish_loading_{};
    std::optional<skirmish::FixtureOptions> pending_start_;
    bool skirmish_preparing_{};
    bool skirmish_preparing_land_{};
    // `--eawr-effect` is likewise self-contained and parses its own options.
    std::unique_ptr<EffectMode> effect_mode_;
    // `--eawr-unit` (P1-03 whole-unit animation strips) is self-contained too.
    std::unique_ptr<UnitMode> unit_mode_;
    // `--eawr-shader-probe` (#3824 translator ON/OFF route table) is self-contained and draws nothing.
    std::unique_ptr<ShaderProbeMode> shader_probe_mode_;
    // `--eawr-fonts` (UI-05 font cache and UI-F3 samples) is self-contained too.
    std::unique_ptr<FontMode> font_mode_;
    // `--eawr-ui-gallery` (UI-06 kit controls and catalogue dialogs) is self-contained too.
    std::unique_ptr<UiGalleryMode> ui_gallery_mode_;
    // `--eawr-lan-lobby` (the LAN lobby and staging screens, #2940) is self-contained too.
    std::unique_ptr<LanLobbyMode> lan_lobby_mode_;
    // `--eawr-galactic` (the galactic mode skeleton) is self-contained too.
    std::unique_ptr<GalacticMode> galactic_mode_;
    // The last switched-away campaign's session being destroyed beside the next load; the next switch or exit joins it.
    core::jthread retired_campaign_;
    // The front end's campaign start puts the mode under this node; it goes with the mode.
    godot::Node3D* galactic_host_{};
    // `--eawr-options` (the options screen, #2927) is self-contained too.
    std::unique_ptr<OptionsMode> options_mode_;
    // #10044: the C preview takes every pointer move as its own event (BCAM-33), not one merged sum per frame.
    bool preview_unaccumulated_{};
    // `--eawr-attract` (the main-menu demo battle, #2937) is self-contained too.
    std::unique_ptr<AttractRunner> attract_runner_;
    // `--eawr-input-routing` (UI-07 routing self-test) is self-contained too.
    std::unique_ptr<InputRoutingMode> input_routing_mode_;
    // Mouse buttons the world pressed and has not released yet.
    presentation::ui::WorldPointerCapture world_capture_;
    presentation::ui::PanWheel pan_wheel_;
    presentation::ui::ModalHoldGuard modal_holds_;
    std::unique_ptr<AtlasOverlay> atlas_overlay_;
    std::unique_ptr<TacticalCameraRun> tactical_camera_;
    std::unique_ptr<CameraInteraction> camera_interaction_;
    std::unique_ptr<ModelPreview> model_preview_;
    std::unique_ptr<GodotRenderer> renderer_;
    assets::Model model_;
    assets::Animation animation_;
    std::optional<animation::Player> animation_player_;
    std::optional<animation::Pose> animation_pose_;
    assets::Texture texture_;
    MaterialDescription material_;
    FixedCamera capture_camera_;
    std::vector<std::shared_ptr<const sim::RenderSnapshot>> snapshots_;
    std::shared_ptr<const sim::RenderSnapshot> fixed_capture_snapshot_;
    std::vector<std::shared_ptr<const sim::RenderSnapshot>> runtime_lifecycle_snapshots_;
    std::string scene_hash_;
    std::string replay_hash_;
    std::string capture_hash_;
    std::string selected_model_path_;
    std::string selected_model_hash_;
    std::string selected_texture_path_;
    std::string selected_texture_hash_;
    std::string selected_animation_path_;
    std::string selected_animation_hash_;
    std::string selected_program_;
    float animation_time_seconds_{};
    std::string status_message_;
    std::uint64_t frame_{};
    std::uint64_t runtime_scene_switches_{};
    bool completed_{};
    bool runtime_exercise_{};
    bool runtime_capture_verified_{};
    bool runtime_overlap_verified_{};
    bool runtime_post_dependency_verified_{};
    bool runtime_failed_upload_clean_{};
    bool runtime_shutdown_resources_empty_{};
    bool animation_capture_verified_{};
    bool atlas_overlay_verified_{};
    bool tactical_camera_verified_{};
    bool skin_palette_bound_{};
};

} // namespace eawr::presentation::godot_backend
