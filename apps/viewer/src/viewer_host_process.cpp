#include "picture_retry_viewport.hpp"
#include "render_profile_viewport.hpp"
#include "campaign_failure_report.hpp"
#include "console_overlay.hpp"
#include "root_resize_settle.hpp"
#include "viewer_host_internal.hpp"
#include "lan_match.hpp"
#include "loading_screen.hpp"
#include "viewer_mounted_mods.hpp"
#include "audio_output.hpp"
#include "startup_trace.hpp"
#include "startup_window.hpp"
#include "settings_store.hpp"
#include "gpu_memory_trace.hpp"
#include "ui/input_routing.hpp"
#include "polled_pointer.hpp"
#include "galactic/galactic_launch_options.hpp"
#include "galactic/gc_setup_memory.hpp"
#include "no_fog_option.hpp"
#include "viewer_profile_arguments.hpp"
#include "skirmish_save_hints.hpp"
#include "battle_content.hpp" // include-guard: keep -- preflight accesses the mounted filesystem and catalog
#include "skirmish_prepare.hpp"
#include "skirmish_early_prepare.hpp"
#include "lobby_early_prepare.hpp"
#include "viewer_log_path.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/net/galactic_lobby.hpp"
#include "eawr/platform/saved_games.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/presentation/ui/skirmish_setup.hpp"
#include "eawr/units/simulation_model.hpp"
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/image.hpp>
#include <cstdlib>

namespace eawr::presentation::godot_backend {

namespace {

[[nodiscard]] bool write_capture(
    const std::filesystem::path& path,
    const std::span<const std::byte> bytes,
    std::string& failure) {
    if (bytes.empty()) {
        failure = "renderer returned an empty capture";
        return false;
    }
    if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
        failure = "capture exceeds the platform write limit";
        return false;
    }
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
        std::error_code error;
        std::filesystem::create_directories(parent, error);
        if (error) {
            failure = "capture output directory could not be created";
            return false;
        }
    }
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        failure = "capture output could not be opened";
        return false;
    }
    output.write(
        reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (!output) {
        failure = "capture output could not be written completely";
        return false;
    }
    return true;
}
} // namespace

void ViewerHost::open_skirmish_loading() {
    const skirmish::SetupMap* map = skirmish_setup_->map(*pending_start_->map);
    auto* screen = memnew(EawrLoadingScreen);
    EawrLoadingScreen::Options screen_options;
    screen_options.content = skirmish_setup_->content();
    screen_options.map_path = *pending_start_->map;
    if (pending_start_->domain == sim::tactical::BattleDomain::land)
        screen_options.battle = presentation::ui::LoadingBattle::land;
    if (map != nullptr) {
        screen_options.context_name = map->context_name;
        screen_options.map_name = map->display_name.empty() ? map->name : map->display_name;
    }
    if (!screen->build(*skirmish_battle_host_, std::move(screen_options))) {
        // The battle still starts, behind the HUD's own Begin (WBF-10).
        UtilityFunctions::printerr(String::utf8(("EAWR loading screen: " + screen->failure()).c_str()));
        memdelete(screen);
        return;
    }
    skirmish_loading_ = screen;
}

void ViewerHost::leave_campaign_to_menu() {
    UtilityFunctions::print("EAWR campaign left for the main menu");
    world_capture_.clear();
    galactic_mode_->close();
    galactic_mode_.reset();
    if (galactic_host_) {
        remove_child(galactic_host_);
        memdelete(galactic_host_);
        galactic_host_ = nullptr;
    }
    front_end_->return_to_main_menu();
}

bool ViewerHost::return_failed_campaign(const std::string& reason) {
    // A run that leaves a report or capture for a harness keeps the exit code those tools read.
    if (!galactic_host_ || !options_ || !options_->capture_path.empty()) return false;
    const bool lobby = !front_end_ && skirmish_setup_ && skirmish_setup_->gc_acceptance_directory().empty();
    if (!front_end_ && !lobby) return false;
    constexpr std::string_view headline = "The campaign stopped with an error.";
    const std::string shown = reason.empty() ? std::string("The campaign stopped with an error.") : reason;
    if (front_end_) {
        // #12201: closing makes the campaign's report final; the menu's exit writes the front end's over the same path.
        galactic_mode_->close();
        if (const auto error = keep_campaign_failure_report(galactic_mode_->report_path()))
            UtilityFunctions::printerr("EAWR failed campaign's report could not be kept: ", "error code ", error.value());
        leave_campaign_to_menu();
        front_end_->show_refusal(shown, std::string(headline));
        return true;
    }
    // The lobby the campaign was started from: the same return a finished battle takes.
    world_capture_.clear();
    galactic_mode_->close();
    galactic_mode_.reset();
    remove_child(galactic_host_);
    memdelete(galactic_host_);
    galactic_host_ = nullptr;
    skirmish_setup_->show_refusal(shown, std::string(headline));
    return true;
}

void ViewerHost::switch_campaign(const campaign::CampaignSwitchTarget& target) {
    UtilityFunctions::print("EAWR campaign switch: ", String::utf8(target.campaign.c_str()), " as ",
        String::utf8(target.faction.c_str()), " at ", String::utf8(target.difficulty.c_str()));
    world_capture_.clear();
    // Freeing the old session takes ~0.6 s; it is stopped, idle and shares only reference-counted data with the next
    // campaign, so it happens beside that campaign's load.
    retired_campaign_ = core::jthread([retired = galactic_mode_->close_for_switch()]() mutable { retired.reset(); });
    galactic_mode_.reset();
    if (galactic_host_) {
        remove_child(galactic_host_);
        memdelete(galactic_host_);
        galactic_host_ = nullptr;
    }
    // The one start path: the staging screen's request. The entry names its faction; the level picks the difficulty entry.
    presentation::ui::CampaignStartRequest request;
    request.campaign = target.campaign;
    request.faction = target.faction;
    request.difficulty = target.difficulty;
    request.handoff_tech = target.tech;
    const auto refusal = front_end_->launch_campaign(request);
    if (!refusal.empty()) {
        front_end_->return_to_main_menu();
        front_end_->show_refusal(refusal, "The campaign could not be started.");
    }
}

void ViewerHost::remake_battle_xml() { start_xml_rebuild(xml_rebuild_, *map_mode_); }

void ViewerHost::start_skirmish_battle() {
    auto selected = std::exchange(pending_start_, std::nullopt);
    const std::string map_path = *selected->map;
    const bool land = selected->domain == sim::tactical::BattleDomain::land;
    // R-SEL-04: every single-player start draws its own random numbers, the map's light among them. Test starts keep the fixed seed.
    if (land && !selected->seed && !options_->skirmish_setup_test) selected->seed = eawr::net::draw_galactic_session_seed();
    gpu_memory_trace.sample("battle_start_from_setup");
    gpu_memory_trace.battle_started();
    map_mode_ = std::make_unique<MapMode>(MapMode::Options{
        .game_root = options_->game_root, .mod_root = options_->mod_root,
        .profile = options_->profile, .map_path = map_path,
        .campaign_briefing_movie = {}, .report_path = options_->report_path,
        .capture_path = options_->skirmish_setup_test ? options_->capture_path.parent_path()
            / (options_->capture_path.stem().string() + ".battle.png") : std::filesystem::path{},
        .populate = true,
        .effect_alt = {}, .effect_lod = {}, .lighting = "sh", .shadows = "on", .environment = "map",
        .interactive = !options_->skirmish_setup_test, .camera_zoom = {}, .setup = std::move(selected),
        .content = options_->cache_content ? skirmish_setup_->content() : nullptr,
        .shaders = skirmish_setup_->shaders(),
        .loading = skirmish_loading_,
        .controller_names = {}, .observer_names = skirmish_setup_->lan_match()
            ? std::vector<std::pair<sim::tactical::PlayerId, std::string>>{}
            : std::vector<std::pair<sim::tactical::PlayerId, std::string>>{{1, skirmish_setup_->local_player_name()}},
        .borrowed_battle = {}, .borrowed_feed = {}, .lan = skirmish_setup_->lan_match(), .replay_input = {},
        .battle_save_input = {}, .battle_save_view = {},
        .battle_load = [this](const presentation::ui::SavedGameRequest& request) { return queue_saved_battle(request); },
        .attract = {}, .early_skirmish = std::exchange(pending_early_skirmish_, nullptr)});
    skirmish_preparing_land_ = land;
    skirmish_preparing_ = true;
    map_mode_->begin_ready(*skirmish_battle_host_);
}

void ViewerHost::fail_skirmish_start() {
    skirmish_preparing_ = false;
    // Every refusal names its cause (the scoring script, the content, the AI scripts, the map, a company or
    // locomotion the authored tables lack ...): the setup screen shows its code and first line (#6816).
    const std::string cause(map_mode_->failure());
    const std::string reason = cause.empty() ? "This battle could not start. Check the map and factions or the run report."
        : skirmish_preparing_land_ ? "The land battle could not start: " + cause : cause;
    map_mode_.reset();
    if (auto lan = skirmish_setup_->lan_match()) lan->cancel();
    remove_child(skirmish_battle_host_);
    memdelete(skirmish_battle_host_);
    skirmish_battle_host_ = nullptr;
    skirmish_loading_ = nullptr;
    skirmish_setup_->show_refusal(reason);
    if (options_->skirmish_setup_test) {
        // A capture run keeps the refusal on screen long enough for the setup's returned picture.
        if (options_->capture_path.empty()) stop(2);
        else { options_->skirmish_setup_refused = true; frame_ = 0; }
    }
}

std::string ViewerHost::queue_saved_battle(const presentation::ui::SavedGameRequest& request) {
    cancel_early_preparations();
    // A save load is a battle load: its phases are reported like a Start press (origin start_pressed), from the
    // activation of the save to the first drawn frame after the first battle step.
    const bool measured = !startup_trace.pending() && (!options_->report_path.empty() || options_->startup_metrics);
    if (measured) startup_trace.begin(true);
    auto refused = queue_saved_battle_checked(request);
    if (measured && !refused.empty()) startup_trace.cancel();
    return refused;
}

std::string ViewerHost::queue_saved_battle_checked(const presentation::ui::SavedGameRequest& request) {
    if (!platform::valid_saved_game_name(request.name)) return "The save name is invalid.";
    auto bytes = platform::read_saved_game_bytes(ViewerPath::utf8(request.directory), request.name);
    if (!bytes) return core::format_diagnostic(bytes.error());
    auto parsed = checkpoint::parse_checkpoint(bytes.value());
    if (!parsed) return core::format_diagnostic(parsed.error());
    // Every refusal below names the build that made the save when that is not the running one.
    const auto refuse = [&](std::string text) {
        const auto note = checkpoint::saved_build_note(parsed.value(), core::build_identity());
        return note.empty() ? text : text + "\n" + note;
    };
    // Refuses a save of another version first: its data identity below differs too, and would blame the mods.
    auto setup = platform::skirmish_save_setup(bytes.value());
    if (!setup) return refuse(core::format_diagnostic(setup.error()));
    const auto content = skirmish_setup_->content();
    if (!content || !content->filesystem || !content->catalog) return "The mounted game data is unavailable.";
    const auto& filesystem = *content->filesystem;
    // The unit tables and the data identity are built once here; the battle's first load stage takes the result below.
    auto built = prepare_saved_battle(content->filesystem, content->catalog, setup.value());
    if (!built) return core::format_diagnostic(built.error());
    auto prepared_battle = std::make_shared<SavedBattlePreparation>(std::move(built).value());
    const auto& prepared = prepared_battle->prepared;
    if (units::content_identity(prepared.tables) != setup.value().content_identity)
        return refuse("This save was made with different game data or mods.");
    if (auto valid = skirmish::validate_replay_identity(setup.value(), prepared.inputs); !valid)
        return refuse(core::format_diagnostic(valid.error()));
    if (parsed.value().header.identities.content != setup.value().content_identity)
        return refuse("The save contains inconsistent game data identities.");
    {
        core::load_profile::Scope live_ai_scope(core::load_profile::Phase::live_ai_validate);
        if (auto valid = platform::validate_live_ai_save(prepared.start, prepared.inputs,
                prepared.tables, filesystem, bytes.value()); !valid)
            return refuse(core::format_diagnostic(valid.error()));
    }
    PendingBattleSave pending;
    pending.path = request.directory / (request.name + ".eawrsave");
    if (options_->cache_content) { // the battle reuses this mounted content only then (see start_saved_battle)
        prepared_battle->save_path = ViewerPath::utf8(pending.path);
        pending.prepared = std::move(prepared_battle);
    }
    pending.map = setup.value().skirmish->map;
    pending.from_front_end = front_end_ && (!map_mode_ || saved_battle_from_front_end_);
    pending.fresh_front_end = front_end_ && !map_mode_;
    if (const auto* hints = parsed.value().find(checkpoint::SectionId::presentation_hints)) {
        if (const auto decoded = viewer::decode_skirmish_save_hints(hints->bytes); decoded)
            pending.view = decoded->view;
    }
    pending_battle_save_ = std::move(pending);
    return {};
}

void ViewerHost::open_saved_battle_loading() {
    if (map_mode_) {
        world_capture_.clear();
        remake_battle_xml();
        map_mode_.reset();
        gpu_memory_trace.battle_released();
        if (skirmish_battle_host_) {
            remove_child(skirmish_battle_host_);
            memdelete(skirmish_battle_host_);
        }
        skirmish_battle_host_ = nullptr;
        skirmish_loading_ = nullptr;
    }
    skirmish_battle_host_ = memnew(Node3D);
    add_child(skirmish_battle_host_);
    auto* screen = memnew(EawrLoadingScreen);
    EawrLoadingScreen::Options screen_options;
    screen_options.content = skirmish_setup_->content();
    screen_options.map_path = pending_battle_save_->map;
    if (screen->build(*skirmish_battle_host_, std::move(screen_options))) skirmish_loading_ = screen;
    else { UtilityFunctions::printerr("EAWR loading screen: ", String::utf8(screen->failure().c_str())); memdelete(screen); }
    saved_loading_prepared_ = true;
}

void ViewerHost::start_saved_battle() {
    auto saved = std::move(*pending_battle_save_);
    pending_battle_save_.reset();
    saved_loading_prepared_ = false;
    saved_battle_from_front_end_ = saved.from_front_end;
    gpu_memory_trace.battle_started();
    map_mode_ = std::make_unique<MapMode>(MapMode::Options{
        .game_root = options_->game_root, .mod_root = options_->mod_root,
        .profile = options_->profile, .map_path = saved.map, .campaign_briefing_movie = {},
        .report_path = options_->report_path, .capture_path = {}, .populate = true,
        .effect_alt = {}, .effect_lod = {}, .lighting = "sh", .shadows = "on", .environment = "map", .interactive = true,
        .camera_zoom = {}, .setup = {},
        .content = options_->cache_content ? skirmish_setup_->content() : nullptr,
        .shaders = skirmish_setup_->shaders(), .loading = skirmish_loading_, .controller_names = {},
        .observer_names = {{1, skirmish_setup_->local_player_name()}},
        .borrowed_battle = {}, .borrowed_feed = {}, .lan = {}, .replay_input = {},
        .battle_save_input = saved.path, .battle_save_view = saved.view,
        .battle_load = [this](const presentation::ui::SavedGameRequest& request) { return queue_saved_battle(request); },
        .battle_save_keep_inputs = saved.fresh_front_end,
        .saved_preparation = std::move(saved.prepared),
        .attract = {}});
    if (!map_mode_->ready(*skirmish_battle_host_)) {
        const std::string reason(map_mode_->failure());
        saved_battle_from_front_end_ = false;
        map_mode_.reset();
        remove_child(skirmish_battle_host_);
        memdelete(skirmish_battle_host_);
        skirmish_battle_host_ = nullptr;
        skirmish_loading_ = nullptr;
        gpu_memory_trace.battle_released();
        const auto message = reason.empty() ? std::string("The saved battle could not be loaded.") : reason;
        // #6611: the load's refusal (unsupported or corrupt checkpoint, other game data) names its code and first line.
        if (front_end_) { front_end_->return_to_main_menu(); front_end_->show_refusal(message, presentation::ui::saved_battle_refusal_headline); }
        else skirmish_setup_->show_refusal(message, presentation::ui::saved_battle_refusal_headline);
    } else {
        UtilityFunctions::print("EAWR skirmish battle restored from ", viewer_log_path(ViewerPath::utf8(saved.path)));
    }
}

void ViewerHost::start_replay_battle(const UiGalleryMode::ReplayRequest& request, const bool interactive) {
    cancel_early_preparations();
    // A recording without a map record is a legacy fixture; those were all recorded on this map.
    const std::string map_path = request.map.empty() ? "data/art/maps/_mp_space_coruscant.ted" : request.map;
    const auto beside = [](const std::filesystem::path& path, const char* suffix) {
        if (path.empty()) return std::filesystem::path{};
        std::filesystem::path name = path.stem(); // keeps a non-ASCII stem; only ASCII is appended
        name += suffix;
        return path.parent_path() / name;
    };
    // Its own host node, as the skirmish battle has, so a refused recording leaves nothing behind.
    auto* battle_host = memnew(Node3D);
    add_child(battle_host);
    map_mode_ = std::make_unique<MapMode>(MapMode::Options{
        .game_root = options_->game_root, .mod_root = options_->mod_root,
        .profile = options_->profile, .map_path = map_path,
        .campaign_briefing_movie = {}, .report_path = beside(options_->report_path, ".replay.json"),
        .capture_path = beside(options_->capture_path, ".replay.png"),
        .populate = true,
        .effect_alt = {}, .effect_lod = {}, .lighting = "sh", .shadows = "on", .environment = "map",
        .interactive = interactive,
        .camera_zoom = {}, .setup = {}, .content = {}, .shaders = options_->cache_shaders ? std::make_shared<GodotShaderCache>() : nullptr,
        .controller_names = {}, .observer_names = {}, .borrowed_battle = {}, .borrowed_feed = {}, .lan = {}, .replay_input = request.path,
        .battle_save_input = {}, .battle_save_view = {}, .battle_load = {}, .attract = {}});
    if (!map_mode_->ready(*battle_host)) {
        const std::string reason(map_mode_->failure());
        map_mode_.reset();
        remove_child(battle_host);
        memdelete(battle_host);
        if (!interactive) {
            stop(2);
            return;
        }
        // Back to the Load Game page with the reason; the viewer stays up.
        UiGalleryMode::Options options = UiGalleryMode::from_command_line();
        options.notice = reason.empty() ? std::string("The recording could not be played.") : reason;
        ui_gallery_mode_ = std::make_unique<UiGalleryMode>(std::move(options));
        if (!ui_gallery_mode_->ready(*this)) stop(2);
        return;
    }
    get_viewport()->connect("size_changed", callable_mp(this, &ViewerHost::on_map_viewport_size_changed));
}

void ViewerHost::on_startup_viewport_size_changed() {
    if (skirmish_setup_) skirmish_setup_->resize_startup();
}

void ViewerHost::service_menu_pointer(const double delta) {
    if (!menu_cursor_) {
        // The setup mode mounts the content the menus share; the pointer art comes from the same filesystem.
        auto content = skirmish_setup_ ? skirmish_setup_->content() : nullptr;
        if (!content || !content->filesystem) return;
        menu_cursor_content_ = std::move(content);
        menu_cursor_ = std::make_unique<BattleCursor>();
        const EnqueueLoadStep enqueue{[this](LoadStep step) { menu_cursor_steps_.push_back(std::move(step)); }};
        menu_cursor_->prepare(*menu_cursor_content_->filesystem, &enqueue);
    }
    // One decoding step (a few milliseconds) a frame until every pointer is ready.
    if (!menu_cursor_steps_.empty()) {
        auto step = std::move(menu_cursor_steps_.front());
        menu_cursor_steps_.pop_front();
        step();
    }
    menu_cursor_->fit(get_viewport()->get_visible_rect().size);
    menu_cursor_->update_menu("POINTER_NORMAL", delta);
    // A capture run draws the same frame above the menu (a viewport capture leaves out the hardware pointer, CU-03) at
    // `--eawr-menu-pointer x,y` (pixels), else where the mouse is.
    if (options_ && !options_->capture_path.empty()) {
        static const std::optional<Vector2> at = [] {
            const auto arguments = viewer_profile_arguments();
            for (int64_t index = 0; index + 1 < arguments.size(); ++index) {
                if (std::string(arguments[index].utf8().get_data()) != "--eawr-menu-pointer") continue;
                const std::string value = arguments[index + 1].utf8().get_data();
                const auto comma = value.find(',');
                if (comma == std::string::npos) return std::optional<Vector2>{};
                return std::optional<Vector2>{Vector2(std::strtof(value.c_str(), nullptr), std::strtof(value.c_str() + comma + 1, nullptr))};
            }
            return std::optional<Vector2>{};
        }();
        menu_cursor_->capture_overlay(*this, at.value_or(get_viewport()->get_mouse_position()), !map_mode_ && !galactic_mode_);
    }
}

void ViewerHost::_process(const double delta) {
    if (completed_) return;
    // #9053: during a window drag our per-resize work waits; it runs once when the drag settles.
    if (auto* window = get_window()) settle_root_resize(*window);
    refresh_render_viewport_sizes();
    retry_lost_pictures();
    cover_dock();
    fit_settled_window();
    if (console_ != nullptr) console_->poll_notices(); // #9969: a queued console command the battle refused later
    log_mounted_mods_progress();
    if (startup_splash_pending_) {
        if (startup_splash_frames_++ == 0) return;
        try {
            if (skirmish_setup_->preparing_shaders()) return;
            startup_splash_pending_ = false;
#ifdef _WIN32
            StartupFrameMessages startup_messages;
#endif
            ready_battle_setup();
        } catch (const std::exception& error) {
            status_message_ = std::string("Viewer startup failed: ") + error.what() +
                ". Check read permissions for this account and verify or repair the FoC installation.";
            UtilityFunctions::printerr(viewer_log_text(status_message_));
            static_cast<void>(write_report("failed"));
            stop(2);
        }
        return;
    }
    if (pending_battle_save_) {
        if (!saved_loading_prepared_) open_saved_battle_loading();
        else if (!skirmish_loading_ || skirmish_loading_->frames() >= 2) start_saved_battle();
        return;
    }
    auto* display = DisplayServer::get_singleton();
    auto* input = Input::get_singleton();
    const bool active_map = map_mode_ && !skirmish_preparing_ && map_mode_->pointer_confine_allowed();
    const auto mode = display ? display->window_get_mode() : DisplayServer::WINDOW_MODE_WINDOWED;
    const bool confine = pointer_confined(pointer_window_mode(mode), display && display->window_is_focused(),
        mode == DisplayServer::WINDOW_MODE_MINIMIZED,
        !active_map || options_mode_ || input_focus(*get_viewport()).modal_open);
    const bool capture_preview = preview_pointer_captured(map_mode_ && map_mode_->battlecam_preview(),
        display && display->window_is_focused(), mode == DisplayServer::WINDOW_MODE_MINIMIZED,
        !map_mode_ || !map_mode_->pointer_confine_allowed(true) || options_mode_ || input_focus(*get_viewport()).modal_open);
    const auto desired_mouse_mode = capture_preview ? Input::MOUSE_MODE_CAPTURED
        : map_mode_ && map_mode_->battlecam_active() && !options_mode_
        && !input_focus(*get_viewport()).modal_open ? Input::MOUSE_MODE_HIDDEN
        : confine ? confined_mouse_mode : Input::MOUSE_MODE_VISIBLE;
    if ((!galactic_mode_ || options_mode_) && input) {
        if (input->get_mouse_mode() != desired_mouse_mode) input->set_mouse_mode(desired_mouse_mode);
        if (display) keep_pointer_inside(*display, *input, confine && desired_mouse_mode == confined_mouse_mode);
    }
    // BCAM-33: retail's one-axis rule works on each pointer move event. Godot merges a frame's moves into one event by default,
    // which would keep only the larger axis of the whole frame's sum; the preview turns that merging off and restores it on exit.
    if (input && capture_preview != preview_unaccumulated_) {
        input->set_use_accumulated_input(!capture_preview);
        preview_unaccumulated_ = capture_preview;
    }
    if (!options_mode_ && !map_mode_) {
        if (const auto* active = ActiveSettings::get()) {
            const bool menu = !map_mode_ && !galactic_mode_
                && (front_end_ || skirmish_setup_ || lan_lobby_mode_ || attract_runner_);
            update_frame_pacing(active->video, menu);
        }
    }
    if (options_ && options_->window_resize_pending) {
        options_->window_resize_pending = false;
        const Vector2i before = get_window()->get_size();
        get_window()->set_size(*options_->window_resize_test);
        const Vector2i after = get_window()->get_size();
        const Vector2 viewport = get_viewport()->get_visible_rect().size;
        UtilityFunctions::print(String((std::string("EAWR window resize test: window ") + std::to_string(before.x)
            + "x" + std::to_string(before.y) + " -> " + std::to_string(after.x) + "x" + std::to_string(after.y)
            + ", viewport " + std::to_string(static_cast<int>(viewport.x)) + "x"
            + std::to_string(static_cast<int>(viewport.y))).c_str()));
    }
    if (front_end_) service_menu_pointer(delta);
    if (shader_probe_mode_) {
        if (const std::optional<int> exit_code = shader_probe_mode_->process()) stop(*exit_code);
        return;
    }
    if (unit_mode_) {
        if (const std::optional<int> exit_code = unit_mode_->process()) stop(*exit_code);
        return;
    }
    if (effect_mode_) {
        if (const std::optional<int> exit_code = effect_mode_->process()) stop(*exit_code);
        return;
    }
    if (font_mode_) {
        if (const std::optional<int> exit_code = font_mode_->process()) stop(*exit_code);
        return;
    }
    if (options_mode_) {
        if (const std::optional<int> exit_code = options_mode_->process()) stop(*exit_code);
        return;
    }
    if (attract_runner_) {
        if (const std::optional<int> exit_code = attract_runner_->standalone_frame(delta, *this)) stop(*exit_code);
        return;
    }
    if (ui_gallery_mode_) {
        if (const std::optional<int> exit_code = ui_gallery_mode_->process()) {
            if (const auto replay = ui_gallery_mode_->take_replay_request(); replay && *exit_code == 0) {
                ui_gallery_mode_.reset();
                // A run with a capture is a test: the replay runs its frame window and ends.
                start_replay_battle(*replay, options_->capture_path.empty());
            } else {
                stop(*exit_code);
            }
        }
        return;
    }
    if (lan_lobby_mode_) {
        if (const std::optional<int> exit_code = lan_lobby_mode_->process()) stop(*exit_code);
        return;
    }
    if (galactic_mode_) {
        process_campaign_frame(delta);
        return;
    }
    // UI-07: a modal that opened or closed since the last event ends held world input before
    // the world or the camera steps (a held key has no events to notice it by).
    sync_modal_holds();
    if (input_routing_mode_) {
        if (const std::optional<int> exit_code = input_routing_mode_->process()) stop(*exit_code);
        return;
    }
    if (front_end_ && !map_mode_) {
        // The menus and the settings screen are the whole frame; the setup screen runs below.
        if (const std::optional<int> exit_code = front_end_->process()) {
            stop(*exit_code);
            return;
        }
        // The land lobby's maps are read while the menus show, after the startup movies and the demo battle's load, never
        // behind a start that is about to load. The lobby's own frames below read them at once.
        if (skirmish_setup_ && !pending_start_ && !front_end_->startup_playing() && !front_end_->backdrop_loading())
            skirmish_setup_->preload_land_maps();
        if (front_end_->owns_frame()) {
            cancel_skirmish_preparation(); // only the skirmish setup screen offers it
            return;
        }
    }
    if (map_mode_) {
        process_battle_frame(delta);
        return;
    }
    if (skirmish_setup_) {
        process_battle_setup_frame();
        return;
    }
    if (!renderer_) return;
    ++frame_;
    if (tactical_camera_) {
        process_camera_exercise_frame(delta);
        return;
    }
    if (atlas_overlay_) {
        process_atlas_exercise_frame();
        return;
    }
    if (runtime_exercise_) {
        process_renderer_exercise_frame();
        return;
    }
    process_replay_frame();
}

void ViewerHost::process_campaign_frame(const double delta) {
    sync_modal_holds();
    if (const std::optional<int> exit_code = galactic_mode_->process(delta)) {
        if (*exit_code != 0) {
            // #4039: a failed campaign says why, or the log stops at the host teardown.
            const std::string reason = galactic_mode_->failure();
            UtilityFunctions::printerr("EAWR galactic mode ended with exit code ", *exit_code, ": ",
                viewer_log_text(reason));
            // #9636: not the end of the program: the player returns to the menu with the error code shown.
            // The log above has the full reason; the notice shows it without a path of the player's machine (#12200).
            if (return_failed_campaign(galactic_mode_->failure_notice())) return;
        }
        stop(*exit_code);
    }
    else if (const auto target = galactic_mode_->campaign_switch()) {
        // LOAD_CAMPAIGN: the host owns what a switch means. With the front end behind the campaign (and its start path)
        // the named campaign starts; a run started straight into the mode has none, so the request is refused.
        if (galactic_host_ && front_end_) switch_campaign(*target);
        else galactic_mode_->decline_campaign_switch("this run has no campaign start path (it was not started from the menus)");
    }
    else if (const auto destination = galactic_mode_->score_destination();
             galactic_mode_->leave_requested()
             || (destination && *destination == platform::CampaignScoreDestination::main_menu)) {
        // The in-game menu's Quit Game and the score screen's Main Menu: the host owns what they
        // mean. With the front end behind the campaign it is the main menu; a run started
        // straight into the mode has no menu to show and ends.
        if (galactic_host_ && front_end_) leave_campaign_to_menu();
        else {
            UtilityFunctions::print(galactic_mode_->leave_requested()
                ? "EAWR campaign exit: host ends the session (no main menu behind it)"
                : "EAWR score exit: host ends the session (no main menu behind it)");
            stop(0);
        }
    } else if (destination && *destination != platform::CampaignScoreDestination::none) {
        // The LAN lobby has no screen to return to from a campaign yet: the host ends the session.
        UtilityFunctions::print("EAWR score exit: host ends the session (no LAN lobby behind it)");
        stop(0);
    }
}

void ViewerHost::process_battle_frame(const double delta) {
    if (skirmish_preparing_) {
        const auto status = map_mode_->advance_ready();
        if (status == MapMode::ReadyStatus::failed) fail_skirmish_start();
        else if (status == MapMode::ReadyStatus::complete) skirmish_preparing_ = false;
        return;
    }
    if (const std::optional<int> exit_code = map_mode_->process(delta)) {
        if (!skirmish_setup_) stop(*exit_code);
        else {
            if (skirmish_setup_->lan_match() && !options_->capture_path.empty()) {
                const auto path = options_->capture_path.parent_path() / (options_->capture_path.stem().string() + ".battle.png");
                const auto image = get_viewport()->get_texture()->get_image();
                if (image.is_null() || image->save_png(String::utf8(ViewerPath::utf8(path).c_str())) != OK) {
                    UtilityFunctions::printerr("EAWR LAN result capture failed: ", viewer_log_path(ViewerPath::utf8(path)));
                    stop(2); return;
                }
            }
            UtilityFunctions::print("EAWR battle left with exit code ", *exit_code);
            const auto return_start = StartupTrace::Clock::now();
            world_capture_.clear();
            // A multiplayer Quit Game goes to the main menu; a single-player one returns to setup (WBF-48, WBF-49).
            const auto match = skirmish_setup_->lan_match();
            const auto cancellation = match && match->view().load_cancelled ? lan_message(match->view()) : std::string{};
            const bool to_menu = cancellation.empty() && front_end_ && (saved_battle_from_front_end_ || map_mode_->leave_to_menu());
            // A battle that stops with an error names it (the load's or the session's own failure text).
            const std::string stopped_with(*exit_code != 0 ? map_mode_->failure() : std::string_view{});
            saved_battle_from_front_end_ = false;
            // A save's load runs to completion in start_saved_battle (its refusal is shown there), so an error stop
            // here is always a running battle's own failure, never a refused save (#6880).
            constexpr std::string_view headline = "The battle stopped with an error.";
            remake_battle_xml();
            map_mode_.reset();
            remove_child(skirmish_battle_host_);
            memdelete(skirmish_battle_host_);
            skirmish_battle_host_ = nullptr;
            skirmish_loading_ = nullptr;
            gpu_memory_trace.battle_released();
            if (to_menu) {
                // The shell leaves the setup screen on its next frame and shows the main menu.
                front_end_->return_to_main_menu();
                // An error exit says why on the main menu instead of dropping there silently.
                if (!stopped_with.empty()) front_end_->show_refusal(stopped_with, headline);
                startup_trace.returning(return_start);
                return;
            }
            if (!cancellation.empty()) {
                match->cancel();
                skirmish_setup_->show_refusal(cancellation, "Battle start cancelled.");
            } else if (!stopped_with.empty()) skirmish_setup_->show_refusal(stopped_with, headline);
            else skirmish_setup_->show(*exit_code == 0 ? "Battle finished. Choose your next battle." : "Battle could not finish; see the run report.");
            startup_trace.returning(return_start);
            RenderingServer::get_singleton()->connect("frame_post_draw",
                callable_mp(this, &ViewerHost::on_setup_frame_drawn), Object::CONNECT_ONE_SHOT);
            if (options_->skirmish_setup_test) {
                if (*exit_code != 0) { stop(*exit_code); return; }
                options_->skirmish_setup_returned = ++options_->load_bench_completed >= options_->load_bench_starts;
                frame_ = 0;
            }
        }
    }
    if (startup_trace.pending() && map_mode_) {
        auto* server = RenderingServer::get_singleton();
        const auto callback = callable_mp(this, &ViewerHost::on_battle_frame_drawn);
        if (!server->is_connected("frame_post_draw", callback))
            server->connect("frame_post_draw", callback, Object::CONNECT_ONE_SHOT);
    }
}

void ViewerHost::process_battle_setup_frame() {
    if (!pending_start_) skirmish_setup_->preload_land_maps();
    skirmish_setup_->process();
    gpu_memory_trace.setup_frame();
    if (options_->skirmish_setup_returned && ++frame_ >= 30) { stop(0); return; }
    if (options_->skirmish_setup_refused && ++frame_ >= 150) { stop(2); return; }
    if (pending_start_) {
        // The screen's Controls draw once in a normal frame before the preparation draws it on the spot.
        if (skirmish_loading_ == nullptr || skirmish_loading_->frames() >= 2) start_skirmish_battle();
        return;
    }
    if (auto lan = skirmish_setup_->lan_match()) {
        if (auto launch = lan->take_galactic_launch()) {
            cancel_early_preparations();
            GalacticMode::Options campaign_options;
            viewer::galactic::apply_lobby_launch(campaign_options, std::move(launch));
            campaign_options.game_root = options_->game_root;
            campaign_options.mod_root = options_->mod_root;
            // The lobby's mounted content and catalog: the galaxy screen parses neither again (mount() checks the chain).
            if (!viewer_profile_arguments().has("--eawr-gc-fresh-content"))
                campaign_options.setup_content = skirmish_setup_->content();
            register_gc_setup_memory(skirmish_setup_->content());
            campaign_options.save_directory = GalacticMode::from_command_line().save_directory;
            campaign_options.battle_ready_delay_ms = GalacticMode::from_command_line().battle_ready_delay_ms; // #8449 test only
            // A lobby campaign is multiplayer: --eawr-no-fog is carried only so the start refuses it with its message.
            campaign_options.no_fog = viewer::no_fog_requested(viewer_profile_options().arguments);
            campaign_options.galactic_reveal = campaign_options.no_fog;
            if (!skirmish_setup_->gc_acceptance_directory().empty()) {
                campaign_options.lan_acceptance_directory = skirmish_setup_->gc_acceptance_directory();
                campaign_options.report_path = campaign_options.lan_acceptance_directory / "report.json";
            }
            // #8590: the lobby's launch builds the campaign here, so the menu's decoded images are released first.
            if (front_end_) front_end_->release_menu_images();
            else skirmish_setup_->release_for_campaign();
            auto* campaign_host = memnew(Node3D);
            add_child(campaign_host);
            auto campaign = std::make_unique<GalacticMode>(std::move(campaign_options));
            if (!campaign->ready(*campaign_host)) {
                const auto reason = campaign->failure();
                campaign.reset(); remove_child(campaign_host); memdelete(campaign_host);
                lan->cancel();
                skirmish_setup_->show_refusal(reason.empty() ? "The campaign could not be started." : reason, "The campaign could not start.");
                return;
            }
            skirmish_setup_->hide();
            if (front_end_) front_end_->campaign_started_by_host();
            galactic_mode_ = std::move(campaign); galactic_host_ = campaign_host;
            return;
        }
    }
    if (auto selected = skirmish_setup_->take_start()) {
        skirmish_setup_->cancel_land_preload();
        // The early preparation of exactly this start: the lobby's own for a LAN/online match, else the setup screen's.
        pending_early_skirmish_.reset();
        if (const auto lan = skirmish_setup_->lan_match(); lan && skirmish_setup_->content()) {
            auto request = skirmish_early_request(skirmish_setup_->content(), *selected);
            request.multiplayer = true;
            pending_early_skirmish_ = take_lobby_preparation(*lan, request);
        }
        if (skirmish_preparation_) {
            if (!skirmish_setup_->lan_match() && skirmish_setup_->content()) {
                auto request = skirmish_early_request(skirmish_setup_->content(), *selected);
                request.manual_abilities = local_manual_abilities();
                pending_early_skirmish_ = skirmish_preparation_->hand_over(request);
            } else skirmish_preparation_->release();
        }
        skirmish_setup_->hide();
        skirmish_battle_host_ = memnew(Node3D);
        add_child(skirmish_battle_host_);
        pending_start_ = std::move(selected);
        // BLD-01: a player's battle always loads behind the screen; a setup test only when it waits for Begin.
        if (!options_->skirmish_setup_test || options_->live_begin == "manual") open_skirmish_loading();
        if (skirmish_loading_ == nullptr) start_skirmish_battle();
        return;
    }
    offer_skirmish_preparation();
}

void ViewerHost::process_camera_exercise_frame(const double delta) {
    constexpr std::uint64_t camera_capture_frame = 8;
    if (camera_interaction_) {
        if (!step_camera_interaction(delta)) {
            static_cast<void>(write_report("failed"));
            stop(2);
            return;
        }
        if (completed_) return;
        if (!camera_interaction_->capture_locked_for_run) {
            // Interactive run without a capture: keep rendering until the
            // window closes or the self-test reports.
            renderer_->submit(snapshots_.front());
            return;
        }
    }
    renderer_->submit(snapshots_.front());
    if (frame_ < camera_capture_frame) return;
    auto capture = renderer_->capture(capture_camera_);
    if (!capture) {
        status_message_ = core::format_diagnostic(capture.error());
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    capture_hash_ = hash_bytes(capture.value().png_bytes);
    tactical_camera_verified_ = verify_draw_capture(capture.value());
    if (!options_->capture_path.empty()
        && !write_capture(options_->capture_path, capture.value().png_bytes,
                          status_message_)) {
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    if (!tactical_camera_verified_) {
        status_message_ =
            "the solved tactical camera framed no distinguishable geometry";
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    stop(write_report("tactical_camera_exercise_passed") ? 0 : 2);
}

void ViewerHost::process_atlas_exercise_frame() {
    // The canvas quad is static, so a small settle window is enough for the
    // engine to present it before the viewport texture is read back.
    constexpr std::uint64_t atlas_capture_frame = 8;
    if (frame_ < atlas_capture_frame) return;
    auto capture = renderer_->capture(capture_camera_);
    if (!capture) {
        status_message_ = core::format_diagnostic(capture.error());
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    capture_hash_ = hash_bytes(capture.value().png_bytes);
    atlas_overlay_verified_ = verify_atlas_capture(capture.value());
    if (!options_->capture_path.empty()
        && !write_capture(options_->capture_path, capture.value().png_bytes, status_message_)) {
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    release_atlas_overlay();
    if (!atlas_overlay_verified_) {
        status_message_ =
            "atlas overlay capture did not prove the sampled rectangle and alpha contract";
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    stop(write_report("atlas_overlay_exercise_passed") ? 0 : 2);
}

void ViewerHost::process_renderer_exercise_frame() {
    constexpr std::uint64_t lifecycle_frames = 40;
    const auto& runtime_snapshot = frame_ <= lifecycle_frames
        ? runtime_lifecycle_snapshots_[static_cast<std::size_t>(
            (frame_ - 1) % runtime_lifecycle_snapshots_.size())]
        : snapshots_.front();
    renderer_->submit(runtime_snapshot);
    ++runtime_scene_switches_;
    const std::size_t expected_instances = runtime_snapshot->instances().empty()
        ? 0U
        : std::count_if(runtime_snapshot->instances().begin(),
            runtime_snapshot->instances().end(), [](const sim::RenderInstance& instance) {
                return instance.asset_id != 404;
            });
    if (renderer_->instance_count() != expected_instances) {
        status_message_ = "runtime scene switch left stale or missing instances";
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    if (frame_ != 48) return;
    auto capture = renderer_->capture(capture_camera_);
    if (!capture) {
        status_message_ = core::format_diagnostic(capture.error());
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    capture_hash_ = hash_bytes(capture.value().png_bytes);
    runtime_capture_verified_ = verify_runtime_capture(capture.value());
    if (!options_->capture_path.empty()
        && !write_capture(options_->capture_path, capture.value().png_bytes, status_message_)) {
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    const auto observed = renderer_->submission_evidence();
    std::vector<RenderPass> observed_passes;
    for (const GodotRenderer::SubmissionEvidence& draw : observed) {
        if (observed_passes.empty() || observed_passes.back() != draw.pass) {
            observed_passes.push_back(draw.pass);
        }
    }
    const bool observed_order = observed_passes.size() == render_pass_order.size()
        && std::equal(observed_passes.begin(), observed_passes.end(),
            render_pass_order.begin());
    const bool released = renderer_->release(1) && renderer_->release(1)
        && renderer_->release(2) && renderer_->release(3) && renderer_->release(4);
    runtime_shutdown_resources_empty_ = released && renderer_->resources().empty()
        && renderer_->instance_count() == 0;
    if (!runtime_capture_verified_ || !observed_order || runtime_scene_switches_ < 40
        || !runtime_shutdown_resources_empty_) {
        status_message_ = !runtime_capture_verified_
            ? "runtime capture did not prove the overlap/post pixel contract"
            : (!observed_order ? "runtime submission evidence did not observe four-pass order"
                : "runtime RID release left live resources or instances");
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    // The report is the exercise's only evidence; a pass that could not be
    // persisted is a failed run, not a silent success. The marker lets a
    // persistence probe prove it failed on this path, not an earlier one.
    UtilityFunctions::print("EAWR runtime: all exercise checks passed; persisting report");
    stop(write_report("renderer_runtime_exercise_passed") ? 0 : 2);
}

void ViewerHost::process_replay_frame() {
    // Match the accepted prototype's fixed-camera frame: restore the first
    // frozen-scene instance before capture, while ordinary frames still submit
    // every entity from the immutable replay snapshot.
    const std::shared_ptr<const sim::RenderSnapshot> snapshot =
        frame_ >= 118 && frame_ <= 120 && fixed_capture_snapshot_
        ? fixed_capture_snapshot_
        : snapshots_[static_cast<std::size_t>((frame_ / 100) % snapshots_.size())];
    renderer_->submit(snapshot);
    if (!apply_animation_pose(snapshot)) {
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    if (frame_ != 120) return;
    // The exploratory Hull preview always captures in memory so its framing
    // is checked against real pixels, even when no PNG was requested.
    const bool exploratory_preview = model_preview_ && model_preview_->plan.exploratory;
    if (!options_->capture_path.empty() || exploratory_preview) {
        auto result = renderer_->capture(capture_camera_);
        if (!result) {
            status_message_ = core::format_diagnostic(result.error());
            static_cast<void>(write_report("failed"));
            stop(2);
            return;
        }
        const CaptureResult& capture = result.value();
        if (animation_pose_) {
            animation_capture_verified_ = verify_draw_capture(capture);
            if (!animation_capture_verified_) {
                status_message_ = "animation capture contained no distinguishable skinned draw";
                static_cast<void>(write_report("failed"));
                stop(2);
                return;
            }
        }
        if (exploratory_preview && !verify_preview_capture(capture)) {
            status_message_ = "exploratory Hull preview capture drew nothing distinguishable or "
                              "touched the viewport edge";
            capture_hash_ = hash_bytes(capture.png_bytes);
            static_cast<void>(write_report("failed"));
            stop(2);
            return;
        }
        if (!options_->capture_path.empty()
            && !write_capture(options_->capture_path, capture.png_bytes, status_message_)) {
            static_cast<void>(write_report("failed"));
            stop(2);
            return;
        }
        capture_hash_ = hash_bytes(capture.png_bytes);
    }
    // An exploratory preview never reports the acceptance-shaped "passed".
    if (!write_report(exploratory_preview ? "exploratory_preview_captured" : "passed")) {
        stop(2);
        return;
    }
    if (options_->benchmark) stop(0);
}
} // namespace eawr::presentation::godot_backend
