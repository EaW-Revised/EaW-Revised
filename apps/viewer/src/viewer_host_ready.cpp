#include "gpu_reset.hpp"
#include "viewer_profile_arguments.hpp"
#include "viewer_mounted_mods.hpp"
#include "engine_guard_startup.hpp"
#include "viewer_host_internal.hpp"
#include "audio_buses.hpp"
#include "audio_output.hpp"
#include "diagnostic_switch_hooks.hpp"
#include "font_provision.hpp"
#include "frame_diag.hpp"
#include "idle_pose_switch.hpp"
#include "gpu_memory_trace.hpp"
#include "menu_timeline.hpp"
#include "perf_context.hpp"
#include "settings_store.hpp"
#include "revised_layer.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/presentation/ui/startup_splash.hpp"
#include "eawr/presentation/ui/tooltip_delay.hpp"
#include "startup_trace.hpp"
#include "startup_window.hpp"
#include "tooltip_theme.hpp"
#include "galactic/gc_setup_memory.hpp"
#include "galactic/solo_preparation.hpp"
#include "skirmish_early_prepare.hpp"
#include "eawr/presentation/render_categories.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/presentation/hull_batching.hpp"
#include "eawr/presentation/diagnostic_switches.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/perf_diag/feed_writer.hpp"
#include "eawr/platform/saved_games.hpp"
#include "ui/build_label.hpp"
#include "eawr/mods/game_layout.hpp"
#include "eawr/mods/window_icon.hpp"
#include "eawr/vfs/vfs.hpp"
#include "revised_layer.hpp"
#include <chrono>
#include <sstream>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/rendering_server.hpp>

#if defined(_MSC_VER) && !_HAS_EXCEPTIONS
#error "Viewer startup requires the exception-enabled STL used by its core libraries"
#endif

namespace eawr::presentation::godot_backend {

namespace {


} // namespace

// Opt-in, process-local experiments. The settings pacing honours them through set_diagnostic_pacing (#4978);
// reassert here only when another writer changes the requested value. Never write diagnostic overrides to the settings store.
bool ViewerHost::configure_preview_render_overrides(const PackedStringArray& arguments) {
    for (int64_t index = 0; index < arguments.size(); ++index) {
        const bool vsync = arguments[index] == "--eawr-diagnostic-vsync";
        if (!vsync && arguments[index] != "--eawr-diagnostic-max-fps") continue;
        if (++index >= arguments.size() || !arguments[index].is_valid_int()) return false;
        const int64_t value = arguments[index].to_int();
        if (value < 0 || value > (vsync ? 1 : 1000)) return false;
        if (vsync) preview_vsync_ = static_cast<int>(value);
        else preview_max_fps_ = static_cast<int>(value);
    }
    if (preview_vsync_ || preview_max_fps_) {
        presentation::ui::FramePacingOverride pacing;
        pacing.max_fps = preview_max_fps_;
        if (preview_vsync_) pacing.vsync = *preview_vsync_ != 0;
        set_diagnostic_pacing(pacing);
        RenderingServer::get_singleton()->connect("frame_pre_draw",
            callable_mp(this, &ViewerHost::apply_preview_render_overrides));
        apply_preview_render_overrides();
        UtilityFunctions::print("EAWR diagnostic overrides: vsync=", preview_vsync_.value_or(-1),
            "; max_fps=", preview_max_fps_.value_or(-1), "; -1 means unchanged; process-local");
        UtilityFunctions::print("EAWR diagnostic observed: vsync=",
            static_cast<int>(DisplayServer::get_singleton()->window_get_vsync_mode()),
            "; max_fps=", Engine::get_singleton()->get_max_fps());
    }
    return true;
}

void ViewerHost::apply_preview_render_overrides() {
    auto* display = DisplayServer::get_singleton();
    if (preview_vsync_) {
        const auto mode = *preview_vsync_ == 0 ? DisplayServer::VSYNC_DISABLED : DisplayServer::VSYNC_ENABLED;
        if (display->window_get_vsync_mode() != mode) display->window_set_vsync_mode(mode);
    }
    if (preview_max_fps_ && Engine::get_singleton()->get_max_fps() != *preview_max_fps_)
        Engine::get_singleton()->set_max_fps(*preview_max_fps_);
}

void ViewerHost::record_render_categories() {
    if (!render_categories::enabled) return;
    const auto start = std::chrono::steady_clock::now();
    const auto viewport = get_viewport()->get_viewport_rid();
    auto sample = render_categories::Source::capture(static_cast<std::uint64_t>(Engine::get_singleton()->get_process_frames()),
        static_cast<std::uint64_t>(viewport.get_id()));
    auto* server = RenderingServer::get_singleton();
    for (std::size_t index = 0; index < sample.viewport_draws.size(); ++index) {
        sample.viewport_draws[index] = static_cast<std::uint64_t>(server->viewport_get_render_info(viewport,
            static_cast<RenderingServer::ViewportRenderInfoType>(index), RenderingServer::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME));
    }
    // Includes traversal and viewport queries; excludes the separately throttled formatting/I/O.
    sample.sample_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    render_categories::latest = sample;
    if (sample.frame % 60 == 0) {
        std::ostringstream line;
        line << "EAWR_RENDER_CATEGORIES ";
        render_categories::write_json(line, sample);
        UtilityFunctions::print(String::utf8(line.str().c_str()));
    }
}

void ViewerHost::write_window_title(const std::string& title) {
    if (auto* display = DisplayServer::get_singleton()) display->window_set_title(String::utf8(title.c_str()));
}

void ViewerHost::reapply_window_title() { window_title_.reapply(write_window_title); }

namespace {
// A picture the engine's own native-icon call cannot take (a bitmap or PNG named .ico, or any .ico off Windows):
// decoded, centred on a square canvas so it keeps its shape, and at most 256 px (the largest Windows icon).
Ref<Image> window_icon_image(const eawr::mods::window_icon::Icon& icon) {
    namespace window_icon = eawr::mods::window_icon;
    const auto packed = [](const std::vector<std::uint8_t>& bytes) {
        PackedByteArray out;
        out.resize(static_cast<std::int64_t>(bytes.size()));
        if (!bytes.empty()) std::memcpy(out.ptrw(), bytes.data(), bytes.size());
        return out;
    };
    Ref<Image> image;
    if (icon.encoded.empty()) {
        image = Image::create_from_data(static_cast<std::int32_t>(icon.width), static_cast<std::int32_t>(icon.height),
            false, Image::FORMAT_RGBA8, packed(icon.rgba));
    } else {
        image.instantiate();
        const PackedByteArray encoded = packed(icon.encoded);
        const godot::Error error = icon.format == window_icon::Format::jpeg ? image->load_jpg_from_buffer(encoded)
            : icon.format == window_icon::Format::webp ? image->load_webp_from_buffer(encoded)
            : image->load_png_from_buffer(encoded);
        if (error != godot::OK) return {};
    }
    if (image.is_null() || image->is_empty()) return {};
    image->convert(Image::FORMAT_RGBA8);
    const std::int32_t width = image->get_width(), height = image->get_height();
    if (width != height) {
        const std::int32_t side = std::max(width, height);
        Ref<Image> square = Image::create_empty(side, side, false, Image::FORMAT_RGBA8);
        square->blit_rect(image, Rect2i(0, 0, width, height), Vector2i((side - width) / 2, (side - height) / 2));
        image = square;
    }
    if (image->get_width() > 256) image->resize(256, 256, Image::INTERPOLATE_LANCZOS);
    return image;
}
} // namespace

// Owner requests 12-02 and 12-10 (not retail: the original never reads a mod's .ico): the title bar and taskbar icon
// is the active mod's when it has a usable one, else the Revised logo (include/eawr/mods/window_icon.hpp). The active
// mod is fixed for the process, so this runs once at startup; project.godot shows the Revised logo before that.
void ViewerHost::apply_window_icon() {
    auto* display = DisplayServer::get_singleton();
    if (!display || display->get_name() == String("headless")) return;
    namespace window_icon = eawr::mods::window_icon;
    std::vector<std::string> folders;
    if (!options_->mod_root.empty())
        for (const auto& folder : vfs::mod_chain_folders(options_->mod_root)) folders.push_back(ViewerPath::utf8(folder));  // leaf first = VFS order
    std::vector<vfs::LayerRoot> layers;
    mount_revised_layer(layers);  // the same enable switch, override path and player folder the data mount uses
    // The Revised layer's own revised.ico, then the viewer project's copy (always there, also with the layer off).
    std::vector<std::string> fallbacks;
    for (const auto& layer : layers)
        if (layer.first == vfs::revised_layer_id)
            fallbacks.push_back(ViewerPath::utf8(layer.second.parent_path() / std::string(window_icon::revised_icon_name)));
    const String bundled = ProjectSettings::get_singleton()->globalize_path(
        String("res://") + String::utf8(std::string(window_icon::revised_icon_name).c_str()));
    fallbacks.emplace_back(bundled.utf8().get_data());
    const auto apply = [](const window_icon::Icon& icon, void* context) {
        auto* display = static_cast<DisplayServer*>(context);
#ifdef _WIN32
        if (icon.native) {
            display->set_native_icon(String::utf8(icon.path.c_str()));
            return true;
        }
#endif
        if (!display->has_feature(DisplayServer::FEATURE_ICON)) return true;  // nothing to set on this display server
        const Ref<Image> image = window_icon_image(icon);
        if (image.is_null()) return false;
        display->set_icon(image);
        return true;
    };
    std::vector<std::string> skipped;
    const auto choice = window_icon::choose(folders, fallbacks, apply, display, &skipped);
    for (const auto& path : skipped)
        UtilityFunctions::print(String("EAWR window icon: skipped (not a readable picture) ") + String::utf8(path.c_str()));
    if (!choice) {
        UtilityFunctions::print(String("LoadNote: ") + String::utf8(std::string(window_icon::missing_code).c_str())
            + " no window icon could be read; keeping the startup icon.");
        return;
    }
    UtilityFunctions::print(String("EAWR window icon: ") + (choice->from_mod ? "mod " : "revised ") + String::utf8(choice->path.c_str()));
}

// Exceptions must not escape a GDExtension callback into the engine.
void ViewerHost::_ready() try {
    if (!apply_engine_guard(*this)) return;  // engine guard (owner rule 11-03): engine_guard_startup.hpp
    // The engine pin spans releases. Keep the game's complete release label and commit beside it.
    UtilityFunctions::print("EAWR-BUILD ", String::utf8(core::build_identity().data()));
    install_gpu_reset_logger();
#ifdef _WIN32
    pump_startup_messages();
    UtilityFunctions::print("EAWR startup window pump: ready");
#endif
    // One startup activation, before any long load. Windows implements this as
    // SetForegroundWindow; never repeat it on later frames.
#ifdef _WIN32
    if (auto* display = DisplayServer::get_singleton(); display && display->get_name() != String("headless")) {
        display->window_move_to_foreground();
    }
#endif
    mute_lane_audio_output();
    scene::set_lobe_hulls(OS::get_singleton()->get_environment("EAWR_LOBE_HULLS") != String("0"));
    // K1202: every native hover tooltip outside the galactic HUD (menus, options, lobbies, tactical HUD) takes the owner's
    // tooltip text factor from the engine default theme, once, before the first screen builds.
    shrink_default_tooltip_theme();
    set_process(true);
    // The ONE writer of the window title (the engine guard no longer appends to it). It states the viewer and
    // engine builds and the engine signature (red-flagged "UNPATCHED ENGINE (...)" when the guard says unpatched),
    // plus the launcher's mod profile name. It never shows the engine's "(DEBUG)": the title goes through the
    // DisplayServer and is re-applied after every engine title update. The engine's first one comes right after
    // this _ready: the scene tree readies its children first and then sends the root window its own
    // post-enter-tree translation update, which rewrites the title ("<name> (DEBUG)") and reaches no child. So the
    // title is written now and once more from the first deferred call (after startup), then again on every
    // translation change that does reach the host (see _notification) and on every root title_changed signal.
    // The rig test (test_viewer_window_title.py) reads the real window title, through those later re-titles too.
    {
        const std::string name = ProjectSettings::get_singleton()->get_setting("application/config/name", "EAWR Viewer")
            .operator String().utf8().get_data();
        const auto& profile = viewer_profile_options().profile;
        window_title_.set(eawr::presentation::ui::window_title(name, profile ? profile->name : std::string(),
            viewer_build_type(), engine_summary(), engine_signature()), write_window_title);
        callable_mp(this, &ViewerHost::reapply_window_title).call_deferred();
        // A title property change on the root window (Window::set_title) rewrites it again and then emits this
        // signal, synchronously, so the re-apply follows the engine's write with no frame in between.
        if (auto* tree = get_tree(); tree && tree->get_root())
            tree->get_root()->connect("title_changed", callable_mp(this, &ViewerHost::reapply_window_title));
    }
    // UI-07: a text control taking focus cancels held world input (UI-I3).
    get_viewport()->connect("gui_focus_changed", callable_mp(this, &ViewerHost::on_gui_focus_changed));
    options_ = std::make_unique<Options>();
    const PackedStringArray arguments = viewer_profile_arguments();
    render_categories::ablation = "off";
    for (int64_t index = 0; index < arguments.size(); ++index) {
        if (arguments[index] != "--eawr-drawtype-ablate") continue;
        if (++index >= arguments.size()) {
            UtilityFunctions::printerr("--eawr-drawtype-ablate requires a category");
            get_tree()->quit(2);
            return;
        }
        const auto value = arguments[index].utf8();
        const std::string_view name(value.get_data());
        render_categories::ablation = "off";
        // Store a static name, never a view into the temporary command-line string.
        if (name == "none" || name == "shadows") render_categories::ablation = name == "none" ? "none" : "shadows";
        else for (const auto role : render_categories::names)
            if (role == name && render_categories::valid_ablation(role)) render_categories::ablation = role;
        for (const auto experiment : render_categories::experiments)
            if (experiment == name) render_categories::ablation = experiment;
        if (render_categories::ablation == "off") {
            UtilityFunctions::printerr("unsupported --eawr-drawtype-ablate category");
            get_tree()->quit(2);
            return;
        }
    }
    // PF ablation ladder: --eawr-diagnostic-off particles,turrets,skeletons,shadows (measurement hooks, process-local).
    for (int64_t index = 0; index < arguments.size(); ++index) {
        if (arguments[index] != String(std::string(diagnostic_switches::flag).c_str())) continue;
        std::string error;
        diagnostic_switches::Switches named;
        if (++index >= arguments.size()
            || !diagnostic_switches::parse(arguments[index].utf8().get_data(), named, error)) {
            const std::string message = error.empty() ? std::string(diagnostic_switches::flag) + " requires a list" : error;
            UtilityFunctions::printerr(message.c_str());
            get_tree()->quit(2);
            return;
        }
        diagnostic_switches::merge(diagnostic_switches::active, named);  // a repeated flag adds up
    }
    apply_diagnostic_switch_hooks(diagnostic_switches::active);
    for (const std::string& line : diagnostic_switches::announce(diagnostic_switches::active)) {
        UtilityFunctions::print(line.c_str());
    }
    // Instanced submission of identical rest-pose hull pieces is on unless the launch asks for it off.
    hull_batching::enabled = hull_batching::launch_state(arguments.has(hull_batching::off_argument));
    hull_batching::cull = !arguments.has(hull_batching::no_cull_argument);
    hull_batching::cull_sweep = !arguments.has(hull_batching::no_sweep_argument);
    idle_pose::pose_hidden = arguments.has(idle_pose::hidden_argument);
    UtilityFunctions::print(String("EAWR instanced hulls: ") + hull_batching::state_name(hull_batching::enabled));
    render_categories::enabled = arguments.has("--eawr-render-counters") || render_categories::ablation != "off";
    if (render_categories::enabled) RenderingServer::get_singleton()->connect("frame_post_draw",
        callable_mp(this, &ViewerHost::record_render_categories));
    read_host_options(arguments);
    if (options_->front_end || options_->skirmish_setup) MenuTimeline::begin();
    MenuTimeline::mark("host_ready_options");
    const auto& profile_options = viewer_profile_options();
    for (const auto& line : profile_options.report) UtilityFunctions::print(String::utf8(line.c_str()));
    if (profile_options.error) options_->profile_error = profile_options.error->code + ": " + profile_options.error->message;

    if (options_->profile_error.empty() && !options_->profile.empty()
        && options_->profile != "eaw" && options_->profile != "foc" && options_->profile != "remake") {
        options_->profile_error = "--eawr-profile must be eaw, foc or remake";
    }
    if (!options_->profile_error.empty()) {
        status_message_ = options_->profile_error;
        UtilityFunctions::printerr(String(status_message_.c_str()));
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    if (options_->window_resize_invalid
        || (options_->window_resize_test && options_->camera_interactive && options_->capture_path.empty())) {
        status_message_ = "--eawr-window-resize-test expects <width>x<height> (each 1..16384) and a probe, "
                          "not an interactive run without --eawr-capture";
        UtilityFunctions::printerr(String(status_message_.c_str()));
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    const std::optional<RenderProfile> requested_render_profile = parse_render_profile(options_->render_profile);
    if (options_->render_profile_missing || (!options_->render_profile.empty() && !requested_render_profile)) {
        status_message_ = "--eawr-render-profile expects retail, enhanced, low, medium, high or max";
        UtilityFunctions::printerr(String(status_message_.c_str()));
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }

    auto aa_override = parse_aa_override(options_->aa_msaa, options_->aa_smaa);
    if (options_->aa_switch) {
        const auto combined = parse_aa_switch(*options_->aa_switch);
        if (!combined) aa_override = std::nullopt;
        else if (aa_override) {
            // The combined switch wins when both spellings are given.
            if (combined->msaa_samples) aa_override->msaa_samples = combined->msaa_samples;
            if (combined->smaa) aa_override->smaa = combined->smaa;
            if (combined->supersampling) aa_override->supersampling = combined->supersampling;
        }
    }
    if (options_->aa_flag_missing || !aa_override) {
        status_message_ = "--eawr-aa expects comma-separated msaa=0|2|4|8,ss=1|1.5|2,smaa=0|1 "
                          "(any subset, no duplicate keys); --eawr-msaa expects 0, 2, 4 or 8 and "
                          "--eawr-smaa expects on or off";
        UtilityFunctions::printerr(String(status_message_.c_str()));
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }

    MenuTimeline::mark("host_ready_profile");
    // #3963: a player's fonts are extracted natively into user data before any screen reads the cache.
    if (const std::string fonts = provision_fonts(options_->game_root, options_->allow_unknown_build,
                                                  options_->skirmish_setup || options_->front_end);
        !fonts.empty()) {
        status_message_ = fonts;
        // A player who double-clicked the exe has no console: say why the start stops. Evidence, headless and
        // probe runs have no one to read a dialog and only get the report and the exit code.
        if (DisplayServer::get_singleton()->get_name() != String("headless") && options_->capture_path.empty()
            && !options_->headless_probe && !options_->benchmark) {
            OS::get_singleton()->alert(String::utf8(fonts.c_str()), "EAWR cannot start");
        }
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }

    MenuTimeline::mark("fonts_provisioned");
    // #2927: a player's view takes the saved settings (the window, vsync, the render profile, and
    // through ActiveSettings the battle's volumes and speed step); a capture, report or test run
    // never does, so evidence runs do not depend on the machine's settings file.
    // The launcher always names a start report (--eawr-report) and marks a player start with --eawr-launcher-start (it
    // leaves the marker out when the extra arguments ask for evidence): the report alone does not make a launcher
    // start an evidence run, or the player's saved render profile (and the other saved settings) would never be read.
    const bool launcher_start = arguments.has("--eawr-launcher-start");
    const bool evidence_run = is_evidence_run({
        .capture = !options_->capture_path.empty(),
        .report = !options_->report_path.empty(),
        .launcher_start = launcher_start,
        .self_test = options_->camera_input_selftest,
        .resize_test = options_->window_resize_test.has_value(),
        .headless_probe = options_->headless_probe,
        .benchmark = options_->benchmark,
        .renderer_runtime_test = options_->renderer_runtime_test,
        .startup_metrics = options_->startup_metrics,
    });
    std::optional<RenderProfile> saved_render_profile;
    float saved_supersampling = 1.0F;
    if (!evidence_run) {
        const SettingsStore store(options_->settings_file);
        presentation::ui::SettingsLoad saved = store.load();
        ApplyReport applied;
        ApplyTargets targets;
        targets.texture_detail = !options_->texture_mip_drop_explicit;
        if (targets.texture_detail) unpin_texture_detail(); // #3045: each load takes its own GraphicDetails.xml
        // ST-V5: missing, damaged and other-version files take the same FIFO-on defaults;
        // the shared apply checks current state and preserves launch geometry for a fallback.
        apply_startup_video(saved, store, targets, applied);
        // #8382: this player's window place is remembered at exit (evidence runs keep their pinned geometry).
        window_memory_settings_ = store.file();
        if (!saved.defaulted) {
            // #3165: saved volumes reach the shared buses before the front end's music starts.
            apply_audio(saved.settings.audio, applied);
            if (saved.settings.video.render_profile != presentation::ui::RenderProfileSetting::automatic) {
                saved_render_profile = resolve_render_profile(saved.settings.video.render_profile,
                                                              RenderProfile::retail);
            }
            saved_supersampling = presentation::ui::supersampling_scales[
                static_cast<std::size_t>(saved.settings.video.supersampling)];
            ActiveSettings::set(std::move(saved.settings));
        }
        // A player's start-up receipt includes any changed saved or default setting.
        for (const std::string& line : applied.applied) {
            UtilityFunctions::print(String("EAWR settings applied: ") + String::utf8(line.c_str()));
        }
        for (const std::string& line : applied.skipped) {
            UtilityFunctions::print(String("EAWR settings skipped: ") + String::utf8(line.c_str()));
        }
    }

    if (evidence_run && !options_->settings_file.empty()) {
        // An explicitly named test file is isolated from the player's profile.
        // Apply pacing and vsync; capture geometry and texture detail stay pinned.
        const auto saved = SettingsStore(options_->settings_file).load();
        ApplyReport applied;
        ApplyTargets targets;
        targets.window = false;
        targets.texture_detail = false;
        apply_video(saved.settings.video, targets, applied);
        ActiveSettings::set(saved.settings);
    } else if ((profile_options.launch || arguments.has("--eawr-launcher-start"))
               && options_->capture_path.empty() && !options_->benchmark && !options_->headless_probe
               && !options_->renderer_runtime_test && !options_->startup_metrics
               && !options_->camera_input_selftest && !options_->window_resize_test.has_value()
               && (!profile_options.launch || options_->report_path.empty()
                   || arguments.has("--eawr-launcher-start"))
               && ActiveSettings::get() == nullptr) {
        // Launcher reports do not suppress the player's inherited cap. Keep the raw record unmodified;
        // only the pacing calculation applies an explicit profile override.
        ActiveSettings::set(SettingsStore(options_->settings_file).load().settings);
    } else if (!evidence_run && ActiveSettings::get() == nullptr) {
        ActiveSettings::set(presentation::ui::PlayerSettings{});
    }

    // Load the effective constant before any front-end or options tooltip can start its timer.
    // Use the same ordered mod chain as the viewer content mount; a missing file keeps the reader reset.
    {
        const auto folders = mods::game_folders(options_->game_root);
        const auto base = folders.base / "Data";
        const auto expansion = folders.expansion / "Data";
        std::vector<vfs::LayerRoot> roots;
        if ((options_->profile == "remake" || (options_->profile.empty() && !options_->mod_root.empty()))
            && !options_->mod_root.empty()) roots = vfs::mod_chain_roots(options_->mod_root);
        if (!options_->game_root.empty() && options_->profile != "eaw" && std::filesystem::is_directory(expansion)) roots.emplace_back("expansion", expansion);
        if (!options_->game_root.empty() && std::filesystem::is_directory(base)) roots.emplace_back("base", base);
        std::int32_t delay = presentation::ui::tooltip_delay_reset_ms;
        if (!roots.empty()) {
            mount_revised_layer(roots);
            auto chain = vfs::resolve_manifest_chain(roots);
            if (chain) {
                std::vector<vfs::MountSpec> specs;
                for (auto& manifest : chain.value()) specs.push_back(std::move(manifest.mount));
                auto mounted = vfs::Vfs::mount(specs);
                if (mounted) {
                    auto constants = presentation::ui::startup_constants(mounted.value());
                    if (constants) delay = presentation::ui::tooltip_delay_ms(constants.value().root);
                    // RF-01: which Tweaks settings this mod chain offers, and its defaults and fixed values.
                    auto features = presentation::ui::load_revised_features(mounted.value());
                    for (const std::string& warning : features.warnings)
                        UtilityFunctions::push_warning(String("EAWR-UI-FEATURES: ") + String::utf8(warning.c_str()));
                    ActiveSettings::set_features(std::move(features));
                }
            }
        }
        set_authored_tooltip_delay(delay);
        UtilityFunctions::print("EAWR startup tooltip delay: Tooltip_Delay ", delay,
            " ms, applied ", active_tooltip_delay_ms(), " ms");
    }
    apply_window_icon();

    // #8058 P6: the local perf telemetry feed, off unless --eawr-telemetry or the settings key names a directory. The
    // writer thread and its file exist only then; the sessions attach their rings to it when they start.
    {
        std::filesystem::path telemetry = options_->telemetry_dir;
        if (telemetry.empty()) {
            const auto* active = ActiveSettings::get();
            if (active != nullptr && active->diagnostics_telemetry && !active->diagnostics_telemetry->empty())
                telemetry = ViewerPath{*active->diagnostics_telemetry}.native();
        }
        if (!telemetry.empty()) {
            core::perf_diag::FeedOptions feed;
            feed.directory = ViewerPath::utf8(telemetry);
            feed.build = std::string(core::build_identity());
            const godot::Dictionary version = godot::Engine::get_singleton()->get_version_info();
            const String engine_text = version.get("string", String());
            feed.engine = std::string(engine_text.utf8().get_data());
            std::string error;
            if (core::perf_diag::FeedWriter::start_process(std::move(feed), error)) {
                core::perf_diag::FeedWriter::set_context_active(perf_context_fields());
                UtilityFunctions::print(String("EAWR telemetry feed on: ") + String::utf8(ViewerPath::utf8(telemetry).c_str()));
            }
            else UtilityFunctions::print(String("EAWR telemetry feed off: ") + String::utf8(error.c_str()));
        }
    }

    // The frame side of the diagnostics (--eawr-frame-diag, --eawr-frame-diag-csv) is read once at the host start. Before
    // this it was read when a map mode became ready, so a front-end run that never reached a map (or ended through the
    // window) had no csv path and wrote nothing; the file is written when the host leaves the tree (NOTIFICATION_EXIT_TREE).
    FrameDiag::instance().parse(OS::get_singleton()->get_cmdline_user_args());

    if (!configure_preview_render_overrides(arguments)) {
        status_message_ = "diagnostic overrides expect --eawr-diagnostic-vsync 0|1 and "
                          "--eawr-diagnostic-max-fps 0..1000";
        UtilityFunctions::printerr(String::utf8(status_message_.c_str()));
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }

    // #3165: the shared audio buses exist from the viewer's start, front end included; a run
    // without saved settings uses ST-A1's quieter master (BattleAudio and MenuAudio use these).
    if (!audio_buses::exist()) audio_buses::ensure(audio::MixLevels{});

    // Retail for every capture and test, enhanced for a player's view (#184), or what the
    // player chose (#2927); --eawr-render-profile wins over both.
    render_profile_detail::report_applies() = evidence_run && !options_->report_path.empty();
    apply_render_profile(*get_viewport(), startup_render_profile(requested_render_profile, saved_render_profile, {
        .interactive = options_->camera_interactive,
        .launcher_start = launcher_start,
        .self_test = options_->camera_input_selftest,
        .capture = !options_->capture_path.empty(),
        .resize_test = options_->window_resize_test.has_value(),
    }), profile_text_supersampling(options_->render_profile).value_or(saved_supersampling));

    // Run-local overrides apply after startup selection and survive later Options changes.
    if (options_->aa_switch || !options_->aa_msaa.empty() || !options_->aa_smaa.empty()) {
        apply_aa_override(*get_viewport(), *aa_override);
    }

    // The OS window still has the requested size (--resolution, else the
    // project's window size) here: a window manager's resize reaches Godot
    // only once the first frame processes events. Every mode below sizes its
    // capture from this viewport or re-pins it to its own fixed camera. The
    // host's own probes read the viewport back without a capture too: the
    // tactical camera, atlas and runtime exercises. Map, effect and unit modes
    // pin their own probes; an interactive run follows its window.
    const bool host_probe = options_->map_path.empty()
        && ((!options_->camera_mode.empty() && !options_->camera_interactive) || !options_->atlas_path.empty()
            || options_->renderer_runtime_test);
    if (!options_->capture_path.empty() || host_probe) {
        const Vector2 requested = get_viewport()->get_visible_rect().size;
        if (requested.x >= 1.0F && requested.y >= 1.0F) {
            pin_capture_viewport(*get_window(), static_cast<std::uint32_t>(requested.x),
                static_cast<std::uint32_t>(requested.y));
        }
    }

    // Interaction runs on the host tactical camera path, or with --eawr-map on
    // the map camera loop (MapMode checks its own --eawr-map-camera-config).
    // Atlas and effect modes own separate loops and are not interactive.
    const bool map_interaction = !options_->map_path.empty();
    if (options_->camera_interactive
        && (map_interaction
                ? (!options_->camera_mode.empty() || options_->camera_input_selftest
                    || !options_->atlas_path.empty() || EffectMode::requested())
                : (options_->camera_mode.empty() || ieq(options_->camera_mode, "unlocked")
                    || !options_->atlas_path.empty() || EffectMode::requested()))) {
        status_message_ = "--eawr-camera-interactive requires either --eawr-camera-mode land or space, "
                          "or --eawr-map with --eawr-map-camera-config, and no atlas or effect mode; "
                          "the unlocked mode is not interactive (free flight is toggled from land or space)";
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }

    if (!options_->skirmish_setup && !options_->front_end && (!options_->report_path.empty() || options_->startup_metrics))
        startup_trace.begin(false, process_start);
    // Resolve mounted mod identities once during viewer startup, before any screen opens.
    prime_mounted_mods(options_->game_root);
    if (options_->skirmish_setup || options_->front_end) {
        if (options_->front_end) begin_front_end_startup();
        else ready_battle_setup();
        return;
    }

    if (ready_requested_mode()) return;

    ready_replay_scene();
} catch (const std::exception& error) {
    status_message_ = std::string("Viewer startup failed: ") + error.what() +
        ". Check read permissions for this account and verify or repair the FoC installation.";
    UtilityFunctions::printerr(String::utf8(status_message_.c_str()));
    if (options_) static_cast<void>(write_report("failed"));
    stop(2);
}

void ViewerHost::begin_front_end_startup() {
    // The front end draws the menus itself and takes captures of its own; the setup screen
    // behind it only captures in the stand-alone mode.
    const bool front_end_fixture = options_->front_end && (!options_->capture_path.empty()
        || FrontEndMode::from_command_line(options_->capture_path, options_->game_root, options_->mod_root,
                                            options_->profile).test);
    const bool live_front_end = options_->front_end && !front_end_fixture;
    skirmish_setup_ = std::make_unique<SkirmishSetupMode>(SkirmishSetupMode::Options{
        options_->game_root, options_->mod_root, options_->report_path,
        options_->front_end ? std::filesystem::path{} : options_->capture_path,
        options_->profile, options_->cache_shaders, live_front_end, front_end_fixture});
    MenuTimeline::mark("setup_construct");
    if (!skirmish_setup_->prepare_startup(*this)) {
        status_message_ = skirmish_setup_->failure();
        // #6181: the log says why the neutral image stayed (ready() prints the same failure for the setup path).
        UtilityFunctions::printerr(String::utf8(status_message_.c_str()));
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    MenuTimeline::mark("startup_splash_prepared");
    get_viewport()->connect("size_changed", callable_mp(this, &ViewerHost::on_startup_viewport_size_changed));
    startup_splash_pending_ = true;
}

void ViewerHost::cancel_solo_preparation() {
    if (solo_preparation_) solo_preparation_->release();
}

void ViewerHost::cancel_early_preparations() {
    if (skirmish_setup_) skirmish_setup_->cancel_land_preload();
    cancel_solo_preparation();
    cancel_skirmish_preparation();
}

void ViewerHost::cancel_skirmish_preparation() {
    if (skirmish_preparation_) skirmish_preparation_->release();
}

namespace {
// The inputs the early preparation leaves at their defaults: the battle never takes it with one of them, so none is made.
bool skirmish_early_allowed() {
    static const bool allowed = [] {
        const auto arguments = viewer_profile_arguments();
        for (const char* name : {"--eawr-skirmish-destroyed-planet", "--eawr-skirmish-tsw-conflict", "--eawr-skirmish-credits"})
            if (arguments.has(name)) return false;
        return true;
    }();
    return allowed;
}
} // namespace

// The model budget Start's load would apply, option included (the last one wins, as in the battle's own parse).
std::uint64_t skirmish_early_model_budget() {
    static const std::uint64_t budget = [] {
        const auto arguments = viewer_profile_arguments();
        std::optional<std::uint64_t> override_bytes;
        for (int64_t index = 0; index + 1 < arguments.size(); ++index) {
            if (arguments[index] != godot::String("--eawr-model-cache-load-budget")) continue;
            override_bytes = viewer::parse_model_cache_load_budget(
                std::string_view(godot::String(arguments[++index]).utf8().get_data()));
        }
        return viewer::battle_model_load_budget(override_bytes);
    }();
    return budget;
}

static bool skirmish_early_effect_models() {
    static const bool enabled = [] {
        const auto arguments = viewer_profile_arguments();
        bool on = true;
        for (int64_t index = 0; index + 1 < arguments.size(); ++index)
            if (arguments[index] == godot::String("--eawr-effect-models-ahead")) on = arguments[index + 1] != godot::String("off");
        return on;
    }();
    return enabled;
}

void ViewerHost::offer_skirmish_preparation() {
    if (!skirmish_preparation_ || !skirmish_setup_) return;
    auto options = skirmish_early_allowed() && options_->cache_content && !skirmish_setup_->lan_match()
        ? skirmish_setup_->previewed_start() : std::nullopt;
    const auto content = skirmish_setup_->content();
    if (!options || !content) {
        skirmish_preparation_->release();
        return;
    }
    auto request = skirmish_early_request(content, std::move(*options));
    request.model_load_budget = skirmish_early_model_budget();
    request.effect_models_ahead = skirmish_early_effect_models();
    request.manual_abilities = local_manual_abilities();
    skirmish_preparation_->offer(std::move(request));
}

void ViewerHost::ready_battle_setup() {
    if (!skirmish_setup_) {
        skirmish_setup_ = std::make_unique<SkirmishSetupMode>(SkirmishSetupMode::Options{
            options_->game_root, options_->mod_root, options_->report_path, options_->capture_path,
            options_->profile, options_->cache_shaders, false, false});
        MenuTimeline::mark("setup_construct");
    }
    if (!skirmish_preparation_) skirmish_preparation_ = std::make_shared<SkirmishPreparation>();
    if (!skirmish_setup_->ready(*this)) {
        status_message_ = skirmish_setup_->failure();
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    MenuTimeline::mark("setup_ready");
    MenuTimeline::report("setup_ready");
    gpu_memory_trace.sample("setup_ready");
    if (options_->front_end) {
        skirmish_setup_->leave();
        auto front_options = FrontEndMode::from_command_line(
            options_->capture_path, options_->game_root, options_->mod_root, options_->profile);
        // The campaign hand-offs: a refused start owns only its own subtree and leaves the menu usable.
        // Win 9: the campaign the staging screen shows is prepared before Start; one owner for every launcher below.
        solo_preparation_ = std::make_shared<SoloPreparation>();
        const auto preparation = solo_preparation_;
        const auto start_galactic = [this](GalacticMode::Options campaign_options) {
            // Only the campaign screen's Start takes the early preparation (in ready()); a saved game cancels it.
            cancel_skirmish_preparation();
            skirmish_setup_->cancel_land_preload();
            if (!campaign_options.prepared_campaign) cancel_solo_preparation();
            register_gc_setup_memory(skirmish_setup_->content());
            campaign_options.game_root = options_->game_root;
            campaign_options.mod_root = options_->mod_root;
            auto* campaign_host = memnew(Node3D);
            add_child(campaign_host);
            auto campaign = std::make_unique<GalacticMode>(std::move(campaign_options));
            if (!campaign->ready(*campaign_host)) {
                const std::string reason = campaign->failure();
                campaign.reset();
                remove_child(campaign_host);
                memdelete(campaign_host);
                return reason.empty() ? std::string("The campaign could not be started.") : reason;
            }
            galactic_mode_ = std::move(campaign);
            galactic_host_ = campaign_host;
            return std::string{};
        };
        front_options.saved_game_launcher = [this, start_galactic](const presentation::ui::SavedGameRequest& request) {
            const auto slot = platform::read_save_slot(ViewerPath::utf8(request.directory), request.name);
            if (!slot) return std::string("The selected save no longer exists.");
            if (slot.value().skirmish) return queue_saved_battle(request);
            auto campaign_options = GalacticMode::from_command_line();
            campaign_options.restore_save = GalacticMode::Options::RestoreSave{request.directory, request.name};
            // #8577: the restore shares the menu's immutable content when the chain matches (mount() falls
            // back to a fresh mount otherwise); a second Vfs + catalogue copy would stay resident beside it.
            if (!viewer_profile_arguments().has("--eawr-gc-fresh-content"))
                campaign_options.setup_content = skirmish_setup_->content();
            return start_galactic(std::move(campaign_options));
        };
        // MNU-34: the staging screen's chosen campaign entry (WGP-29: the set's entry of the chosen
        // faction). The faction needs no option of its own: the entry names it. The chosen difficulty level
        // (CGS-26) and the accepted technology options (WGP-190) cross the same campaign-creation boundary.
        const auto options_for = [this](GalacticMode::Options campaign_options,
                                         const presentation::ui::CampaignStartRequest& request) {
            campaign_options.campaign = request.campaign;
            campaign_options.difficulty_level = request.difficulty;
            campaign_options.custom_economy = request.economy;
            campaign_options.handoff_tech = request.handoff_tech;
            // Load-only diagnostic control: both paths run in the same binary for paired receipts.
            if (!viewer_profile_arguments().has("--eawr-gc-fresh-content"))
                campaign_options.setup_content = skirmish_setup_->content();
            return campaign_options;
        };
        front_options.campaign_launcher = [start_galactic, options_for, preparation](
                                              const presentation::ui::CampaignStartRequest& request) {
            auto campaign_options = options_for(GalacticMode::from_command_line(), request);
            campaign_options.prepared_campaign = preparation;
            return start_galactic(std::move(campaign_options));
        };
        front_options.campaign_previewed = [options_for, preparation, base = GalacticMode::from_command_line()](
                                               const std::optional<presentation::ui::CampaignStartRequest>& request) {
            if (!request) { preparation->release(); return; }
            const auto campaign_options = options_for(base, *request);
            if (!campaign_options.setup_content) return;
            preparation->offer(GalacticMode::solo_request(campaign_options, campaign_options.setup_content));
        };
        front_end_ = std::make_unique<FrontEndMode>(std::move(front_options));
        if (!front_end_->ready(*this, *skirmish_setup_)) {
            status_message_ = front_end_->failure();
            UtilityFunctions::printerr(String::utf8(status_message_.c_str()));
            static_cast<void>(write_report("failed"));
            stop(2);
            return;
        }
        MenuTimeline::mark("front_end_ready");
        MenuTimeline::report("front_end_ready");
    }
    const auto startup_resize = callable_mp(this, &ViewerHost::on_startup_viewport_size_changed);
    if (get_viewport()->is_connected("size_changed", startup_resize))
        get_viewport()->disconnect("size_changed", startup_resize);
    skirmish_setup_->dismiss_startup();
    skirmish_setup_->start_button()->connect("pressed", callable_mp(this, &ViewerHost::on_skirmish_start));
    set_process_input(true);
    set_process_unhandled_input(true);
    get_viewport()->connect("size_changed", callable_mp(this, &ViewerHost::on_map_viewport_size_changed));
    return;
}

bool ViewerHost::ready_requested_mode() {
    if (ShaderProbeMode::requested()) {
        shader_probe_mode_ = std::make_unique<ShaderProbeMode>();
        if (!shader_probe_mode_->ready(*this)) stop(2);
        return true;
    }

    if (UnitMode::requested()) {
        unit_mode_ = std::make_unique<UnitMode>(UnitMode::from_command_line());
        if (!unit_mode_->ready(*this)) stop(2);
        return true;
    }

    if (EffectMode::requested()) {
        effect_mode_ = std::make_unique<EffectMode>(EffectMode::from_command_line());
        if (!effect_mode_->ready(*this)) stop(2);
        return true;
    }

    if (FontMode::requested()) {
        font_mode_ = std::make_unique<FontMode>(FontMode::from_command_line());
        if (!font_mode_->ready(*this)) stop(2);
        return true;
    }

    if (UiGalleryMode::requested()) {
        ui_gallery_mode_ = std::make_unique<UiGalleryMode>(UiGalleryMode::from_command_line());
        if (!ui_gallery_mode_->ready(*this)) stop(2);
        return true;
    }

    if (LanLobbyMode::requested()) {
        lan_lobby_mode_ = std::make_unique<LanLobbyMode>(LanLobbyMode::from_command_line());
        if (!lan_lobby_mode_->ready(*this)) stop(2);
        return true;
    }

    if (GalacticMode::requested()) {
        galactic_mode_ = std::make_unique<GalacticMode>(GalacticMode::from_command_line());
        if (!galactic_mode_->ready(*this)) {
            stop(2);
            return true;
        }
        set_process_input(true);
        set_process_unhandled_input(true);
        return true;
    }

    if (OptionsMode::requested()) {
        options_mode_ = std::make_unique<OptionsMode>(OptionsMode::from_command_line());
        if (!options_mode_->ready(*this)) stop(2);
        return true;
    }

    if (AttractRunner::requested()) {
        AttractRunner::Options attract = AttractRunner::from_command_line();
        if (attract.game_root.empty()) attract.game_root = options_->game_root;
        if (attract.mod_root.empty()) attract.mod_root = options_->mod_root;
        if (attract.profile.empty()) attract.profile = options_->profile;
        attract_runner_ = std::make_unique<AttractRunner>(std::move(attract));
        set_process_input(true);
        set_process_unhandled_input(true);
        return true;
    }

    if (InputRoutingMode::requested()) {
        input_routing_mode_ = std::make_unique<InputRoutingMode>(InputRoutingMode::from_command_line());
        if (!input_routing_mode_->ready(*this)) stop(2);
        return true;
    }

    if (!options_->map_path.empty()) {
        map_mode_ = std::make_unique<MapMode>(MapMode::Options{
            .game_root = options_->game_root,
            .mod_root = options_->mod_root,
            .profile = options_->profile,
            .map_path = options_->map_path,
            .campaign_briefing_movie = {}, .report_path = options_->report_path,
            .capture_path = options_->capture_path,
            .warmup_frames = 30,
            .timed_frames = 120,
            .populate = {}, .effect_alt = {}, .effect_lod = {}, .lighting = {}, .shadows = {}, .environment = {}, .interactive = options_->camera_interactive,
            .camera_zoom = options_->camera_zoom_requested
                ? std::optional<float>(options_->camera_zoom) : std::nullopt,
            .setup = {}, .content = {}, .shaders = options_->cache_shaders ? std::make_shared<GodotShaderCache>() : nullptr,
         .controller_names = {}, .observer_names = {}, .borrowed_battle = {}, .borrowed_feed = {}, .lan = {}, .replay_input = {},
         .battle_save_input = {}, .battle_save_view = {}, .battle_load = {}, .attract = {}});
        if (!map_mode_->ready(*this)) {
            stop(2);
            return true;
        }
        get_viewport()->connect("size_changed",
            callable_mp(this, &ViewerHost::on_map_viewport_size_changed));
        if (options_->camera_interactive) {
            UtilityFunctions::print("EAWR interactive map camera: pan with WASD, arrows or the screen edge, "
                                    "zoom with the wheel or PageUp/PageDown, rotate with middle-drag, "
                                    "pan with Alt and mouse motion, "
                                    "Home resets; close the window to exit (bindings are project-authored)");
        }
        return true;
    }

    if (!options_->camera_mode.empty()) {
        renderer_ = std::make_unique<GodotRenderer>(*this);
        if (!start_tactical_camera()
            || (options_->camera_interactive && !start_camera_interaction())) {
            static_cast<void>(write_report("failed"));
            stop(2);
        }
        return true;
    }

    if (!options_->atlas_path.empty()) {
        renderer_ = std::make_unique<GodotRenderer>(*this);
        if (!start_atlas_overlay()) {
            static_cast<void>(write_report("failed"));
            stop(2);
        }
        return true;
    }

    if (options_->renderer_runtime_test) {
        runtime_exercise_ = true;
        const auto shaders = options_->cache_shaders ? std::make_shared<GodotShaderCache>() : nullptr;
        renderer_ = std::make_unique<GodotRenderer>(*this, shaders);
        if (!start_renderer_runtime_exercise(shaders)) {
            static_cast<void>(write_report("failed"));
            stop(2);
        }
        return true;
    }

    return false;
}

void ViewerHost::ready_replay_scene() {
    if (!load_replay()) {
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }
    const bool headless = utf8(DisplayServer::get_singleton()->get_name()) == "headless";
    if (headless || options_->headless_probe) {
        const auto scene = read_bytes(options_->scene_path);
        scene_hash_ = scene ? hash_bytes(*scene) : std::string{};
        if (scene_hash_ != expected_scene_hash) {
            status_message_ = "common scene missing or SHA-256 mismatch";
            static_cast<void>(write_report("failed"));
            stop(2);
            return;
        }
        stop(write_report("headless_startup_and_core_replay_passed") ? 0 : 2);
        return;
    }
    if (!load_scene()) {
        static_cast<void>(write_report("failed"));
        stop(2);
        return;
    }

    renderer_ = std::make_unique<GodotRenderer>(*this);
    std::set<sim::AssetId> asset_ids;
    for (const auto& snapshot : snapshots_) {
        for (const sim::RenderInstance& instance : snapshot->instances()) {
            asset_ids.insert(instance.asset_id);
        }
    }
    for (const sim::AssetId asset_id : asset_ids) {
        auto upload = renderer_->upload(asset_id, model_, texture_, material_);
        if (!upload) {
            status_message_ = core::format_diagnostic(upload.error());
            static_cast<void>(write_report("failed"));
            stop(2);
            return;
        }
    }
    renderer_->set_camera(capture_camera_);
    renderer_->submit(snapshots_.front());
    if (!apply_animation_pose(snapshots_.front())) {
        static_cast<void>(write_report("failed"));
        stop(2);
    }
}
} // namespace eawr::presentation::godot_backend
