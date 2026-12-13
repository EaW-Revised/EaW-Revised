#include "eawr/presentation/ui/key_map.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace eawr::presentation::ui {
namespace {

constexpr const auto& table = key_map_table;

// Physical key names a chord may use. Letters and digits come first so a one-character name maps to its own
// entry; parse_key_chord returns views into this table.
constexpr std::string_view key_names[] = {
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U",
    "V", "W", "X", "Y", "Z", "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12", "F13", "F14", "F15", "F16",
    "F17", "F18", "F19", "F20", "F21", "F22", "F23", "F24",
    "Up", "Down", "Left", "Right", "Insert", "Delete", "Home", "End", "PageUp", "PageDown", "Enter", "Tab",
    "Space", "Escape", "Backspace", "ScrollLock", "Pause", "QuoteLeft",
    "Num0", "Num1", "Num2", "Num3", "Num4", "Num5", "Num6", "Num7", "Num8", "Num9",
    "NumMinus", "NumPlus", "NumStar", "NumSlash", "NumPeriod", "NumEnter",
    "[", "]", ";", "'", ",", ".", "/", "\\", "-", "=",
};

[[nodiscard]] constexpr std::string_view known_key(const std::string_view name) noexcept {
    for (const std::string_view known : key_names)
        if (known == name) return known;
    return {};
}

[[nodiscard]] constexpr bool bare_letter(const KeyChord& chord, const char letter) noexcept {
    return chord.modifier_count() == 0 && chord.key.size() == 1 && chord.key[0] == letter;
}

// Every table row is well formed: a known key, a modifier 0..3, the gadget naming the command (the generator
// refuses duplicate commands and chords), and the camera preset's letters off every bare default (ST-K3
// validates the preset at compile time).
static_assert([] {
    for (std::size_t i = 0; i < std::size(table); ++i) {
        const KeyMapCommand& row = table[i];
        if (row.index != i || row.modifier > 3 || known_key(row.key).empty()) return false;
        if (row.has_row() != (row.page != 0)) return false;
        if (row.has_row() && (!row.gadget.starts_with("IDC_EDIT_") || row.gadget.substr(9) != row.command)) return false;
    }
    for (std::size_t i = 0; i < camera_key_moves.size(); ++i) {
        const char moved = camera_key_moves[i].wasd;
        if (std::string_view("WASD").find(moved) != std::string_view::npos) return false;
        for (const KeyMapCommand& row : table)
            if (bare_letter(default_chord(row), moved)) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (moved == camera_key_moves[j].wasd) return false;
    }
    return true;
}());

[[nodiscard]] std::string_view letter_name(const char letter) noexcept {
    return letter >= 'A' && letter <= 'Z' ? key_names[static_cast<std::size_t>(letter - 'A')] : std::string_view{};
}

// KM-B6: the four scroll rows in index order, with the letter the WASD choice adds to each.
struct CameraScrollRow final {
    std::string_view command;
    CameraPan pan{};
    std::string_view letter;
};
constexpr CameraScrollRow camera_scroll_rows[] = {
    {"SCROLL_UP", CameraPan::forward, "W"}, {"SCROLL_DOWN", CameraPan::back, "S"},
    {"SCROLL_LEFT", CameraPan::left, "A"}, {"SCROLL_RIGHT", CameraPan::right, "D"},
};
static_assert([] {
    std::size_t at = 0;
    for (const KeyMapCommand& row : table)
        if (row.consumer == camera_scroll_consumer) {
            if (at >= std::size(camera_scroll_rows) || camera_scroll_rows[at].command != row.command) return false;
            ++at;
        }
    return at == std::size(camera_scroll_rows);
}(), "the table's camera rows are the four scroll rows");

[[nodiscard]] const CameraScrollRow* scroll_row(const KeyMapCommand& row) noexcept {
    for (const CameraScrollRow& entry : camera_scroll_rows)
        if (entry.command == row.command) return &entry;
    return nullptr;
}

// The binding a command has without a player override: the camera preset's key, else the table default.
[[nodiscard]] KeyChord project_default(const PlayerSettings& settings, const KeyMapCommand& row) noexcept {
    const KeyChord chord = default_chord(row);
    if (settings.camera_wasd && row.has_row()) {
        if (const CameraScrollRow* scroll = scroll_row(row)) return KeyChord{false, false, false, scroll->letter};
        for (const CameraKeyMove& move : camera_key_moves)
            if (move.control == row.gadget && bare_letter(chord, move.retail)) return KeyChord{false, false, false, letter_name(move.wasd)};
    }
    return chord;
}

[[nodiscard]] std::optional<KeyChord> usable_override(const PlayerSettings& settings, const KeyMapCommand& row) {
    const auto found = settings.keys.find(std::string(row.command));
    if (found == settings.keys.end()) return std::nullopt;
    const auto chord = parse_key_chord(found->second);
    if (!chord || chord->modifier_count() > 1) return std::nullopt;
    return chord;
}

[[nodiscard]] bool unbound(const PlayerSettings& settings, const KeyMapCommand& row) {
    const auto found = settings.keys.find(std::string(row.command));
    return found != settings.keys.end() && found->second == unbound_key_text;
}

[[nodiscard]] std::optional<KeyChord> effective_of(const PlayerSettings& settings, const KeyMapCommand& row) {
    if (unbound(settings, row)) return std::nullopt; // KM-B2: no fallback to the default
    if (const auto chord = usable_override(settings, row)) return *chord;
    return project_default(settings, row);
}

// A command the player has neither bound nor unbound.
[[nodiscard]] bool follows_default(const PlayerSettings& settings, const KeyMapCommand& row) {
    return !unbound(settings, row) && !usable_override(settings, row);
}

// Whether a command answers to `chord`. A scroll row that follows the camera choice also answers to its arrow, which
// scrolls under both choices (KM-B6).
[[nodiscard]] bool holds(const PlayerSettings& settings, const KeyMapCommand& row, const KeyChord& chord) {
    if (effective_of(settings, row) == chord) return true;
    return scroll_row(row) != nullptr && follows_default(settings, row) && chord == default_chord(row);
}

// Whether two commands answer to a chord both have.
[[nodiscard]] bool shares_a_chord(const PlayerSettings& settings, const KeyMapCommand& row, const KeyMapCommand& other) {
    const auto chord = effective_of(settings, row);
    if (chord && holds(settings, other, *chord)) return true;
    return scroll_row(row) != nullptr && follows_default(settings, row) && holds(settings, other, default_chord(row));
}

} // namespace

std::span<const KeyMapCommand> key_map_commands() noexcept { return table; }

const KeyMapCommand* find_key_command(const std::string_view command) noexcept {
    for (const KeyMapCommand& row : table)
        if (row.command == command) return &row;
    return nullptr;
}

const KeyMapCommand* find_key_command_by_gadget(const std::string_view gadget) noexcept {
    if (gadget.empty()) return nullptr;
    for (const KeyMapCommand& row : table)
        if (row.gadget == gadget) return &row;
    return nullptr;
}

std::optional<KeyChord> parse_key_chord(std::string_view text) noexcept {
    KeyChord chord;
    while (true) {
        const auto plus = text.find('+');
        // "Ctrl++" would name a plus key; no physical key is called "+" (NumPlus, "=").
        if (plus == std::string_view::npos || plus == 0) break;
        const std::string_view modifier = text.substr(0, plus);
        bool* held = modifier == "Ctrl" ? &chord.ctrl : modifier == "Shift" ? &chord.shift : modifier == "Alt" ? &chord.alt : nullptr;
        if (held == nullptr || *held) return std::nullopt;
        *held = true;
        text.remove_prefix(plus + 1);
    }
    chord.key = known_key(text);
    if (chord.key.empty()) return std::nullopt;
    return chord;
}

std::string format_key_chord(const KeyChord& chord) {
    std::string text;
    if (chord.ctrl) text += "Ctrl+";
    if (chord.shift) text += "Shift+";
    if (chord.alt) text += "Alt+";
    text += chord.key;
    return text;
}

std::optional<KeyChord> effective_key(const PlayerSettings& settings, const std::string_view command) noexcept {
    const KeyMapCommand* row = find_key_command(command);
    if (row == nullptr) return std::nullopt;
    return effective_of(settings, *row);
}

std::optional<KeyChord> effective_key(const PlayerSettings& settings, const KeyMapCommand& command) noexcept {
    return effective_of(settings, command);
}

namespace {

[[nodiscard]] std::optional<BattleKey> battle_action_of(const KeyMapCommand& row) noexcept {
    constexpr std::pair<std::string_view, BattleKeyAction> plain[] = {
        {"SELECT_ALL", BattleKeyAction::select_all}, {"TETHER_CAMERA", BattleKeyAction::tether_camera}, {"STOP", BattleKeyAction::stop},
        {"ATTACK", BattleKeyAction::attack}, {"MOVE", BattleKeyAction::move},
        {"ATTACK_MOVE", BattleKeyAction::attack_move}, {"GUARD", BattleKeyAction::guard},
        {"WAYPOINT", BattleKeyAction::waypoint}, {"TACTICAL_OVERVIEW", BattleKeyAction::overview},
        {"TOGGLE_INTERFACE", BattleKeyAction::toggle_interface}, {"PLACE_BEACON", BattleKeyAction::place_beacon},
        {"TOGGLE_PLAYER_LIST", BattleKeyAction::player_list}, {"REINFORCE", BattleKeyAction::reinforce},
        {"MISSION_HOLOCRON", BattleKeyAction::mission_holocron},
    };
    for (const auto& [name, action] : plain)
        if (row.command == name) return BattleKey{action, 0, &row};
    // GROUP_<digit>_<suffix> (KM-T4 names).
    constexpr std::string_view prefix = "GROUP_";
    const std::string_view name = row.command;
    if (!name.starts_with(prefix) || name.size() < prefix.size() + 2 || name[prefix.size() + 1] != '_') return std::nullopt;
    const char digit = name[prefix.size()];
    if (digit < '0' || digit > '9') return std::nullopt;
    const auto group = static_cast<std::size_t>(digit - '0');
    constexpr std::pair<std::string_view, BattleKeyAction> groups[] = {
        {"SELECT", BattleKeyAction::group_select}, {"ASSIGN", BattleKeyAction::group_assign},
        {"ADD_TO_SELECTION", BattleKeyAction::group_add_to_selection},
        {"ADD_SELECTION", BattleKeyAction::group_add_selection},
    };
    const std::string_view suffix = name.substr(prefix.size() + 2);
    for (const auto& [tail, action] : groups)
        if (suffix == tail) return BattleKey{action, group, &row};
    return std::nullopt;
}

} // namespace

std::optional<BattleKey> battle_key(const PlayerSettings& settings, const KeyChord& chord) noexcept {
    if (chord.key.empty()) return std::nullopt;
    for (const KeyMapCommand& row : table) { // index order: the lowest index wins (KM-S5)
        if (!row.has_consumer() || !row.ab10.empty()) continue;
        const auto action = battle_action_of(row);
        if (!action) continue;
        if (effective_of(settings, row) == chord) return action;
    }
    return std::nullopt;
}

KeyChordCheck chord_status(const PlayerSettings& settings, const std::string_view command, const std::string_view text) noexcept {
    const KeyMapCommand* row = find_key_command(command);
    if (row == nullptr) return {KeyChordStatus::unknown_command, {}};
    if (text == unbound_key_text) return {};
    const auto chord = parse_key_chord(text);
    if (!chord || chord->modifier_count() > 1) return {KeyChordStatus::malformed, {}};
    // KM-B4: project keys keep their chords (KM-I6 on import; a capture is refused the same way).
    for (std::size_t action = 0; action < selection_commands.size(); ++action) {
        const auto held = parse_key_chord(selection_key(settings, action));
        if (held && *held == *chord) return {KeyChordStatus::project_key, selection_commands[action]};
    }
    const auto tray = parse_key_chord(build_tray_key(settings));
    if (tray && *tray == *chord && row->command != build_tray_shared_command)
        return {KeyChordStatus::project_key, build_tray_command};
    const auto console = parse_key_chord(console_key(settings));
    if (console && *console == *chord) return {KeyChordStatus::project_key, console_command};
    if (settings.camera_wasd && chord->modifier_count() == 0) {
        // The preset's letter stays the camera's while its scroll row follows the preset; the row itself may take it.
        for (const CameraScrollRow& scroll : camera_scroll_rows) {
            if (chord->key != scroll.letter || row->command == scroll.command) continue;
            if (follows_default(settings, *find_key_command(scroll.command))) return {KeyChordStatus::camera, {}};
        }
    }
    for (const KeyMapCommand& other : table) {
        if (&other == row || !other.has_consumer()) continue; // KM-B3: rows without a consumer reserve nothing
        if (holds(settings, other, *chord)) return {KeyChordStatus::duplicate, other.command};
    }
    return {};
}

bool set_command_key(PlayerSettings& settings, const std::string_view command, const std::string_view text) {
    const KeyChordStatus status = chord_status(settings, command, text).status;
    if (status != KeyChordStatus::ok && status != KeyChordStatus::duplicate) return false; // KM-I6: a shared chord is allowed
    if (text == unbound_key_text) {
        settings.keys[std::string(command)] = unbound_key_text;
        return true;
    }
    const KeyMapCommand& row = *find_key_command(command);
    const KeyChord chord = *parse_key_chord(text);
    if (chord == project_default(settings, row)) settings.keys.erase(std::string(command));
    else settings.keys[std::string(command)] = format_key_chord(chord);
    return true;
}

std::string_view shared_chord_holder(const PlayerSettings& settings, const std::string_view command) noexcept {
    const KeyMapCommand* row = find_key_command(command);
    if (row == nullptr || !row->has_consumer()) return {};
    for (const KeyMapCommand& other : table) {
        if (&other == row || !other.has_consumer()) continue;
        if (shares_a_chord(settings, *row, other)) return other.command;
    }
    return {};
}

std::string_view retail_holder_of(const PlayerSettings& settings, const KeyChord& chord) noexcept {
    if (chord.key.empty()) return {};
    for (const KeyMapCommand& row : table)
        if (row.has_consumer() && holds(settings, row, chord)) return row.command;
    return {};
}

std::string refused_row_key(const PlayerSettings& settings, const KeyMapCommand& row) {
    if (key_row_editable(row)) return {};
    return effective_key_text(settings, row.command);
}

bool retail_blocks_build_tray(const PlayerSettings& settings, const KeyChord& chord) noexcept {
    if (chord.key.empty()) return false;
    for (const KeyMapCommand& row : table)
        if (row.has_consumer() && row.command != build_tray_shared_command && holds(settings, row, chord)) return true;
    return false;
}

std::optional<CameraPan> camera_pan(const PlayerSettings& settings, const KeyChord& chord) noexcept {
    if (chord.key.empty()) return std::nullopt;
    for (const CameraScrollRow& scroll : camera_scroll_rows) {
        const KeyMapCommand& row = *find_key_command(scroll.command);
        if (!follows_default(settings, row)) {
            if (effective_of(settings, row) == chord) return scroll.pan;
            continue;
        }
        if (chord.key == row.key) return scroll.pan;
        if (settings.camera_wasd && chord.modifier_count() == 0 && chord.key == scroll.letter) return scroll.pan;
    }
    return std::nullopt;
}

void set_camera_choice(PlayerSettings& settings, const bool wasd) {
    settings.camera_wasd = wasd;
    for (const CameraScrollRow& scroll : camera_scroll_rows) settings.keys.erase(std::string(scroll.command));
}

std::optional<std::string_view> camera_binding_key(const PlayerSettings& settings, const KeyChord& chord,
                                                   const bool released) noexcept {
    if (chord.key.empty()) return std::nullopt;
    static constexpr std::string_view commands[] = {"CAMERA_HOME", "BATTLE_CAM", "CINEMATIC_PREVIEW"};
    const auto set_to = [&](const KeyMapCommand& row) {
        const auto held = effective_of(settings, row);
        return held && held->key == chord.key && (released || *held == chord);
    };
    const bool press_or_release = released || chord.modifier_count() == 0;
    // A scroll row that follows the camera choice needs nothing here: the bindings hold its arrow and the preset's letter.
    for (const CameraScrollRow& scroll : camera_scroll_rows) {
        const KeyMapCommand& row = *find_key_command(scroll.command);
        if (!follows_default(settings, row) && set_to(row)) return row.key;
    }
    for (const auto name : commands) {
        const KeyMapCommand* row = find_key_command(name);
        if (row != nullptr && set_to(*row)) return row->key;
    }
    for (const CameraScrollRow& scroll : camera_scroll_rows) {
        const KeyMapCommand& row = *find_key_command(scroll.command);
        const bool left_behind = chord.key == row.key || (settings.camera_wasd && chord.key == scroll.letter);
        if (!follows_default(settings, row) && left_behind && press_or_release) return std::string_view{""};
    }
    for (const auto name : commands) {
        const KeyMapCommand* row = find_key_command(name);
        if (row != nullptr && chord.key == row->key && press_or_release) return std::string_view{""};
    }
    return std::nullopt;
}

std::string effective_key_text(const PlayerSettings& settings, const std::string_view command) {
    const KeyMapCommand* row = find_key_command(command);
    if (row == nullptr) return {};
    if (!row->has_consumer() && !settings.keys.contains(std::string(command))) return {};
    const auto chord = effective_of(settings, *row);
    return chord ? format_key_chord(*chord) : std::string{};
}

std::size_t restore_retail_defaults(PlayerSettings& draft) {
    return std::erase_if(draft.keys, [](const auto& entry) { return find_key_command(entry.first) != nullptr; });
}

} // namespace eawr::presentation::ui
