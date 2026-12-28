#include "viewer_profile_arguments.hpp"
#include "settings_store.hpp"

#include "audio_buses.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "viewer_path.hpp"
#include "window_settle.hpp"

#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/presentation/ui/text_file.hpp"
#include "eawr/presentation/ui/tooltip_delay.hpp"

#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
namespace ui = presentation::ui;

namespace {
ui::FramePacingOverride diagnostic_pacing;
} // namespace

void set_diagnostic_pacing(const ui::FramePacingOverride& pacing) noexcept { diagnostic_pacing = pacing; }

namespace {
struct TextureDetail final {
    std::mutex mutex; // a load may apply it on its worker
    bool pinned{true};
    std::array<int, 4> mip_levels{}; // none left out until a mounted table is read
};
TextureDetail& texture_detail() {
    static TextureDetail value;
    return value;
}

// The new floor when it changed.
std::optional<std::uint32_t> set_texture_floor(const ui::VideoSettings& video, const std::array<int, 4>& mip_levels) {
    const auto drop = static_cast<std::uint32_t>(std::clamp(ui::texture_mip_floor(video, mip_levels), 0, 4));
    if (GodotRenderer::gpu_memory().budget.minimum_drop == drop) return std::nullopt;
    GodotRenderer::set_texture_mip_drop(drop);
    return drop;
}
} // namespace

void unpin_texture_detail() {
    TextureDetail& detail = texture_detail();
    const std::lock_guard lock(detail.mutex);
    detail.pinned = false;
}

void apply_texture_detail(const std::array<int, 4>& mip_levels) {
    const auto* settings = ActiveSettings::get();
    TextureDetail& detail = texture_detail();
    const std::lock_guard lock(detail.mutex);
    if (settings == nullptr || detail.pinned) return;
    detail.mip_levels = mip_levels;
    if (const auto drop = set_texture_floor(settings->video, mip_levels))
        godot::UtilityFunctions::print("EAWR texture detail: ", static_cast<std::int64_t>(*drop), " top mip levels left out");
}

// In the engine's ordinary full screen macOS slides the Dock and the menu bar in at the screen edges, where the player scrolls the
// map. Its exclusive mode keeps the menu bar away and gives it back afterwards; cover_dock does the rest.
#ifdef __APPLE__
constexpr auto full_screen_mode = godot::DisplayServer::WINDOW_MODE_EXCLUSIVE_FULLSCREEN;
#else
constexpr auto full_screen_mode = godot::DisplayServer::WINDOW_MODE_FULLSCREEN;
#endif

int selection_mouse_number(const int button) noexcept {
    if (button >= 1 && button <= 3) return button;
    return button >= 8 ? button - 4 : 0;
}

std::string keyboard_key_label(const std::string_view physical_chord) {
    std::string label(physical_chord);
    if (label.empty()) return label;
    const char letter = label.back();
    if (letter < 'A' || letter > 'Z' || (label.size() != 1 && label[label.size() - 2] != '+')) return label;
    auto* display = godot::DisplayServer::get_singleton();
    auto* os = godot::OS::get_singleton();
    if (!display || !os) return label;
    const auto physical = static_cast<godot::Key>(static_cast<int64_t>(godot::KEY_A) + letter - 'A');
    const auto layout = display->keyboard_get_keycode_from_physical(physical);
    if (layout == godot::KEY_NONE) return label;
    const godot::CharString converted = os->get_keycode_string(layout).utf8();
    label.replace(label.size() - 1, 1, converted.get_data());
    return label;
}

std::string camera_keys_help(const ui::PlayerSettings& settings) {
    std::string result = "Pan: Arrows";
    if (settings.camera_wasd) result += " / " + keyboard_key_label("W") + keyboard_key_label("A")
        + keyboard_key_label("S") + keyboard_key_label("D");
    // KM-B6: once a scroll row holds the player's own key, name the four rows' keys instead.
    constexpr std::array<const char*, 4> scroll{"SCROLL_UP", "SCROLL_DOWN", "SCROLL_LEFT", "SCROLL_RIGHT"};
    if (std::any_of(scroll.begin(), scroll.end(), [&](const char* command) { return settings.keys.contains(command); })) {
        result = "Pan:";
        for (const char* command : scroll) {
            const std::string key = ui::effective_key_text(settings, command);
            result += " " + (key.empty() ? std::string("-") : keyboard_key_label(key));
        }
    }
    for (const auto& [command, caption] : std::array<std::pair<const char*, const char*>, 3>{{
             {"ATTACK", "Attack"}, {"STOP", "Stop"}, {"WAYPOINT", "Waypoint"}}}) {
        const std::string key = ui::effective_key_text(settings, command);
        result += "   " + std::string(caption) + ": " + (key.empty() ? std::string("-") : keyboard_key_label(key));
    }
    return result;
}

namespace {

// The settings the player's view applies (ActiveSettings). Set on the main thread at start-up
// and read where the engine objects are made, also on the main thread.
std::optional<ui::PlayerSettings>& active_storage() {
    static std::optional<ui::PlayerSettings> storage;
    return storage;
}

ui::RevisedFeaturePolicy& active_features() {
    static ui::RevisedFeaturePolicy features = ui::default_revised_features();
    return features;
}

std::optional<ui::PlayerSettings>& resolved_storage() {
    static std::optional<ui::PlayerSettings> storage;
    return storage;
}

void resolve_active_settings() {
    resolved_storage() = active_storage();
    if (resolved_storage()) ui::apply_revised_features(*resolved_storage(), active_features());
}

std::uint64_t& active_generation() {
    static std::uint64_t generation = 0;
    return generation;
}

VideoApplyCounts display_applies;

// The whole monitor rectangles (what a saved window place names), in the window system's desktop pixels.
std::vector<ui::ScreenArea> monitor_rects(godot::DisplayServer& display) {
    std::vector<ui::ScreenArea> monitors;
    for (int index = 0; index < display.get_screen_count(); ++index) {
        const godot::Vector2i origin = display.screen_get_position(index);
        const godot::Vector2i size = display.screen_get_size(index);
        monitors.push_back({origin.x, origin.y, size.x, size.y});
    }
    return monitors;
}

// The game's own saved window place, or nothing (first run, a damaged file).
std::optional<ui::SavedWindow> load_saved_window(const std::filesystem::path& settings_file) {
    const std::optional<std::string> text = ui::read_text_file(window_memory_file(settings_file));
    return text ? ui::parse_saved_window(*text) : std::nullopt;
}

// Puts the whole windowed frame on the monitor the game last used (its own saved place, else the current monitor),
// at its saved position when that still fits, else centred; only moved as far as needed. The size shrinks to the
// usable area. Returns the report line, empty when nothing moved. The pure rules are ui::startup_window_place and
// ui::place_window; this only reads the window system's rectangles and applies the result.
std::string fit_window_to_screen(godot::DisplayServer& display, const bool start, const std::optional<ui::SavedWindow>& saved) {
    const int count = display.get_screen_count();
    if (count <= 0) return {};
    std::vector<ui::ScreenArea> screens;
    for (int index = 0; index < count; ++index) {
        const godot::Rect2i rect = display.screen_get_usable_rect(index);
        screens.push_back({rect.position.x, rect.position.y, rect.size.x, rect.size.y});
    }
    const godot::Vector2i size = display.window_get_size();
    const godot::Vector2i position = display.window_get_position();
    const godot::Vector2i outer = display.window_get_position_with_decorations();
    const godot::Vector2i outer_size = display.window_get_size_with_decorations();
    const auto inset = [](const int value) { return std::max(value, 0); };
    const ui::FrameInsets frame{inset(position.x - outer.x), inset(position.y - outer.y),
                                inset(outer.x + outer_size.x - position.x - size.x),
                                inset(outer.y + outer_size.y - position.y - size.y)};
    const int current = display.window_get_current_screen();
    const ui::StartupPlace place_at = start ? ui::startup_window_place(saved, monitor_rects(display), current)
                                            : ui::StartupPlace{static_cast<std::size_t>(std::max(current, 0)), std::make_pair(position.x, position.y)};
    const ui::WindowPlacement place = ui::place_window({size.x, size.y}, frame, screens, place_at.screen, place_at.keep);
    const bool resized = place.width != size.x || place.height != size.y;
    const bool moved = place.x != position.x || place.y != position.y;
    if (resized) display.window_set_size(godot::Vector2i(place.width, place.height));
    if (moved) display.window_set_position(godot::Vector2i(place.x, place.y));
    if (!resized && !moved) return {};
    return "window: placed at " + std::to_string(place.x) + "," + std::to_string(place.y) + " ("
        + std::to_string(place.width) + "x" + std::to_string(place.height) + ") on screen "
        + std::to_string(display.window_get_current_screen());
}

WindowSettle window_settle;

std::int64_t now_ms() { return static_cast<std::int64_t>(godot::Time::get_singleton()->get_ticks_msec()); }

} // namespace

void fit_settled_window() {
    if (!window_settle.waiting()) return;
    auto* display = godot::DisplayServer::get_singleton();
    if (display == nullptr || display->window_get_mode() != godot::DisplayServer::WINDOW_MODE_WINDOWED) {
        window_settle.cancel();
        return;
    }
    const godot::Vector2i at = display->window_get_position();
    const godot::Vector2i size = display->window_get_size();
    if (!window_settle.settled(now_ms(), {at.x, at.y, size.x, size.y})) return;
    if (const std::string line = fit_window_to_screen(*display, false, std::nullopt); !line.empty())
        godot::UtilityFunctions::print("EAWR after full screen: ", godot::String::utf8(line.c_str()));
}

std::filesystem::path SettingsStore::file() const {
    if (!file_.empty()) return file_;
    const godot::String path = godot::ProjectSettings::get_singleton()->globalize_path("user://eawr-settings.cfg");
    const godot::CharString utf8 = path.utf8();
    return ViewerPath{std::string(utf8.get_data(), static_cast<std::size_t>(utf8.length()))}.native();
}

bool SettingsStore::exists() const {
    std::error_code error;
    return std::filesystem::is_regular_file(file(), error);
}

ui::SettingsLoad SettingsStore::load() const {
    const std::optional<std::string> text = ui::read_text_file(file());
    if (!text) {
        ui::SettingsLoad missing;
        missing.defaulted = true;
        return missing;
    }
    return ui::parse_settings(*text);
}

bool SettingsStore::save(const ui::PlayerSettings& settings, std::string& error) const {
    return ui::write_text_file_atomic(file(), ui::serialize_settings(settings), error);
}

const ui::PlayerSettings* ActiveSettings::get() noexcept {
    return resolved_storage() ? &*resolved_storage() : nullptr;
}

const ui::PlayerSettings* ActiveSettings::stored() noexcept {
    return active_storage() ? &*active_storage() : nullptr;
}

const ui::RevisedFeaturePolicy& ActiveSettings::features() noexcept { return active_features(); }

void ActiveSettings::set_features(ui::RevisedFeaturePolicy features) {
    active_features() = std::move(features);
    resolve_active_settings();
    ++active_generation();
}

namespace {
std::int32_t authored_tooltip_delay = ui::tooltip_delay_reset_ms;
void apply_tooltip_delay_setting() {
    if (auto* project = godot::ProjectSettings::get_singleton())
        project->set_setting("gui/timers/tooltip_delay_sec", static_cast<double>(active_tooltip_delay_ms()) / 1000.0);
}
}

std::uint64_t active_tooltip_delay_ms() noexcept {
    const auto* active = ActiveSettings::get();
    return ui::tooltip_delay_gate_ms(ui::selected_tooltip_delay_ms(authored_tooltip_delay, active && active->gameplay.delay_tooltips));
}

void set_authored_tooltip_delay(const std::int32_t delay_ms) {
    authored_tooltip_delay = delay_ms;
    apply_tooltip_delay_setting();
}

void ActiveSettings::set(ui::PlayerSettings settings) {
    active_storage() = std::move(settings);
    resolve_active_settings();
    ++active_generation();
    apply_tooltip_delay_setting();
}

void ActiveSettings::clear() noexcept {
    active_storage().reset();
    resolved_storage().reset();
    ++active_generation();
    apply_tooltip_delay_setting();
}

std::uint64_t ActiveSettings::generation() noexcept { return active_generation(); }

double audio_gain(const int percent) noexcept { return ui::volume_gain(percent); }

audio::MixLevels mix_levels(const ui::AudioSettings& audio) noexcept {
    audio::MixLevels levels;
    levels.master = audio_gain(audio.master_percent);
    levels.sfx = audio_gain(audio.sfx_percent);
    levels.speech = audio_gain(audio.speech_percent);
    levels.music = audio_gain(audio.music_percent);
    return levels;
}

void apply_audio(const ui::AudioSettings& audio, ApplyReport& report) {
    godot::AudioServer* server = godot::AudioServer::get_singleton();
    if (server == nullptr) {
        report.skipped.emplace_back("audio: no audio server");
        return;
    }
    // The buses exist from the viewer's start (audio_buses.hpp); a run that skipped that opens
    // them here, so the front end's music and a later battle hear the same levels.
    audio_buses::ensure(mix_levels(audio));
    report.applied.emplace_back("audio: " + std::to_string(audio_buses::count) + " bus level(s)");
}

VideoApplyCounts video_apply_counts() noexcept { return display_applies; }

std::filesystem::path window_memory_file(const std::filesystem::path& settings_file) {
    return settings_file.parent_path() / "eawr-window.cfg";
}

void save_window_memory(const std::filesystem::path& settings_file) {
    godot::DisplayServer* display = godot::DisplayServer::get_singleton();
    if (display == nullptr || display->get_name() == godot::String("headless") || display->get_screen_count() <= 0) return;
    const auto engine_mode = display->window_get_mode();
    const ui::ExitWindowMode mode = engine_mode == godot::DisplayServer::WINDOW_MODE_MINIMIZED ? ui::ExitWindowMode::minimized
        : engine_mode == godot::DisplayServer::WINDOW_MODE_WINDOWED                         ? ui::ExitWindowMode::windowed
                                                                                            : ui::ExitWindowMode::other;
    if (mode == ui::ExitWindowMode::minimized) return;
    const int current = std::clamp(display->window_get_current_screen(), 0, display->get_screen_count() - 1);
    const godot::Vector2i origin = display->screen_get_position(current);
    const godot::Vector2i size = display->screen_get_size(current);
    const godot::Vector2i position = display->window_get_position();
    const auto place = ui::window_to_save(mode, {origin.x, origin.y, size.x, size.y}, std::make_pair(position.x, position.y),
                                          mode == ui::ExitWindowMode::other ? load_saved_window(settings_file) : std::nullopt);
    if (!place) return;
    std::string error;
    static_cast<void>(ui::write_text_file_atomic(window_memory_file(settings_file), ui::serialize_saved_window(*place), error));
}

void apply_startup_video(const ui::SettingsLoad& loaded, const SettingsStore& store, ApplyTargets targets, ApplyReport& report) {
    // A run that applies the window (not a capture or test run) also places it: on the monitor the game last used (its
    // own saved place only; never the launcher's) at its saved position, whole frame visible, with or without saved
    // settings. Without them the window keeps its launch size.
    const bool place = targets.window;
    godot::DisplayServer* display = godot::DisplayServer::get_singleton();
    const bool real_display = display && display->get_name() != godot::String("headless") && display->get_screen_count() > 0;
    const std::optional<ui::SavedWindow> saved = place && real_display ? load_saved_window(store.file()) : std::nullopt;
    // Move before applying the saved size: a smaller initial monitor must not shrink a size that fits the saved
    // monitor. Reading frame insets afterwards also follows the destination monitor's DPI. A full-screen start goes
    // to the saved monitor too, since full screen takes the monitor the window is on.
    if (place && real_display) {
        const int current = display->window_get_current_screen();
        const auto where = ui::startup_window_place(saved, monitor_rects(*display), current);
        if (static_cast<int>(where.screen) != current) display->window_set_current_screen(static_cast<int>(where.screen));
    }
    if (loaded.defaulted) {
        targets.window = false;
        targets.texture_detail = false;
    }
    apply_video(loaded.settings.video, targets, report);
    if (!place || !real_display) return;
    const auto mode = display->window_get_mode();
    if (mode != godot::DisplayServer::WINDOW_MODE_WINDOWED) return;
    // macOS counts window sizes in real pixels, two to a point on a Retina screen: the launch size would be a quarter of
    // the area it has elsewhere. Without saved settings it counts in points; the fit below keeps it on the screen.
    if (loaded.defaulted && display->get_name() == godot::String("macOS")) {
        const float scale = display->screen_get_scale(display->window_get_current_screen());
        if (scale > 1.0F) {
            const godot::Vector2i size = display->window_get_size();
            display->window_set_size(godot::Vector2i(static_cast<int>(static_cast<float>(size.x) * scale),
                                                     static_cast<int>(static_cast<float>(size.y) * scale)));
        }
    }
    if (const std::string line = fit_window_to_screen(*display, true, saved); !line.empty()) report.applied.push_back(line);
}

void apply_video(const ui::VideoSettings& video, const ApplyTargets& targets, ApplyReport& report) {
    if (targets.texture_detail) {
        TextureDetail& detail = texture_detail();
        const std::lock_guard lock(detail.mutex);
        const auto drop = detail.pinned ? std::nullopt : set_texture_floor(video, detail.mip_levels);
        if (drop)
            report.applied.emplace_back("texture mip drop: " + std::to_string(*drop));
    }
    godot::DisplayServer* display = godot::DisplayServer::get_singleton();
    if (display == nullptr) {
        report.skipped.emplace_back("video: no display server");
        return;
    }
    if (targets.vsync) {
        // ST-V5: request FIFO directly; repeating an unsupported mode can recreate the swapchain.
        const bool vsync = ui::effective_vsync(video, diagnostic_pacing);
        const auto desired = vsync ? godot::DisplayServer::VSYNC_ENABLED : godot::DisplayServer::VSYNC_DISABLED;
        if (display->window_get_vsync_mode() != desired) {
            display->window_set_vsync_mode(desired);
            ++display_applies.vsync;
            report.applied.emplace_back(std::string("vsync: ") + (vsync ? "on" : "off"));
        }
    } else {
        report.skipped.emplace_back("vsync: not applied in this run");
    }
    if (!targets.window) {
        report.skipped.emplace_back("window: not applied in this run");
        return;
    }
    const auto mode = display->window_get_mode();
    const bool windowed = mode != godot::DisplayServer::WINDOW_MODE_FULLSCREEN
        && mode != godot::DisplayServer::WINDOW_MODE_EXCLUSIVE_FULLSCREEN;
    bool window_changed = false;
    if (video.windowed) {
        if (!windowed) {
            display->window_set_mode(godot::DisplayServer::WINDOW_MODE_WINDOWED);
#ifdef __APPLE__
            window_settle.start(now_ms());
#endif
            ++display_applies.window_mode;
            window_changed = true;
        }
        if (display->window_get_size() != godot::Vector2i(video.window_width, video.window_height)) {
            display->window_set_size(godot::Vector2i(video.window_width, video.window_height));
            ++display_applies.window_size;
            window_changed = true;
        }
        if (window_changed) {
            report.applied.emplace_back("window: " + std::to_string(video.window_width) + "x"
                                       + std::to_string(video.window_height));
            // A bigger window grows from its top-left corner: pull it back onto the screen.
            if (display->get_name() != godot::String("headless")) {
                if (const std::string line = fit_window_to_screen(*display, false, std::nullopt); !line.empty())
                    report.applied.push_back(line);
            }
        }
    } else {
        // The window system keeps the display's own resolution in full screen; the chosen
        // full-screen size is stored for the player but not applied (ST-V1).
        if (windowed) {
            display->window_set_mode(full_screen_mode);
            ++display_applies.window_mode;
            report.applied.emplace_back("window: full screen");
        }
    }
}

void update_frame_pacing(const ui::VideoSettings& video, const bool menu) {
    const godot::DisplayServer* display = godot::DisplayServer::get_singleton();
    godot::Engine* engine = godot::Engine::get_singleton();
    if (display == nullptr || engine == nullptr) return;
    const bool focused = display->window_is_focused()
        && display->window_get_mode() != godot::DisplayServer::WINDOW_MODE_MINIMIZED;
    auto effective = video;
    if (const auto& launch = viewer_profile_options().launch; launch && launch->frame_rate_limit)
        effective.frame_rate_limit = *launch->frame_rate_limit;
    const int cap = ui::resolved_frame_rate_cap(effective, diagnostic_pacing,
        [&] { return static_cast<double>(display->screen_get_refresh_rate(display->window_get_current_screen())); }, menu, focused);
    if (engine->get_max_fps() != cap) engine->set_max_fps(cap);
}

RenderProfile resolve_render_profile(const ui::RenderProfileSetting setting, const RenderProfile fallback) noexcept {
    switch (setting) {
    case ui::RenderProfileSetting::retail: return RenderProfile::retail;
    case ui::RenderProfileSetting::low: return RenderProfile::low;
    case ui::RenderProfileSetting::medium: return RenderProfile::medium;
    case ui::RenderProfileSetting::high: return RenderProfile::high;
    case ui::RenderProfileSetting::automatic: break;
    }
    return fallback;
}

ui::RenderProfileSetting setting_of(const RenderProfile profile) noexcept {
    switch (profile) {
    case RenderProfile::retail: return ui::RenderProfileSetting::retail;
    case RenderProfile::enhanced: return ui::RenderProfileSetting::medium;
    case RenderProfile::low: return ui::RenderProfileSetting::low;
    case RenderProfile::medium: return ui::RenderProfileSetting::medium;
    case RenderProfile::high: return ui::RenderProfileSetting::high;
    }
    return ui::RenderProfileSetting::automatic;
}

DisplayFacts display_facts() {
    DisplayFacts facts;
    const godot::DisplayServer* display = godot::DisplayServer::get_singleton();
    if (display == nullptr) return facts;
    const godot::Vector2i screen = display->screen_get_size();
    const godot::Vector2i window = display->window_get_size();
    facts.screen = {screen.x, screen.y};
    facts.window = {window.x, window.y};
    const auto mode = display->window_get_mode();
    facts.windowed = mode != godot::DisplayServer::WINDOW_MODE_FULLSCREEN
        && mode != godot::DisplayServer::WINDOW_MODE_EXCLUSIVE_FULLSCREEN;
    facts.vsync = display->window_get_vsync_mode() != godot::DisplayServer::VSYNC_DISABLED;
    return facts;
}

} // namespace eawr::presentation::godot_backend
