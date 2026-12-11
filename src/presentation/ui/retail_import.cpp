#include "eawr/presentation/ui/retail_import.hpp"

#include "eawr/presentation/ui/key_map.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <iterator>
#include <map>
#include <optional>
#include <system_error>
#include <utility>

namespace eawr::presentation::ui {
namespace {

// Windows virtual keys that name the same key on every layout.
struct FixedKey final {
    std::uint32_t virtual_key;
    std::string_view name;
};
constexpr FixedKey fixed_keys[] = {
    {0x08, "Backspace"}, {0x09, "Tab"}, {0x0D, "Enter"}, {0x13, "Pause"}, {0x1B, "Escape"}, {0x20, "Space"},
    {0x21, "PageUp"}, {0x22, "PageDown"}, {0x23, "End"}, {0x24, "Home"}, {0x25, "Left"}, {0x26, "Up"}, {0x27, "Right"},
    {0x28, "Down"}, {0x2D, "Insert"}, {0x2E, "Delete"}, {0x60, "Num0"}, {0x61, "Num1"}, {0x62, "Num2"}, {0x63, "Num3"},
    {0x64, "Num4"}, {0x65, "Num5"}, {0x66, "Num6"}, {0x67, "Num7"}, {0x68, "Num8"}, {0x69, "Num9"}, {0x6A, "NumStar"},
    {0x6B, "NumPlus"}, {0x6D, "NumMinus"}, {0x6E, "NumPeriod"}, {0x6F, "NumSlash"}, {0x70, "F1"}, {0x71, "F2"},
    {0x72, "F3"}, {0x73, "F4"}, {0x74, "F5"}, {0x75, "F6"}, {0x76, "F7"}, {0x77, "F8"}, {0x78, "F9"}, {0x79, "F10"},
    {0x7A, "F11"}, {0x7B, "F12"}, {0x7C, "F13"}, {0x7D, "F14"}, {0x7E, "F15"}, {0x7F, "F16"}, {0x80, "F17"},
    {0x81, "F18"}, {0x82, "F19"}, {0x83, "F20"}, {0x84, "F21"}, {0x85, "F22"}, {0x86, "F23"}, {0x87, "F24"},
    {0x91, "ScrollLock"},
};

// The character keys: their scan code (set 1) names the physical position, in the key map's US names.
struct Position final {
    std::uint32_t scan_code;
    std::uint32_t us_virtual_key;
    std::string_view name;
};
constexpr Position positions[] = {
    {0x02, '1', "1"}, {0x03, '2', "2"}, {0x04, '3', "3"}, {0x05, '4', "4"}, {0x06, '5', "5"}, {0x07, '6', "6"},
    {0x08, '7', "7"}, {0x09, '8', "8"}, {0x0A, '9', "9"}, {0x0B, '0', "0"}, {0x0C, 0xBD, "-"}, {0x0D, 0xBB, "="},
    {0x10, 'Q', "Q"}, {0x11, 'W', "W"}, {0x12, 'E', "E"}, {0x13, 'R', "R"}, {0x14, 'T', "T"}, {0x15, 'Y', "Y"},
    {0x16, 'U', "U"}, {0x17, 'I', "I"}, {0x18, 'O', "O"}, {0x19, 'P', "P"}, {0x1A, 0xDB, "["}, {0x1B, 0xDD, "]"},
    {0x1E, 'A', "A"}, {0x1F, 'S', "S"}, {0x20, 'D', "D"}, {0x21, 'F', "F"}, {0x22, 'G', "G"}, {0x23, 'H', "H"},
    {0x24, 'J', "J"}, {0x25, 'K', "K"}, {0x26, 'L', "L"}, {0x27, 0xBA, ";"}, {0x28, 0xDE, "'"}, {0x29, 0xC0, "QuoteLeft"},
    {0x2B, 0xDC, "\\"}, {0x2C, 'Z', "Z"}, {0x2D, 'X', "X"}, {0x2E, 'C', "C"}, {0x2F, 'V', "V"}, {0x30, 'B', "B"},
    {0x31, 'N', "N"}, {0x32, 'M', "M"}, {0x33, 0xBC, ","}, {0x34, 0xBE, "."}, {0x35, 0xBF, "/"},
};

// The virtual keys that type a character, so their position follows the layout.
[[nodiscard]] constexpr bool character_key(const std::uint32_t vk) noexcept {
    return (vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z') || (vk >= 0xBA && vk <= 0xC0) || (vk >= 0xDB && vk <= 0xDF)
        || vk == 0xE2;
}

[[nodiscard]] std::uint32_t us_scan_code(const std::uint32_t vk) noexcept {
    for (const Position& position : positions)
        if (position.us_virtual_key == vk) return position.scan_code;
    return 0;
}

[[nodiscard]] std::optional<std::uint32_t> number(const std::string_view text) noexcept {
    std::uint32_t value{};
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    if (text.empty() || error != std::errc{} || stop != end) return std::nullopt;
    return value;
}

class TextRetailSource final : public RetailSource {
public:
    explicit TextRetailSource(std::string_view text) {
        std::string key;
        while (!text.empty()) {
            const auto newline = text.find('\n');
            std::string_view line = text.substr(0, newline);
            text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.empty() || line.front() == '#') continue;
            if (line.front() == '[' && line.back() == ']') {
                key = line.substr(1, line.size() - 2);
                continue;
            }
            const auto equals = line.find('=');
            if (equals == std::string_view::npos) continue;
            const std::string_view name = line.substr(0, equals);
            const auto value = number(line.substr(equals + 1));
            if (key == "layout") {
                const auto vk = number(name);
                if (vk && value) layout_[*vk] = *value;
                continue;
            }
            values_[{key, std::string(name)}] = value;
        }
    }

    bool supported() const noexcept override { return true; }

    RetailRead dword(const std::string_view key, const std::string_view name, std::uint32_t& value) const override {
        const auto found = values_.find({std::string(key), std::string(name)});
        if (found == values_.end()) return RetailRead::absent;
        if (!found->second) return RetailRead::failed;
        value = *found->second;
        return RetailRead::ok;
    }

    std::uint32_t scan_code(const std::uint32_t virtual_key) const override {
        const auto found = layout_.find(virtual_key);
        return found != layout_.end() ? found->second : us_scan_code(virtual_key);
    }

private:
    std::map<std::pair<std::string, std::string>, std::optional<std::uint32_t>> values_;
    std::map<std::uint32_t, std::uint32_t> layout_;
};

// Whether a command's override changes what a key does in this build: an editable row, or a row-less group command.
[[nodiscard]] bool reads_the_map(const KeyMapCommand& row) noexcept {
    return key_row_editable(row) || (!row.has_row() && row.has_consumer());
}

// One stored entry against its table default (KM-I3, KM-I4); nothing for an entry the player never changed.
[[nodiscard]] std::optional<RetailKeyEntry> changed_entry(const RetailSource& source, const std::string& key,
                                                          const KeyMapCommand& row) {
    RetailKeyEntry entry;
    entry.command = row.command;
    const std::string index = std::to_string(row.index);
    std::uint32_t virtual_key{}; // KM-S5: an absent keycode reads as unbound, an absent modifier as none
    std::uint32_t modifier{};
    const RetailRead key_read = source.dword(key, "KeySettingKeycode" + index, virtual_key);
    const RetailRead modifier_read = source.dword(key, "KeySettingModifier" + index, modifier);
    if (key_read == RetailRead::failed || modifier_read == RetailRead::failed) {
        entry.outcome = RetailOutcome::skipped;
        entry.skip = RetailSkip::unreadable;
        return entry;
    }
    if (key_read == RetailRead::absent) virtual_key = 0;
    if (modifier_read == RetailRead::absent) modifier = 0;
    if (virtual_key == row.virtual_key && modifier == row.modifier) return std::nullopt;
    if (virtual_key == 0) { // no key press has code 0, so the command answers to nothing
        entry.chord = unbound_key_text;
        return entry;
    }
    if (modifier > 3) {
        entry.outcome = RetailOutcome::skipped;
        entry.skip = RetailSkip::modifier;
        return entry;
    }
    const std::string_view name = retail_key_name(source, virtual_key);
    if (name.empty()) {
        entry.outcome = RetailOutcome::skipped;
        entry.skip = RetailSkip::key;
        return entry;
    }
    entry.chord = format_key_chord(KeyChord{modifier == 2, modifier == 1, modifier == 3, name});
    return entry;
}

[[nodiscard]] std::string counted(const std::size_t count, const char* noun) {
    return std::to_string(count) + " " + noun + (count == 1 ? "" : "s");
}

// The values of one profile's Player key, as retail stores them: flags and steps as numbers, levels as float bits.
struct Player final {
    const RetailSource& source;
    const std::string& key;

    [[nodiscard]] std::optional<std::uint32_t> raw(const char* name) const {
        std::uint32_t value{};
        if (source.dword(key, name, value) != RetailRead::ok) return std::nullopt;
        return value;
    }
    // A value the player changed: there, and not the retail game's initial one (KM-I9).
    [[nodiscard]] std::optional<int> number(const char* name, const int initial) const {
        const auto value = raw(name);
        if (!value || std::bit_cast<std::int32_t>(*value) == initial) return std::nullopt;
        return std::bit_cast<std::int32_t>(*value);
    }
    [[nodiscard]] std::optional<bool> flag(const char* name, const bool initial) const {
        const auto value = raw(name);
        if (!value || (*value != 0) == initial) return std::nullopt;
        return *value != 0;
    }
    [[nodiscard]] std::optional<float> level(const char* name, const float initial) const {
        const auto value = raw(name);
        if (!value) return std::nullopt;
        const auto level = std::bit_cast<float>(*value);
        if (!std::isfinite(level) || level == initial) return std::nullopt;
        return level;
    }
};

[[nodiscard]] int scaled(const float value, const float maximum, const int steps) {
    return static_cast<int>(std::lround(std::clamp(value / maximum, 0.0F, 1.0F) * static_cast<float>(steps)));
}

template <typename T>
void take(T& setting, const T value, std::size_t& count) {
    if (setting == value) return;
    setting = value;
    ++count;
}

} // namespace

std::shared_ptr<const RetailSource> text_retail_source(const std::string_view text) {
    return std::make_shared<const TextRetailSource>(text);
}

RetailPlayerKey locate_retail_player(const RetailSource& source) {
    RetailPlayerKey player;
    if (!source.supported()) {
        player.state = RetailState::unsupported;
        return player;
    }
    std::uint32_t profile{}; // KM-I1: CurrentProfile, falling back to Profile0
    if (source.dword("Profiles", "CurrentProfile", profile) != RetailRead::ok) profile = 0;
    player.key = "Profiles\\Profile" + std::to_string(profile) + "\\Player";
    std::uint32_t count{};
    switch (source.dword(player.key, "KeySettingsCount", count)) {
    case RetailRead::absent: player.state = RetailState::absent; return player;
    case RetailRead::failed: player.state = RetailState::damaged; return player;
    case RetailRead::ok: break;
    }
    player.state = RetailState::found;
    player.entries = std::min(count, static_cast<std::uint32_t>(std::size(key_map_table)));
    return player;
}

std::string_view retail_key_name(const RetailSource& source, const std::uint32_t virtual_key) {
    for (const FixedKey& fixed : fixed_keys)
        if (fixed.virtual_key == virtual_key) return fixed.name;
    if (!character_key(virtual_key)) return {};
    const std::uint32_t scan = source.scan_code(virtual_key);
    for (const Position& position : positions)
        if (position.scan_code == scan) return position.name;
    return {};
}

std::size_t RetailKeyImport::count(const RetailOutcome outcome) const noexcept {
    return static_cast<std::size_t>(std::count_if(entries.begin(), entries.end(),
        [outcome](const RetailKeyEntry& entry) { return entry.outcome == outcome; }));
}

RetailKeyImport import_retail_keys(const RetailSource& source, PlayerSettings& draft) {
    RetailKeyImport result;
    const RetailPlayerKey player = locate_retail_player(source);
    result.state = player.state;
    if (player.state != RetailState::found) return result;
    for (std::uint32_t index = 0; index < player.entries; ++index) {
        const KeyMapCommand& row = key_map_table[index]; // KM-I2: the entry index is the command
        auto entry = changed_entry(source, player.key, row);
        if (!entry) continue;
        if (entry->outcome != RetailOutcome::skipped) {
            const KeyChordCheck check = chord_status(draft, row.command, entry->chord);
            if (check.status == KeyChordStatus::project_key || check.status == KeyChordStatus::camera) {
                entry->outcome = RetailOutcome::kept;
                entry->holder = check.holder;
            } else if (set_command_key(draft, row.command, entry->chord)) {
                entry->outcome = reads_the_map(row) ? RetailOutcome::imported : RetailOutcome::unused;
            } else {
                entry->outcome = RetailOutcome::skipped;
                entry->skip = RetailSkip::key;
            }
        }
        result.entries.push_back(std::move(*entry));
    }
    return result;
}

// The initial values below are the ones the retail game gives a new profile before it reads the stored one, as the
// debug build writes them (GQ-9031-F); the names are the ones its options pages write.
RetailOptionsImport import_retail_options(const RetailSource& source, PlayerSettings& draft) {
    RetailOptionsImport result;
    const RetailPlayerKey found = locate_retail_player(source);
    if (found.state != RetailState::found) return result;
    const Player player{source, found.key};
    PlayerSettings next = draft;

    AudioSettings& audio = next.audio;
    const auto volume = [&](const char* name, int& percent) {
        if (const auto value = player.level(name, 0.75F)) take(percent, scaled(*value, 1.0F, 100), result.sound);
    };
    volume("VolumeMaster", audio.master_percent);
    volume("VolumeSFX", audio.sfx_percent);
    volume("VolumeSpeech", audio.speech_percent);
    volume("VolumeMusic", audio.music_percent);
    if (const auto value = player.flag("Subtitles", true)) take(audio.subtitles, *value, result.sound);

    VideoSettings& video = next.video;
    // A size is one setting: both halves are read together, and a half that is no display size takes neither.
    const auto size = [&](const char* width_name, const char* height_name, int& width, int& height) {
        std::uint32_t w = 800;
        std::uint32_t h = 600;
        if (const auto value = player.raw(width_name)) w = *value;
        if (const auto value = player.raw(height_name)) h = *value;
        const auto usable = [](const std::uint32_t side) {
            return side >= static_cast<std::uint32_t>(display_size_minimum) && side <= static_cast<std::uint32_t>(display_size_maximum);
        };
        if ((w == 800 && h == 600) || !usable(w) || !usable(h)) return;
        if (width == static_cast<int>(w) && height == static_cast<int>(h)) return;
        width = static_cast<int>(w);
        height = static_cast<int>(h);
        ++result.video;
    };
    size("ScreenWidth", "ScreenHeight", video.fullscreen_width, video.fullscreen_height);
    size("WindowWidth", "WindowHeight", video.window_width, video.window_height);
    if (const auto value = player.flag("Windowed", false)) take(video.windowed, *value, result.video);
    if (const auto value = player.flag("VsyncEnabled", false)) take(video.vsync, *value, result.video);
    if (const auto value = player.level("Gamma", 1.0F))
        take(video.gamma_permille, static_cast<int>(std::lround(std::clamp(*value, 0.0F, 10.0F) * 1000.0F)), result.video);
    if (const auto value = player.flag("HardwareCursor", true)) take(video.hardware_cursor, *value, result.video);
    if (const auto value = player.number("GraphicsDetail", 2)) take(video.detail_level, *value, result.video);
    if (const auto value = player.number("HeatDistortion", detail_automatic))
        take(video.detail[detail_slot_heat], *value > 0 ? 1 : 0, result.video);

    GameplaySettings& game = next.gameplay;
    if (const auto value = player.number("TacticalGameSpeed", 2)) take(game.tactical_speed, *value, result.game);
    if (const auto value = player.number("StrategicGameSpeed", 2)) take(game.strategic_speed, *value, result.game);
    // The Game page writes ScrollSpeed (0..3 over ten stops, ST-G2) and AbsoluteScroll, not their namesakes.
    if (const auto value = player.level("ScrollSpeed", 1.0F))
        take(game.scroll_stop, scaled(*value, static_cast<float>(scroll_speed_maximum), scroll_stop_count - 1), result.game);
    const auto toggle = [&](const char* name, const bool initial, bool& setting) {
        if (const auto value = player.flag(name, initial)) take(setting, *value, result.game);
    };
    toggle("AbsoluteScroll", true, game.absolute_scrolling);
    toggle("RMBScroll", false, game.right_button_scroll);
    toggle("BothButtonsRotate", false, game.both_buttons_rotate);
    toggle("AlternateMouseControl", false, game.alternate_mouse);
    toggle("TooltipDelayed", false, game.delay_tooltips);
    toggle("RedGreenFactionColors", false, game.simplified_faction_colours);
    toggle("AbilitiesDefaultToAutofire", true, game.abilities_autofire);
    toggle("AutoResolve", false, game.ask_auto_resolve);

    static_cast<void>(clamp_settings(next)); // a value outside a setting's range takes the setting's own rule
    draft = std::move(next);
    return result;
}

std::string retail_import_summary(const RetailKeyImport& result, const RetailOptionsImport& options) {
    switch (result.state) {
    case RetailState::absent: return "No Forces of Corruption key settings found on this PC.";
    case RetailState::unsupported: return "Windows only.";
    case RetailState::damaged: return "The key settings could not be read; nothing changed.";
    case RetailState::found: break;
    }
    if (result.entries.empty() && options.total() == 0)
        return "No changed keys or settings in Forces of Corruption; nothing to import.";
    const std::size_t imported = result.count(RetailOutcome::imported);
    const std::size_t unused = result.count(RetailOutcome::unused);
    std::string line = "Imported " + counted(imported, "key");
    if (options.total() != 0) {
        std::string pages;
        for (const auto& [count, page] : {std::pair<std::size_t, const char*>{options.sound, "sound"},
                 std::pair<std::size_t, const char*>{options.video, "video"}, std::pair<std::size_t, const char*>{options.game, "game"}})
            if (count != 0) pages += (pages.empty() ? "" : ", ") + std::string(page);
        line += " and " + counted(options.total(), "setting") + " (" + pages + ")";
    }
    line += " from Forces of Corruption.";
    std::string rest;
    const auto add = [&rest](const std::size_t count, const char* what) {
        if (count != 0) rest += (rest.empty() ? " " : ", ") + std::to_string(count) + what;
    };
    add(result.count(RetailOutcome::kept), " kept by a game setting");
    add(unused, " not used by this build yet");
    add(result.count(RetailOutcome::skipped), " skipped");
    if (!rest.empty()) line += rest + ".";
    if (imported + unused + options.total() != 0) line += " Accept keeps them.";
    return line;
}

} // namespace eawr::presentation::ui
