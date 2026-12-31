#include "eawr/presentation/ui/settings.hpp"
#include "eawr/presentation/ui/key_map.hpp"
#include "eawr/core/text.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <string>
#include <system_error>

namespace eawr::presentation::ui {
namespace {

[[nodiscard]] std::optional<int> parse_int(const std::string_view text) {
    int value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || text.empty()) return std::nullopt;
    return value;
}

[[nodiscard]] std::string_view trim(std::string_view text) {
    // A carriage return is a separator only at the end of these line values.
    const auto last = text.find_last_not_of(core::line_whitespace);
    return core::trim_view(text.substr(0, last == std::string_view::npos ? 0 : last + 1),
        core::horizontal_whitespace);
}

[[nodiscard]] std::string_view profile_name(const RenderProfileSetting setting) noexcept {
    switch (setting) {
    case RenderProfileSetting::retail: return "off";
    case RenderProfileSetting::low: return "low";
    case RenderProfileSetting::medium: return "medium";
    case RenderProfileSetting::high: return "high";
    case RenderProfileSetting::automatic: break;
    }
    return "automatic";
}

[[nodiscard]] std::optional<RenderProfileSetting> parse_profile(const std::string_view text) noexcept {
    if (text == "automatic") return RenderProfileSetting::automatic;
    if (text == "off") return RenderProfileSetting::retail;
    if (text == "retail") return RenderProfileSetting::medium; // Old launcher ignored this saved token.
    if (text == "enhanced") return RenderProfileSetting::medium; // Legacy binary slider.
    if (text == "low") return RenderProfileSetting::low;
    if (text == "medium") return RenderProfileSetting::medium;
    if (text == "high") return RenderProfileSetting::high;
    if (text == "max") return RenderProfileSetting::high; // Removed top level.
    return std::nullopt;
}

// One integer field of the record: its text key, where it lives and the bounds that make it
// valid. Booleans are 0 and 1.
struct IntField final {
    std::string_view key;
    int (*get)(const PlayerSettings&);
    void (*set)(PlayerSettings&, int);
    int minimum;
    int maximum;
};

#define EAWR_SETTINGS_FIELD(KEY, PATH, MIN, MAX)                                                    \
    IntField {                                                                                      \
        KEY, [](const PlayerSettings& s) { return static_cast<int>(s.PATH); },                      \
            [](PlayerSettings& s, const int v) { s.PATH = static_cast<decltype(s.PATH)>(v); }, MIN, \
            MAX                                                                                     \
    }

constexpr int speed_last = speed_step_count - 1;
// DEV-9: the stamp line of a settings file written with the radar default ON (see parse_settings).
constexpr std::string_view fit_radar_stamp_key = "migrate.fit_radar_default_on";
constexpr std::string_view selection_stamp_key = "migrate.selection_hotkeys_default_on";
constexpr std::string_view chosen_tweaks_key = "tweaks.chosen"; // RF-05
// GBT-13: the stamp of a file whose build tray value is one of the three choices of the row that replaced the check box.
constexpr std::string_view build_tray_stamp_key = "migrate.build_tray_choices";
// Owner 12-28: the console is always there. The old switch's lines are read past, whatever they say, and not written again.
constexpr std::string_view retired_console_key = "gameplay.developer_console";
constexpr std::string_view retired_console_tweak = "developer_console";
constexpr int scroll_last = scroll_stop_count - 1;

const IntField fields[] = {
    EAWR_SETTINGS_FIELD("revised_layer_enabled", revised_layer_enabled, 0, 1),
    EAWR_SETTINGS_FIELD("keyboard.camera_wasd", camera_wasd, 0, 1),
    EAWR_SETTINGS_FIELD("keyboard.selection_hotkeys", selection_hotkeys, 0, 1),
    EAWR_SETTINGS_FIELD("audio.master", audio.master_percent, 0, 100),
    EAWR_SETTINGS_FIELD("audio.sfx", audio.sfx_percent, 0, 100),
    EAWR_SETTINGS_FIELD("audio.speech", audio.speech_percent, 0, 100),
    EAWR_SETTINGS_FIELD("audio.music", audio.music_percent, 0, 100),
    EAWR_SETTINGS_FIELD("audio.subtitles", audio.subtitles, 0, 1),
    EAWR_SETTINGS_FIELD("video.fullscreen_width", video.fullscreen_width, display_size_minimum, display_size_maximum),
    EAWR_SETTINGS_FIELD("video.fullscreen_height", video.fullscreen_height, display_size_minimum, display_size_maximum),
    EAWR_SETTINGS_FIELD("video.window_width", video.window_width, display_size_minimum, display_size_maximum),
    EAWR_SETTINGS_FIELD("video.window_height", video.window_height, display_size_minimum, display_size_maximum),
    EAWR_SETTINGS_FIELD("video.windowed", video.windowed, 0, 1),
    EAWR_SETTINGS_FIELD("video.supersampling", video.supersampling, 0, 2),
    EAWR_SETTINGS_FIELD("video.vsync", video.vsync, 0, 1),
    EAWR_SETTINGS_FIELD("video.particle_threads", video.particle_threads, 0, 64),
    EAWR_SETTINGS_FIELD("video.simulation_threads", video.simulation_threads, 0, 256),
    EAWR_SETTINGS_FIELD("video.depth_prepass", video.depth_prepass, 0, 1),
    EAWR_SETTINGS_FIELD("video.system_memory_textures", video.system_memory_textures, 0, 1),
    EAWR_SETTINGS_FIELD("video.frame_rate_limit", video.frame_rate_limit, -1, std::numeric_limits<int>::max()),
    EAWR_SETTINGS_FIELD("video.detail_level", video.detail_level, 0, detail_level_maximum),
    EAWR_SETTINGS_FIELD("video.texture_mip_drop", video.texture_mip_drop, 0, 4),
    EAWR_SETTINGS_FIELD("video.gamma_permille", video.gamma_permille, 0, 4000),
    EAWR_SETTINGS_FIELD("video.widescreen", video.widescreen, 0, 1),
    EAWR_SETTINGS_FIELD("video.hardware_cursor", video.hardware_cursor, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.tactical_speed", gameplay.tactical_speed, 0, speed_last),
    EAWR_SETTINGS_FIELD("gameplay.strategic_speed", gameplay.strategic_speed, 0, speed_last),
    EAWR_SETTINGS_FIELD("gameplay.scroll_stop", gameplay.scroll_stop, 0, scroll_last),
    EAWR_SETTINGS_FIELD("gameplay.absolute_scrolling", gameplay.absolute_scrolling, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.delay_tooltips", gameplay.delay_tooltips, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.reinforcement_areas_only_while_placing", gameplay.reinforcement_areas_only_while_placing, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.fit_radar_to_galaxy", gameplay.fit_radar_to_galaxy, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.space_pauses_galactic", gameplay.space_pauses_galactic, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.gc_battle_colours", gameplay.gc_battle_colours, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.unit_icon_colours", gameplay.unit_icon_colours, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.cursor_size", gameplay.cursor_size, 1, 3),
    IntField{"gameplay.battle_audio_voices", [](const PlayerSettings& s) { return s.gameplay.battle_audio_voices; },
             [](PlayerSettings& s, const int v) { s.gameplay.battle_audio_voices = battle_audio_normalize_choice(v); }, 0, 4},
    EAWR_SETTINGS_FIELD("gameplay.developer_console_height_permille", gameplay.developer_console_height_permille, 250, 800),
    EAWR_SETTINGS_FIELD("gameplay.galactic_build_tray", gameplay.galactic_build_tray, -1, 2),
    EAWR_SETTINGS_FIELD("gameplay.animated_loading_background", gameplay.animated_loading_background, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.space_fleet_grouping", gameplay.space_fleet_grouping, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.hover_owner_names", gameplay.hover_owner_names, -1, 1),
    EAWR_SETTINGS_FIELD("gameplay.show_energy_bars", gameplay.show_energy_bars, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.modern_auto_resolve", gameplay.modern_auto_resolve, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.auto_resolve_difficulty", gameplay.auto_resolve_difficulty, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.pending_retreat_button", gameplay.pending_retreat_button, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.right_button_scroll", gameplay.right_button_scroll, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.both_buttons_rotate", gameplay.both_buttons_rotate, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.alternate_mouse", gameplay.alternate_mouse, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.simplified_faction_colours", gameplay.simplified_faction_colours, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.abilities_autofire", gameplay.abilities_autofire, 0, 1),
    EAWR_SETTINGS_FIELD("gameplay.ask_auto_resolve", gameplay.ask_auto_resolve, 0, 1),
    EAWR_SETTINGS_FIELD("network.port", network.port, 0, 65535),
    EAWR_SETTINGS_FIELD("network.allow_nat", network.allow_nat, 0, 1),
    EAWR_SETTINGS_FIELD("network.allow_firewall", network.allow_firewall, 0, 1),
    EAWR_SETTINGS_FIELD("network.allow_upnp", network.allow_upnp, 0, 1),
    EAWR_SETTINGS_FIELD("network.quickmatch_default", network.quickmatch_default, 0, 2),
    EAWR_SETTINGS_FIELD("network.preferred_faction", network.preferred_faction, 0, 64),
    EAWR_SETTINGS_FIELD("network.connection_speed", network.connection_speed, 0, 1),
    EAWR_SETTINGS_FIELD("network.lobby_locale", network.lobby_locale, -1, 8),
};

#undef EAWR_SETTINGS_FIELD

// A detail slot is -1 (follow the basic level) or a slider value; the bound is a sanity bound,
// not a FoC limit (ST-V4).
constexpr int detail_slot_maximum = 16;

[[nodiscard]] std::string detail_key(const std::size_t slot) { return "video.detail." + std::to_string(slot); }

[[nodiscard]] bool clamp_field(int& value, const int minimum, const int maximum) {
    const int clamped = std::clamp(value, minimum, maximum);
    const bool changed = clamped != value;
    value = clamped;
    return changed;
}

// Command names are identifiers: letters, digits and underscores, so a key line stays one line.
[[nodiscard]] bool valid_service_host(const std::string_view host) {
    if (host.empty() || host.size() > 253) return false;
    if (host.find(':') != std::string_view::npos) {
        const auto compressed = host.find("::");
        if (host.find(":::") != std::string_view::npos || (compressed != std::string_view::npos && host.find("::", compressed + 2) != std::string_view::npos)) return false;
        if (compressed == std::string_view::npos && (host.front() == ':' || host.back() == ':')) return false;
        std::size_t groups = 0, from = 0;
        while (from <= host.size()) {
            const auto end = std::min(host.find(':', from), host.size()); const auto group = host.substr(from, end - from);
            if (!group.empty()) {
                if (group.size() > 4 || !std::all_of(group.begin(), group.end(), [](unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); })) return false;
                ++groups;
            }
            from = end + 1;
        }
        return compressed == std::string_view::npos ? groups == 8 : groups < 8;
    }
    std::size_t from = 0;
    while (from <= host.size()) {
        const auto end = std::min(host.find('.', from), host.size()); const auto label = host.substr(from, end - from);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-'
            || !std::all_of(label.begin(), label.end(), [](unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'; })) return false;
        from = end + 1;
    }
    return true;
}

[[nodiscard]] bool valid_command_name(const std::string_view name) {
    return !name.empty() && name.size() <= 64
        && std::all_of(name.begin(), name.end(), [](const char c) {
               return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
           });
}

[[nodiscard]] bool valid_key_text(const std::string_view text) {
    return !text.empty() && text.size() <= 32
        && std::all_of(text.begin(), text.end(), [](const char c) {
               return static_cast<unsigned char>(c) >= 0x20U && static_cast<unsigned char>(c) < 0x7FU;
           });
}

constexpr OptionStatus honoured_option(const std::string_view control) { return {control, true, {}}; }
constexpr OptionStatus refused_option(const std::string_view control, const std::string_view reason) {
    return {control, false, reason};
}

constexpr std::string_view reason_detail = "Detail levels are not built yet.";
constexpr std::string_view reason_online = "These legacy network settings are not used by online rooms.";
// #9031: alternate mouse controls is the one camera control left disabled: retail's classic / alternate button remapping is
// not captured (gc-ui-sensors U-04), so there is nothing to apply it to.
constexpr std::string_view reason_alternate_mouse =
    "The alternate button layout is not known from the original game yet, so it cannot be applied.";

constexpr OptionStatus statuses[] = {
    // Audio (ST-A1, ST-A2).
    honoured_option("IDC_SLIDER_MASTER_VOLUME"),
    honoured_option("IDC_SLIDER_SOUND_EFFECTS_VOLUME"),
    honoured_option("IDC_SLIDER_DIALOG_VOLUME"),
    honoured_option("IDC_SLIDER_MUSIC_VOLUME"),
    refused_option("IDC_USE_MOVIE_SUBTITLES", "No movie with subtitles plays yet."),
    refused_option("IDC_AUDIO_3D_TECHNOLOGY_COMBOBOX", "The sound output has no provider choice."),
    // Video (ST-V1 to ST-V3).
    honoured_option("IDC_RESOLUTION_LIST"),
    honoured_option("IDC_WINDOWED_MODE"),
    honoured_option("IDC_VSYNC_ENABLED"),
    honoured_option("IDC_ANTI_ALIAS_SLIDER"),
    refused_option("IDC_DETAIL_LEVEL_SLIDER", reason_detail),
    refused_option("IDC_GAMMA_SLIDER", "Gamma is not built yet."),
    refused_option("IDC_WIDESCREEN", "The layout already follows the window's shape."),
    refused_option("IDC_HARDWARE_MOUSE", "The cursor kind is not selectable yet."),
    refused_option("IDC_AUTO_DETECT", reason_detail),
    // Advanced video.
    honoured_option("IDC_PARTICLE_DETAIL_SLIDER"), // #6560: applies at the next battle start
    refused_option("IDC_MESH_DETAIL_SLIDER", reason_detail),
    refused_option("IDC_TEXTURE_MIP_DETAIL_SLIDER", reason_detail),
    refused_option("IDC_WATER_DETAIL_SLIDER", reason_detail),
    refused_option("IDC_SHADER_DETAIL_SLIDER", reason_detail),
    refused_option("IDC_SHADOW_DETAIL_SLIDER", reason_detail),
    refused_option("IDC_ENVIRONMENT_DETAIL_SLIDER", reason_detail),
    refused_option("IDC_SOFT_SHADOWS", reason_detail),
    honoured_option("IDC_HEAT_DISTORTIONS"), // #6560: applies at the next battle start
    refused_option("IDC_BLOOM", reason_detail),
    // Gameplay (ST-G1 to ST-G3).
    honoured_option("IDC_GAME_SPEED_SLIDER"),
    honoured_option("IDC_STRATEGIC_GAME_SPEED_SLIDER"), // #9031: a new galactic game starts at it; Accept in a game applies it
    honoured_option("IDC_SCROLL_SPEED_SLIDER"), // #9031: the battle camera's key, edge and push scroll (the galaxy map already took it)
    honoured_option("IDC_ABSOLUTE_SCROLLING"),  // #9031: a battle scroll drag moves the map with the pointer (off: a push)
    honoured_option("IDC_RIGHT_BUTTON_SCROLL"), // #9031: a battle right drag scrolls the map instead of giving a facing
    honoured_option("IDC_BOTH_MOUSE_BUTTONS_ROTATE"), // #9031: left and right held together turn the battle camera
    refused_option("IDC_ALTERNATE_MOUSE_CONTROLS", reason_alternate_mouse),
    honoured_option("IDC_DELAY_TOOLTIPS"),
    refused_option("IDC_AUTORESOLVE", "Auto-resolve belongs to the galactic game, which is not built yet."),
    honoured_option("IDC_SIMPLIFIED_FACTION_COLORS"),
    honoured_option("IDC_ABILITIES_DEFAULT_TO_AUTOFIRE"), // AB-45: the next battle's new units
    refused_option("IDC_RADIO_EASY", "Difficulty is chosen per game."),
    refused_option("IDC_RADIO_MEDIUM", "Difficulty is chosen per game."),
    refused_option("IDC_RADIO_HARD", "Difficulty is chosen per game."),
    // Network (ST-N1).
    refused_option("IDC_ALLOW_NAT_NEGOTIATION", reason_online),
    refused_option("IDC_NETWORK_PORT_NUMBER", reason_online),
    refused_option("IDC_CHECK_USE_DEFAULT_PORT", reason_online),
    refused_option("IDC_ALLOW_WINDOWS_FIREWALL_BYPASS", reason_online),
    refused_option("IDC_ALLOW_UPNP", reason_online),
    refused_option("IDC_NETWORK_QUICKMATCH_DEFAULT", reason_online),
    refused_option("IDC_INTERNET_CONNECTION_SPEED_COMBO", reason_online),
    refused_option("IDC_INTERNET_PREFERRED_LOCALE", reason_online),
    refused_option("IDC_INTERNET_PREFERRED_QUICKMATCH_FACTION", reason_online),
    refused_option("IDC_REFRESH_INFO_BUTTON", reason_online),
    refused_option("IDC_UPNP_DETAILS_BUTTON", reason_online),
    // Keyboard (ST-K1): Restore drops the retail-command overrides of the draft (KM-M2); each key row's status comes from
    // the key-map table (key_edit_statuses below).
    honoured_option("IDC_RESTORE_DEFAULTS"),
};

// #9031 PR 3: one status per key-map row, built from the table (nothing hand-kept): a row whose command has a consumer
// that reads the map is honoured, any other row is refused with its reason (KM-B3, KM-B1).
struct KeyEditStatuses final {
    std::array<OptionStatus, std::size(key_map_table)> rows{};
    OptionStatus unknown{"IDC_EDIT_", false, key_row_reason_unknown};
    KeyEditStatuses() {
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const KeyMapCommand& row = key_map_table[i];
            rows[i] = OptionStatus{row.gadget, key_row_editable(row), key_row_reason(row)};
        }
    }
};

} // namespace

std::string selection_chord_for(const char letter, const bool ctrl) {
    if (letter < 'A' || letter > 'Z') return {};
    return std::string(ctrl ? "Ctrl+" : "") + letter;
}

bool selection_chord_usable(const std::string_view chord) noexcept {
    if (chord.find("Mouse ") != std::string_view::npos) {
        auto button = chord;
        for (const auto prefix : {std::string_view("Ctrl+"), std::string_view("Shift+"), std::string_view("Alt+")})
            if (button.starts_with(prefix)) button.remove_prefix(prefix.size());
        if (!button.starts_with("Mouse ")) return false;
        button.remove_prefix(6);
        const auto number = parse_int(button);
        return number && *number >= 4 && !button.empty() && button.front() != '0' && button.front() != '+';
    }
    const bool ctrl = chord.starts_with("Ctrl+");
    const std::string_view letter = ctrl ? chord.substr(5) : chord;
    if (letter.size() != 1 || letter[0] < 'A' || letter[0] > 'Z') return false;
    // #9031: the reservations come from the key-map table (rows with a consumer, KM-B3) and the camera preset.
    return !key_chord_reserved_by_default(KeyChord{ctrl, false, false, letter});
}

SelectionChordStatus selection_chord_status(const PlayerSettings& settings, const std::size_t action,
    const std::string_view chord) noexcept {
    auto button = chord;
    for (const auto prefix : {std::string_view("Ctrl+"), std::string_view("Shift+"), std::string_view("Alt+")})
        if (button.starts_with(prefix)) button.remove_prefix(prefix.size());
    if (action < selection_commands.size() && button.starts_with("Mouse ")) {
        if (button == "Mouse 1" || button == "Mouse 2") return SelectionChordStatus::mouse_reserved;
        // PI-9: the camera owns middle drag/click, including modified presses.
        if (button == "Mouse 3") return SelectionChordStatus::camera;
        if (!selection_chord_usable(chord)) return SelectionChordStatus::malformed;
        return chord == selection_key(settings, 1 - action) ? SelectionChordStatus::duplicate : SelectionChordStatus::ok;
    }
    const bool ctrl = chord.starts_with("Ctrl+");
    const std::string_view letter = ctrl ? chord.substr(5) : chord;
    if (action >= selection_commands.size() || letter.size() != 1 || letter[0] < 'A' || letter[0] > 'Z')
        return SelectionChordStatus::malformed;
    if (!selection_chord_usable(chord)) return SelectionChordStatus::reserved;
    if (chord == selection_key(settings, 1 - action)) return SelectionChordStatus::duplicate;
    return SelectionChordStatus::ok;
}

std::string selection_mouse_chord_for(const int button, const bool shift, const bool ctrl, const bool alt) {
    if (button < 1) return {};
    return std::string(ctrl ? "Ctrl+" : "") + (shift ? "Shift+" : "") + (alt ? "Alt+" : "")
        + "Mouse " + std::to_string(button);
}

std::optional<std::size_t> selection_mouse_action(const PlayerSettings& settings, const int button,
    const bool shift, const bool ctrl, const bool alt, const bool meta, const bool free_camera) {
    if (!settings.selection_hotkeys || meta || free_camera || button < 4) return std::nullopt;
    if (selection_key(settings, 0) == selection_key(settings, 1)) return std::nullopt;
    const auto chord = selection_mouse_chord_for(button, shift, ctrl, alt);
    for (std::size_t action = 0; action < selection_commands.size(); ++action)
        if (selection_key(settings, action) == chord) return action;
    return std::nullopt;
}

std::string_view selection_key(const PlayerSettings& settings, const std::size_t action) noexcept {
    if (action >= selection_commands.size()) return {};
    const auto found = settings.keys.find(std::string(selection_commands[action]));
    if (found != settings.keys.end() && selection_chord_usable(found->second)) return found->second;
    return settings.selection_config.actions[action].default_key;
}

bool set_selection_key(PlayerSettings& settings, const std::size_t action, const std::string_view chord) {
    if (selection_chord_status(settings, action, chord) != SelectionChordStatus::ok) return false;
    settings.keys[std::string(selection_commands[action])] = chord;
    return true;
}

namespace {
// The stored text of a command's binding, usable or not: the two keys that must differ compare each other's raw text so
// neither check calls the other.
std::string_view stored_key(const PlayerSettings& settings, const std::string_view command, const std::string_view fallback) {
    const auto found = settings.keys.find(std::string(command));
    return found != settings.keys.end() ? std::string_view(found->second) : fallback;
}

// A retail command with no consumer that reads the map.
bool unread_retail_command(const std::string_view command) noexcept {
    for (const KeyMapCommand& row : key_map_table)
        if (row.command == command) return !row.has_consumer();
    return false;
}
} // namespace

bool build_tray_key_usable(const PlayerSettings& settings, const std::string_view key) noexcept {
    if (key.empty() || key.size() > 32 || key.find('+') != std::string_view::npos) return false;
    if (key == stored_key(settings, console_command, console_default_key)) return false; // DC-2: the console holds it
    // The engine's key names start with a capital letter or a digit and a one-letter name is a capital ("B", "Tab",
    // "F6"); a hand-edited "b" is refused (and falls back to Tab) rather than kept as a binding that never fires.
    if (!((key.front() >= 'A' && key.front() <= 'Z') || (key.front() >= '0' && key.front() <= '9'))) return false;
    const auto& reserved = build_tray_reserved_keys;
    if (std::find(reserved.begin(), reserved.end(), key) != reserved.end()) return false;
    for (std::size_t action = 0; action < selection_commands.size(); ++action)
        if (selection_key(settings, action) == key) return false;
    return std::all_of(key.begin(), key.end(), [](const char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    });
}

std::string_view build_tray_key(const PlayerSettings& settings) noexcept {
    // Read on key presses in the galaxy view: the map key is built once, not per call.
    static const std::string command{build_tray_command};
    const auto found = settings.keys.find(command);
    if (found != settings.keys.end() && build_tray_key_usable(settings, found->second)) return found->second;
    return build_tray_default_key;
}

bool set_build_tray_key(PlayerSettings& settings, const std::string_view key) {
    if (!build_tray_key_usable(settings, key)) return false;
    if (key == build_tray_default_key) settings.keys.erase(std::string(build_tray_command));
    else settings.keys[std::string(build_tray_command)] = key;
    return true;
}

bool console_key_usable(const PlayerSettings& settings, const std::string_view key) noexcept {
    if (std::find(console_bindable_keys.begin(), console_bindable_keys.end(), key) == console_bindable_keys.end()) return false;
    if (key == stored_key(settings, build_tray_command, build_tray_default_key)) return false;
    // A key some other command holds (a rebound camera or ability key) is that command's. A retail command nothing reads
    // yet may keep an imported key without reserving it (KM-B3).
    for (const auto& [command, bound] : settings.keys)
        if (command != console_command && bound == key && !unread_retail_command(command)) return false;
    return true;
}

std::string_view console_key(const PlayerSettings& settings) noexcept {
    const auto found = settings.keys.find(std::string(console_command));
    if (found != settings.keys.end() && console_key_usable(settings, found->second)) return found->second;
    return console_default_key;
}

bool set_console_key(PlayerSettings& settings, const std::string_view key) {
    if (!console_key_usable(settings, key)) return false;
    if (key == console_default_key) settings.keys.erase(std::string(console_command));
    else settings.keys[std::string(console_command)] = key;
    return true;
}

std::optional<std::size_t> selection_action(const PlayerSettings& settings, const char physical,
    const bool shift, const bool ctrl, const bool alt, const bool meta, const bool free_camera) noexcept {
    if (!settings.selection_hotkeys || free_camera || shift || alt || meta) return std::nullopt;
    // A hand-edited duplicate must not shadow either command.
    if (selection_key(settings, 0) == selection_key(settings, 1)) return std::nullopt;
    for (std::size_t action = 0; action < selection_commands.size(); ++action) {
        const auto chord = selection_key(settings, action);
        const bool wants_ctrl = chord.starts_with("Ctrl+");
        if (ctrl == wants_ctrl && physical == chord.back()) return action;
    }
    return std::nullopt;
}

std::optional<core::Diagnostic> validate_online_settings(const NetworkSettings& settings, const bool require_service) {
    const auto failure = [](const char* code, const char* message) {
        core::Diagnostic diagnostic;
        diagnostic.code = code; diagnostic.message = message;
        return std::optional<core::Diagnostic>{std::move(diagnostic)};
    };
    if (settings.online_host.empty()) {
        if (require_service) return failure("EAWR-NET-1745", "Set the online service in Network Options first.");
        // The project default is deliberately unconfigured.
    } else if (!valid_service_host(settings.online_host)) {
        return failure("EAWR-NET-1746", "Enter a service host name or address without a URL or port.");
    }
    if (settings.online_port < 1 || settings.online_port > 65535)
        return failure("EAWR-NET-1747", "Enter an online service port from 1 to 65535.");
    if (settings.online_trust != "pin" && settings.online_trust != "ca-file" && settings.online_trust != "system")
        return failure("EAWR-NET-1748", "Choose system, certificate pin or CA file trust.");
    if (settings.online_trust == "system" && !settings.online_host.empty()
        && (settings.online_host.find(':') != std::string::npos || std::all_of(settings.online_host.begin(), settings.online_host.end(), [](unsigned char c) { return (c >= '0' && c <= '9') || c == '.'; })))
        return failure("EAWR-NET-1754", "System certificate trust needs the service's DNS host name. Use a pin or CA file for an address.");
    if (settings.online_trust == "pin" && (!settings.online_host.empty() || !settings.online_pin.empty())
        && (settings.online_pin.size() != 64 || !std::all_of(settings.online_pin.begin(), settings.online_pin.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        }))) return failure("EAWR-NET-1749", "Enter the server certificate's 64-digit SHA-256 pin.");
    if (settings.online_ca_file.size() > 4096 || std::any_of(settings.online_ca_file.begin(), settings.online_ca_file.end(), [](unsigned char c) { return c < 32 || c == 127; })
        || (settings.online_trust == "ca-file" && !settings.online_host.empty() && settings.online_ca_file.empty()))
        return failure("EAWR-NET-1750", "Choose a CA certificate file for this service.");
    return std::nullopt;
}

double GameplaySettings::scroll_speed() const noexcept {
    const int stop = std::clamp(scroll_stop, 0, scroll_stop_count - 1);
    return static_cast<double>(stop) * scroll_speed_maximum / static_cast<double>(scroll_stop_count - 1);
}

std::vector<std::string> clamp_settings(PlayerSettings& settings) {
    std::vector<std::string> repaired;
    // #9031: a galactic speed step outside 0..4 is not held to the nearest step: retail leaves the speed unchanged for it
    // (WGM-119), so the setting goes back to the default step, the speed a game starts at.
    if (settings.gameplay.strategic_speed < 0 || settings.gameplay.strategic_speed > speed_last) {
        settings.gameplay.strategic_speed = speed_step_default;
        repaired.emplace_back("gameplay.strategic_speed");
    }
    for (const IntField& field : fields) {
        int value = field.get(settings);
        if (clamp_field(value, field.minimum, field.maximum)) {
            field.set(settings, value);
            repaired.emplace_back(field.key);
        }
    }
    const auto valid_thread_count = [](const int value, const auto& choices) {
        return std::find(choices.begin(), choices.end(), value) != choices.end();
    };
    if (!valid_thread_count(settings.video.particle_threads, std::array{0, 1, 2, 4, 6, 8})) {
        settings.video.particle_threads = 0;
        repaired.emplace_back("video.particle_threads");
    }
    if (!valid_thread_count(settings.video.simulation_threads, std::array{0, 2, 4, 6, 8, 12, 16})) {
        settings.video.simulation_threads = 0;
        repaired.emplace_back("video.simulation_threads");
    }
    for (std::size_t slot = 0; slot < detail_slot_count; ++slot) {
        if (clamp_field(settings.video.detail[slot], detail_automatic, detail_slot_maximum)) {
            repaired.push_back(detail_key(slot));
        }
    }
    if (static_cast<int>(settings.video.render_profile) > static_cast<int>(RenderProfileSetting::high)) {
        settings.video.render_profile = RenderProfileSetting::high;
        settings.video.supersampling = 2;
        repaired.emplace_back("video.render_profile");
    }
    for (auto it = settings.keys.begin(); it != settings.keys.end();) {
        if (!valid_command_name(it->first) || !valid_key_text(it->second)) {
            repaired.push_back("key." + it->first);
            it = settings.keys.erase(it);
        } else {
            ++it;
        }
    }
    return repaired;
}

std::string serialize_settings(const PlayerSettings& settings) {
    std::string text = "eawr-settings " + std::to_string(settings_version) + "\n";
    for (const IntField& field : fields) {
        if (field.key == "keyboard.selection_hotkeys" && !settings.selection_hotkeys_authored) continue;
        text += std::string(field.key) + "=" + std::to_string(field.get(settings)) + "\n";
    }
    // DEV-9: every file written by a build whose radar default is ON carries this stamp, so a stored radar value is trusted.
    text += std::string(fit_radar_stamp_key) + "=1\n";
    text += std::string(selection_stamp_key) + "=1\n";
    std::string chosen;
    for (const std::string& id : settings.chosen_tweaks) {
        if (valid_command_name(id)) chosen += (chosen.empty() ? "" : ",") + id;
    }
    if (!chosen.empty()) text += std::string(chosen_tweaks_key) + "=" + chosen + "\n";
    text += std::string(build_tray_stamp_key) + "=1\n";
    for (std::size_t slot = 0; slot < detail_slot_count; ++slot) {
        text += detail_key(slot) + "=" + std::to_string(settings.video.detail[slot]) + "\n";
    }
    text += "video.render_profile=" + std::string(profile_name(settings.video.render_profile)) + "\n";
    // Refuse line injection even when the caller has not validated a draft yet.
    const auto line_value = [](const std::string& value) {
        return std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; }) ? value : std::string{};
    };
    if (settings.revised_layer_path) text += "revised_layer_path=" + line_value(*settings.revised_layer_path) + "\n";
    if (settings.diagnostics_telemetry && !line_value(*settings.diagnostics_telemetry).empty())
        text += "diagnostics.telemetry=" + line_value(*settings.diagnostics_telemetry) + "\n";
    text += "network.online_host=" + line_value(settings.network.online_host) + "\n";
    // Clearing the host in Options is an explicit opt-out, unlike older empty defaults.
    if (settings.network.online_host.empty()) text += "network.online_unconfigured=1\n";
    text += "network.online_port=" + std::to_string(settings.network.online_port) + "\n";
    text += "network.online_trust=" + line_value(settings.network.online_trust) + "\n";
    text += "network.online_pin=" + line_value(settings.network.online_pin) + "\n";
    text += "network.online_ca_file=" + line_value(settings.network.online_ca_file) + "\n";
    text += "network.online_relay_only=" + std::to_string(settings.network.online_relay_only) + "\n";
    text += "network.online_turn_provider=" + line_value(settings.network.online_turn_provider) + "\n";
    for (const auto& [command, key] : settings.keys) {
        if (valid_command_name(command) && valid_key_text(key)) text += "key." + command + "=" + key + "\n";
    }
    return text;
}

SettingsLoad parse_settings(const std::string_view text) {
    SettingsLoad load;
    std::size_t position = 0;
    bool header = false;
    bool fit_radar_stamped = false;
    bool legacy_supersampling = false;
    bool legacy_high = false;
    bool explicit_supersampling = false;
    bool online_host_stored = false;
    bool online_unconfigured = false;
    bool build_tray_stamped = false;
    while (position <= text.size()) {
        const std::size_t end = std::min(text.find('\n', position), text.size());
        const std::string_view line = trim(text.substr(position, end - position));
        position = end + 1;
        if (line.empty() || line.front() == '#') continue;
        if (!header) {
            constexpr std::string_view prefix = "eawr-settings ";
            const auto version = line.substr(0, prefix.size()) == prefix
                ? parse_int(trim(line.substr(prefix.size()))) : std::nullopt;
            if (!version) {
                load.defaulted = true;
                load.notes.emplace_back("not a settings file; defaults used");
                return load;
            }
            if (static_cast<std::uint32_t>(*version) != settings_version) {
                load.defaulted = true;
                load.notes.push_back("settings version " + std::to_string(*version) + " is not "
                                     + std::to_string(settings_version) + "; defaults used");
                return load;
            }
            header = true;
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            load.notes.push_back("line without a value ignored: " + std::string(line.substr(0, 40)));
            continue;
        }
        const std::string key(trim(line.substr(0, equals)));
        const std::string_view value = trim(line.substr(equals + 1));
        if (key == fit_radar_stamp_key) { fit_radar_stamped = true; continue; }
        if (key == retired_console_key) continue;
        if (key == build_tray_stamp_key) { build_tray_stamped = true; continue; }
        if (key == selection_stamp_key) {
            load.settings.selection_hotkeys_migration_pending = value != "1";
            continue;
        }
        if (key == chosen_tweaks_key) {
            for (std::size_t from = 0; from < value.size();) {
                const std::size_t comma = std::min(value.find(',', from), value.size());
                const std::string id(value.substr(from, comma - from));
                if (valid_command_name(id) && id != retired_console_tweak) load.settings.chosen_tweaks.insert(id);
                from = comma + 1;
            }
            continue;
        }
        if (key == "revised_layer_path") {
            if (!value.empty()) load.settings.revised_layer_path = std::string(value);
            else load.settings.revised_layer_path.reset();
            continue;
        }
        if (key == "diagnostics.telemetry") {
            if (!value.empty()) load.settings.diagnostics_telemetry = std::string(value);
            else load.settings.diagnostics_telemetry.reset();
            continue;
        }
        if (key.rfind("network.online_", 0) == 0) {
            auto& network = load.settings.network;
            if (key == "network.online_host") { network.online_host = value; online_host_stored = true; }
            else if (key == "network.online_unconfigured") online_unconfigured = value == "1";
            else if (key == "network.online_trust") network.online_trust = value;
            else if (key == "network.online_pin") network.online_pin = value;
            else if (key == "network.online_ca_file") network.online_ca_file = value;
            else if (key == "network.online_port") network.online_port = parse_int(value).value_or(0);
            else if (key == "network.online_relay_only") {
                if (value == "0" || value == "1") network.online_relay_only = value == "1";
                else load.notes.emplace_back("EAWR-NET-1751: Choose whether online games require the relay.");
            } else if (key == "network.online_turn_provider") {
                if (value == "auto" || value == "own" || value == "cloudflare") network.online_turn_provider = value;
                else load.notes.emplace_back("online relay provider ignored: choose auto, own or cloudflare");
            } else load.notes.emplace_back("unknown online setting ignored");
            continue;
        }
        if (key.rfind("key.", 0) == 0) {
            const std::string command = key.substr(4);
            if (valid_command_name(command) && valid_key_text(value)) load.settings.keys[command] = std::string(value);
            else load.notes.push_back("bad key binding ignored: " + key);
            continue;
        }
        if (key == "video.render_profile") {
            if (const auto profile = parse_profile(value)) {
                load.settings.video.render_profile = *profile;
                legacy_supersampling = value == "high" || value == "max" || value == "enhanced";
                legacy_high = value == "high";
            }
            else load.notes.push_back("bad value for " + key + " ignored");
            continue;
        }
        const auto number = parse_int(value);
        if (key == "video.supersampling" && number) explicit_supersampling = true;
        if (key.rfind("video.detail.", 0) == 0) {
            const auto slot = parse_int(std::string_view(key).substr(13));
            if (slot && *slot >= 0 && *slot < static_cast<int>(detail_slot_count) && number) {
                load.settings.video.detail[static_cast<std::size_t>(*slot)] = *number;
            } else {
                load.notes.push_back("bad detail value ignored: " + key);
            }
            continue;
        }
        const IntField* field = nullptr;
        for (const IntField& candidate : fields) {
            if (candidate.key == key) field = &candidate;
        }
        if (field == nullptr) {
            load.notes.push_back("unknown setting ignored: " + key);
        } else if (!number) {
            load.notes.push_back("bad value for " + key + " ignored");
        } else if (key == "gameplay.strategic_speed" && (*number < 0 || *number > speed_last)) {
            // #9031: retail leaves the galactic speed unchanged for a step outside 0..4 (WGM-119): the default stays.
            load.notes.push_back("out-of-range value for " + key + " ignored");
        } else {
            field->set(load.settings, *number);
            if (key == "keyboard.selection_hotkeys") load.settings.selection_hotkeys_authored = true;
        }
    }
    if (!header) {
        load.defaulted = true;
        load.notes.emplace_back("empty settings file; defaults used");
        return load;
    }
    if (!online_host_stored || (load.settings.network.online_host.empty() && !online_unconfigured)) {
        // ST-N2: migrate the former unconfigured default, preserving every LAN option.
        const NetworkSettings defaults;
        auto& network = load.settings.network;
        network.online_host = defaults.online_host;
        network.online_port = defaults.online_port;
        network.online_trust = defaults.online_trust;
        network.online_pin = defaults.online_pin;
        network.online_ca_file = defaults.online_ca_file;
        network.online_relay_only = defaults.online_relay_only;
        network.online_turn_provider = defaults.online_turn_provider;
    }
    if (!fit_radar_stamped && load.settings.gameplay.fit_radar_to_galaxy != PlayerSettings{}.gameplay.fit_radar_to_galaxy) {
        // DEV-9: a file from before the radar default turned ON stored the old default for every profile that saved anything, so a
        // stored value cannot be told from a choice: it is reset once (the next save stamps the file).
        load.settings.gameplay.fit_radar_to_galaxy = PlayerSettings{}.gameplay.fit_radar_to_galaxy;
        load.notes.emplace_back("gameplay.fit_radar_to_galaxy reset once to its new default (on)");
    }
    if (!build_tray_stamped && load.settings.gameplay.galactic_build_tray == 1) {
        // GBT-13: the old check box saved 1 for "on" on every Accept; on is now the tray in the bar's place. 0 stays Off.
        load.settings.gameplay.galactic_build_tray = static_cast<int>(BuildTrayMode::replace_bar);
        load.notes.emplace_back("gameplay.galactic_build_tray moved once from on to Replace bar");
    }
    if (load.settings.selection_hotkeys_migration_pending && !load.settings.selection_hotkeys) {
        load.settings.selection_hotkeys = true;
        load.settings.selection_hotkeys_authored = false;
    }
    // The separate SS field marks a new-format High (8x). Without it, High meant 4x plus SS2.
    if (legacy_high && !explicit_supersampling) load.settings.video.render_profile = RenderProfileSetting::medium;
    if (legacy_supersampling && !explicit_supersampling) load.settings.video.supersampling = 2;
    for (const std::string& repaired : clamp_settings(load.settings)) {
        load.notes.push_back("value out of range clamped: " + repaired);
    }
    if (const auto error = validate_online_settings(load.settings.network)) load.notes.push_back(core::format_diagnostic(*error));
    return load;
}

std::vector<DisplaySize> resolution_choices(const DisplaySize screen, const std::span<const DisplaySize> extras) {
    constexpr DisplaySize common[] = {
        {640, 480},   {800, 600},   {1024, 768},  {1152, 864},  {1280, 720},  {1280, 800},  {1280, 960},
        {1280, 1024}, {1366, 768},  {1440, 900},  {1600, 900},  {1600, 1200}, {1680, 1050}, {1920, 1080},
        {1920, 1200}, {2560, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160},
    };
    std::vector<DisplaySize> sizes;
    const auto usable = [](const DisplaySize& size) {
        return size.width >= display_size_minimum && size.height >= display_size_minimum
            && size.width <= display_size_maximum && size.height <= display_size_maximum;
    };
    for (const DisplaySize& size : common) {
        if (size.width <= screen.width && size.height <= screen.height) sizes.push_back(size);
    }
    if (usable(screen)) sizes.push_back(screen);
    for (const DisplaySize& size : extras) {
        if (usable(size)) sizes.push_back(size);
    }
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    return sizes;
}

std::string serialize_saved_window(const SavedWindow& window) {
    std::string text = "eawr-window 1\nscreen=" + std::to_string(window.screen.x) + "," + std::to_string(window.screen.y)
        + "," + std::to_string(window.screen.width) + "," + std::to_string(window.screen.height) + "\n";
    if (window.position) {
        text += "position=" + std::to_string(window.position->first) + "," + std::to_string(window.position->second) + "\n";
    }
    return text;
}

namespace {

// "a,b[,c,d]" as exactly `count` integers; anything else is nothing.
std::optional<std::array<int, 4>> parse_int_list(std::string_view text, const std::size_t count) {
    std::array<int, 4> values{};
    for (std::size_t index = 0; index < count; ++index) {
        const std::size_t comma = text.find(',');
        if ((comma == std::string_view::npos) != (index + 1 == count)) return std::nullopt;
        const auto number = parse_int(text.substr(0, comma));
        if (!number) return std::nullopt;
        values[index] = *number;
        text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
    }
    return values;
}

} // namespace

std::optional<SavedWindow> parse_saved_window(const std::string_view text) {
    std::size_t at = text.find('\n');
    if (at == std::string_view::npos) return std::nullopt;
    std::string_view first = text.substr(0, at);
    if (!first.empty() && first.back() == '\r') first.remove_suffix(1);
    if (first != "eawr-window 1") return std::nullopt;
    ++at;
    std::optional<SavedWindow> window;
    std::optional<std::pair<int, int>> position;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.starts_with("screen=")) {
            const auto values = parse_int_list(line.substr(7), 4);
            if (!values || (*values)[2] <= 0 || (*values)[3] <= 0) return std::nullopt;
            window = SavedWindow{{(*values)[0], (*values)[1], (*values)[2], (*values)[3]}, std::nullopt};
        } else if (line.starts_with("position=")) {
            const auto values = parse_int_list(line.substr(9), 2);
            if (!values) return std::nullopt;
            position = std::make_pair((*values)[0], (*values)[1]);
        }
    }
    if (!window) return std::nullopt;
    window->position = position;
    return window;
}

StartupPlace startup_window_place(const std::optional<SavedWindow>& saved, const std::span<const ScreenArea> monitors,
                                  const int current) {
    const int count = static_cast<int>(monitors.size());
    const std::size_t fallback = static_cast<std::size_t>(current >= 0 && current < count ? current : 0);
    if (!saved) return {fallback, std::nullopt};
    std::optional<std::size_t> origin_match;
    for (std::size_t index = 0; index < monitors.size(); ++index) {
        if (monitors[index] == saved->screen) return {index, saved->position};
        if (!origin_match && monitors[index].x == saved->screen.x && monitors[index].y == saved->screen.y) origin_match = index;
    }
    if (origin_match) return {*origin_match, saved->position};
    return {fallback, std::nullopt};
}

std::optional<SavedWindow> window_to_save(const ExitWindowMode mode, const ScreenArea& monitor,
                                          const std::pair<int, int> position, const std::optional<SavedWindow>& previous) {
    if (mode == ExitWindowMode::minimized) return std::nullopt; // a minimized window has no place worth keeping
    SavedWindow place{monitor, std::nullopt};
    if (mode == ExitWindowMode::windowed) {
        place.position = position;
    } else if (previous && previous->screen == monitor) {
        place.position = previous->position; // full screen keeps the windowed position it had on this monitor
    }
    return place;
}

WindowPlacement place_window(const DisplaySize wanted, const FrameInsets frame, const std::span<const ScreenArea> screens,
                             const std::size_t screen_index, const std::optional<std::pair<int, int>> keep) {
    if (screens.empty() || screens[std::min(screen_index, screens.size() - 1)].width <= 0
        || screens[std::min(screen_index, screens.size() - 1)].height <= 0) {
        return {0, 0, wanted.width, wanted.height};
    }
    const ScreenArea& area = screens[std::min(screen_index, screens.size() - 1)];
    const int across = frame.left + frame.right;
    const int down = frame.top + frame.bottom;
    // Shrink the client area until the whole frame fits (at least one pixel is left for a degenerate screen).
    const int width = std::clamp(wanted.width, 1, std::max(1, area.width - across));
    const int height = std::clamp(wanted.height, 1, std::max(1, area.height - down));
    // The client positions that keep the frame inside the area.
    const int first_x = area.x + frame.left;
    const int first_y = area.y + frame.top;
    const int last_x = std::max(first_x, area.x + area.width - frame.right - width);
    const int last_y = std::max(first_y, area.y + area.height - frame.bottom - height);
    if (keep) return {std::clamp(keep->first, first_x, last_x), std::clamp(keep->second, first_y, last_y), width, height};
    return {first_x + (last_x - first_x) / 2, first_y + (last_y - first_y) / 2, width, height};
}

std::span<const OptionStatus> option_statuses() noexcept { return statuses; }

const OptionStatus* find_option_status(const std::string_view control) noexcept {
    for (const OptionStatus& status : statuses) {
        if (status.control == control) return &status;
    }
    if (control.rfind("IDC_EDIT_", 0) == 0) {
        static const KeyEditStatuses key_edits;
        for (const OptionStatus& status : key_edits.rows)
            if (!status.control.empty() && status.control == control) return &status;
        return &key_edits.unknown; // the address box and any row the table does not know (KM-B1)
    }
    return nullptr;
}

} // namespace eawr::presentation::ui
