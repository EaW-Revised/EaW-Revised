#pragma once

// #2927: the viewer's side of the player settings (docs/ui/ui-settings.md). The record, its
// text form and the defaults are engine-free (eawr/presentation/ui/settings.hpp); this file
// stores the record in the user's data folder and applies it to the engine: the audio buses,
// the window and vsync, and the render profile. Settings are UI state (UI-C2): nothing here
// reaches the simulation, a replay or a hash.

#include "camera_input.hpp"
#include "render_profile.hpp"

#include "eawr/presentation/audio/sfx.hpp"
#include "eawr/presentation/ui/revised_features.hpp"
#include "eawr/presentation/ui/settings.hpp"

#include <array>
#include <filesystem>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

// The settings file: `user://eawr-settings.cfg` unless a path is given (a test names its own).
class SettingsStore final {
public:
    SettingsStore() = default;
    explicit SettingsStore(std::filesystem::path file) : file_(std::move(file)) {}

    // The file in use: the given path, else the user data folder's.
    [[nodiscard]] std::filesystem::path file() const;
    [[nodiscard]] bool exists() const;
    // A missing or unreadable file is the defaults (`defaulted`, no note for a missing one).
    [[nodiscard]] presentation::ui::SettingsLoad load() const;
    // Written to a sibling file and renamed over the target, so a crash keeps the old file.
    [[nodiscard]] bool save(const presentation::ui::PlayerSettings& settings, std::string& error) const;

private:
    std::filesystem::path file_;
};

// #9031: Options > Game's four camera mouse choices as the camera adapter takes them (scroll speed is the profile scale, WGUI-140).
[[nodiscard]] inline viewer::camera_input::MouseOptions mouse_options_from(const presentation::ui::PlayerSettings& settings) noexcept {
    viewer::camera_input::MouseOptions options;
    options.scroll_scale = static_cast<float>(settings.gameplay.scroll_speed());
    options.fullscreen = !settings.video.windowed;
    options.absolute_scrolling = settings.gameplay.absolute_scrolling;
    options.right_button_scroll = settings.gameplay.right_button_scroll;
    options.both_buttons_rotate = settings.gameplay.both_buttons_rotate;
    return options;
}

// The settings a player's view applies, set once at start-up and read where the engine objects
// are made (the battle's audio buses, the live session's speed step). Null when none apply.
class ActiveSettings final {
public:
    // What every reader takes: the stored record with the RevisedFeatures.xml rules applied (RF-04).
    [[nodiscard]] static const presentation::ui::PlayerSettings* get() noexcept;
    // The player's own record. A writer changes this one: saving get()'s copy would freeze a mod's values into the file.
    [[nodiscard]] static const presentation::ui::PlayerSettings* stored() noexcept;
    static void set(presentation::ui::PlayerSettings settings);
    // The rules of the mounted mod chain, read once at start-up.
    [[nodiscard]] static const presentation::ui::RevisedFeaturePolicy& features() noexcept;
    static void set_features(presentation::ui::RevisedFeaturePolicy features);
    static void clear() noexcept;
    // Changes with every set() and clear(): a cheap "did the settings change" check for code that caches a value (the
    // console's key and switch, checked once per key event).
    [[nodiscard]] static std::uint64_t generation() noexcept;
};

[[nodiscard]] inline bool local_fleet_grouping() noexcept {
    const auto* settings = ActiveSettings::get();
    return settings ? settings->gameplay.space_fleet_grouping
                    : ActiveSettings::features().session_value(presentation::ui::RevisedFeature::space_fleet_grouping) != 0;
}

// AB-45: the local player turned "abilities default to autofire" off. Main thread; only for a battle or campaign that starts new
// on this machine (a room agrees each player's own value, a save and a replay keep theirs).
[[nodiscard]] inline bool local_manual_abilities() noexcept {
    const auto* settings = ActiveSettings::get();
    return settings != nullptr && !settings->gameplay.abilities_autofire;
}

// Apply the effective GameConstants delay and the active player setting to all tooltip surfaces.
void set_authored_tooltip_delay(std::int32_t delay_ms);
[[nodiscard]] std::uint64_t active_tooltip_delay_ms() noexcept;

// What one apply did, for the report: each entry names an option and what happened to it.
struct ApplyReport final {
    std::vector<std::string> applied;
    std::vector<std::string> skipped;
};

struct ApplyTargets final {
    bool audio{true};
    // The window's mode and size; off in a capture run, whose viewport is pinned.
    bool window{true};
    bool vsync{true};
    // The render profile setting; off when --eawr-render-profile already chose one.
    bool render_profile{true};
    bool texture_detail{true};
};

// Volumes on the shared audio buses (audio_buses.hpp): the front end's music and sounds and a
// battle's. The buses are opened if the run has none yet; a battle made later takes the same
// values from ActiveSettings.
void apply_audio(const presentation::ui::AudioSettings& audio, ApplyReport& report);
// Also checks the current engine state: startup and menu commits never repeat a display setter.
void apply_video(const presentation::ui::VideoSettings& video, const ApplyTargets& targets, ApplyReport& report);
// The texture detail of the mounted GraphicDetails.xml (#3045). Pinned (the start) keeps the renderer's own value: an
// evidence run, or --eawr-texture-mip-drop. A load calls apply_texture_detail before it uploads textures, on any thread;
// without saved settings it does nothing. Textures already resident keep their mips until they are uploaded again.
void unpin_texture_detail();
void apply_texture_detail(const std::array<int, 4>& mip_levels);
// A missing, damaged or foreign-version record uses fresh defaults without replacing launch geometry.
// `store` names the settings file; the game's own window place (eawr-window.cfg) sits beside it.
void apply_startup_video(const presentation::ui::SettingsLoad& loaded, const SettingsStore& store, ApplyTargets targets,
                         ApplyReport& report);

// #8382: the game keeps only its own window place. `window_memory_file` is the sibling of the settings file;
// `save_window_memory` writes the monitor and (windowed) position the window has now, and is a no-op when headless
// or minimized. The launcher never writes this file and the game never reads the launcher's.
[[nodiscard]] std::filesystem::path window_memory_file(const std::filesystem::path& settings_file);
void save_window_memory(const std::filesystem::path& settings_file);

// Main-thread counters of our display calls that may request swapchain recreation.
// Compare snapshots around menu gestures; the engine's internal recreations are not counted.
struct VideoApplyCounts final {
    std::uint64_t vsync{};
    std::uint64_t window_mode{};
    std::uint64_t window_size{};
};
[[nodiscard]] VideoApplyCounts video_apply_counts() noexcept;

// Every frame: on macOS puts the window back inside the usable screen once the transition out of full screen is over.
void fit_settled_window();
// ST-P2: update only when the effective cap changes; menu includes the demo battle.
void update_frame_pacing(const presentation::ui::VideoSettings& video, bool menu);
// #4978: diagnostic pacing of this process. It wins in update_frame_pacing and apply_video and is never stored.
void set_diagnostic_pacing(const presentation::ui::FramePacingOverride& pacing) noexcept;

// The profile a render-profile setting stands for in this run: the setting when explicit, else
// `fallback` (the run's own default).
[[nodiscard]] RenderProfile resolve_render_profile(presentation::ui::RenderProfileSetting setting,
                                                   RenderProfile fallback) noexcept;
[[nodiscard]] presentation::ui::RenderProfileSetting setting_of(RenderProfile profile) noexcept;

// The mix levels a battle's buses take from the settings.
[[nodiscard]] double audio_gain(int percent) noexcept;
[[nodiscard]] audio::MixLevels mix_levels(const presentation::ui::AudioSettings& audio) noexcept;

// The window's size, the screen's size and the vsync flag, for the options page and its report.
struct DisplayFacts final {
    presentation::ui::DisplaySize window;
    presentation::ui::DisplaySize screen;
    bool windowed{true};
    bool vsync{};
};
[[nodiscard]] DisplayFacts display_facts();

// ST-K3: match physical positions but show the active layout's letter.
[[nodiscard]] std::string keyboard_key_label(std::string_view physical_chord);
// Godot puts four wheel directions between middle and the side buttons.
[[nodiscard]] int selection_mouse_number(int godot_button) noexcept;
[[nodiscard]] std::string camera_keys_help(const presentation::ui::PlayerSettings& settings);

} // namespace eawr::presentation::godot_backend
