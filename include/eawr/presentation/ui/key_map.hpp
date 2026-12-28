#pragma once

// The key map model (docs/ui/keyboard-map.md, legacy #9031): the retail command table, physical key chords,
// the effective binding of a command, whether a command may take a chord, and Restore. Engine-free: no Godot
// type, no input event. PlayerSettings::keys stays the store (`key.<COMMAND>=<chord>` overrides only, KM-B2).
//
// The table is generated from docs/ui/keyboard-map-table.json by src/presentation/ui/generate_key_map_table.py; there is no
// hand-typed copy. Reservations (which chords another binding may not take) are derived from it: only rows
// with a consumer in this build reserve a chord (KM-B3, KM-T6).

#include "eawr/presentation/ui/settings.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace eawr::presentation::ui {

// One retail key-map entry (KM-T1): the registry index is the command.
struct KeyMapCommand final {
    std::uint16_t index{};
    std::string_view command;   // FoC row name without IDC_EDIT_ (KM-T2), or the G-1 name for 123..152 (KM-T4)
    std::string_view gadget;    // the editor row's gadget; empty when the command has no row (KM-T4)
    std::uint8_t page{};        // keyboard page 1..5; 0 when the command has no row
    std::uint16_t virtual_key{}; // the default as stored in an untouched FoC profile (KM-S1)
    std::uint8_t modifier{};    // 0 none, 1 Shift, 2 Ctrl, 3 Alt (KM-S1)
    std::string_view key;       // the default's physical key name (the table's chord without its modifier)
    std::string_view ab10;      // the CBA-10 ability this row binds; empty for other rows
    std::string_view consumer;  // the project feature that reads the key today; empty = none yet (KM-B3)
    std::string_view evidence;  // comma-separated evidence tags (registry, rc, ab10, st-k, g-1)
    std::string_view confirm;   // a "confirm pending" note; empty when the row is confirmed

    [[nodiscard]] constexpr bool has_consumer() const noexcept { return !consumer.empty(); }
    [[nodiscard]] constexpr bool has_row() const noexcept { return !gadget.empty(); }
};

// The generated rows, in index order (KM-T1). Inline so settings.cpp derives its reservations without linking
// key_map.cpp (the mods service compiles settings.cpp alone).
inline constexpr KeyMapCommand key_map_table[] = {
#include "eawr/presentation/ui/key_map_table.inc"
};

// KM-B3 (#9031 PR 3): whether a row's consumer reads the player's key map, so the row may be edited; rows without a
// consumer are not used by this build. A row the table does not know is not a row (KM-B1).
inline constexpr std::string_view camera_scroll_consumer = "ST-K3 camera"; // the scroll rows 69..72 (KM-B6)
inline constexpr std::string_view key_row_reason_unused = "Nothing in this build uses this key yet.";
inline constexpr std::string_view key_row_reason_unknown = "This game has no such key.";
// What a refused row with no key shows in its own box (the reason above stays its tooltip): a row is never greyed without
// saying why (#9031). A refused row that has a key shows the key (refused_row_key).
inline constexpr std::string_view key_row_label_unused = "Not available";
[[nodiscard]] constexpr bool key_row_editable(const KeyMapCommand& row) noexcept {
    return row.has_row() && row.has_consumer();
}
// Why a row cannot be edited; empty when it can.
[[nodiscard]] constexpr std::string_view key_row_reason(const KeyMapCommand& row) noexcept {
    return key_row_editable(row) ? std::string_view{} : key_row_reason_unused;
}

[[nodiscard]] std::span<const KeyMapCommand> key_map_commands() noexcept;
[[nodiscard]] const KeyMapCommand* find_key_command(std::string_view command) noexcept;
// By editor gadget (`IDC_EDIT_GUARD`); null for IDC_EDIT_IP and any gadget the table does not know (KM-T3, KM-B1).
[[nodiscard]] const KeyMapCommand* find_key_command_by_gadget(std::string_view gadget) noexcept;

// A physical key chord. `key` names a physical key (US positions: letters A-Z, digits 0-9, F1-F24, Up, Down,
// Left, Right, Insert, Delete, Home, End, PageUp, PageDown, Enter, Tab, Space, Escape, Backspace, ScrollLock,
// Pause, QuoteLeft, Num0-Num9, NumMinus, NumPlus, NumStar, NumSlash, NumPeriod, NumEnter, and the punctuation
// keys [ ] ; ' , . / \ - =); labels follow the active layout (KM-B2). The text form is "Ctrl+Shift+Alt+<key>"
// with the held modifiers in that order. Mouse buttons are not key chords (SH-01 keeps its own mouse chords).
struct KeyChord final {
    bool ctrl{};
    bool shift{};
    bool alt{};
    std::string_view key; // compared by text; parse_key_chord returns a view into a static name table

    [[nodiscard]] constexpr int modifier_count() const noexcept { return int{ctrl} + int{shift} + int{alt}; }
    friend constexpr bool operator==(const KeyChord& a, const KeyChord& b) noexcept {
        return a.ctrl == b.ctrl && a.shift == b.shift && a.alt == b.alt && a.key == b.key;
    }
};

// The table default of a command, as a chord (modifier 1 Shift, 2 Ctrl, 3 Alt).
[[nodiscard]] constexpr KeyChord default_chord(const KeyMapCommand& command) noexcept {
    return KeyChord{command.modifier == 2, command.modifier == 1, command.modifier == 3, command.key};
}

// Whether a row with a consumer in this build answers to `chord` by default, or the camera preset takes it (bare
// W, A, S, D and the letters the preset moves commands to). Settings-free: what an XML-authored default must avoid.
// Replaces the hand-kept reserved letter strings; rows without a consumer reserve nothing (KM-B3, KM-T6).
[[nodiscard]] constexpr bool key_chord_reserved_by_default(const KeyChord& chord) noexcept {
    for (const KeyMapCommand& row : key_map_table)
        if (row.has_consumer() && default_chord(row) == chord) return true;
    if (chord.modifier_count() != 0 || chord.key.size() != 1) return false;
    const char letter = chord.key[0];
    if (letter == 'W' || letter == 'A' || letter == 'S' || letter == 'D') return true;
    for (const CameraKeyMove& move : camera_key_moves)
        if (move.wasd == letter) return true;
    return false;
}

// Nothing for an unknown key name, an empty key, a repeated or unknown modifier, or surrounding spaces.
[[nodiscard]] std::optional<KeyChord> parse_key_chord(std::string_view text) noexcept;
[[nodiscard]] std::string format_key_chord(const KeyChord& chord);
// KM-B2: the stored text of an unbound override (`key.<COMMAND>=none`). A missing line means the default.
inline constexpr std::string_view unbound_key_text = "none";

// The chord a retail command answers to: the player's override when it is a usable key chord, else the
// project default (the ST-K3 camera preset moves W/A/S/D's commands and puts those letters in the four scroll rows,
// KM-B6), else the table default. Nothing for a command the table does not know, and nothing for an unbound command
// (`none`: no fallback to the default).
[[nodiscard]] std::optional<KeyChord> effective_key(const PlayerSettings&, std::string_view command) noexcept;
[[nodiscard]] std::optional<KeyChord> effective_key(const PlayerSettings&, const KeyMapCommand& command) noexcept;

// What a tactical key does in battle input (#9031 consumers): the rows with a consumer outside CBA-10 (the ability
// rows go through ability_hotkey) that the battle input reads. SCROLL_* are not among them: the camera reads them
// (camera_pan, camera_binding_key).
enum class BattleKeyAction : std::uint8_t {
    select_all,             // SELECT_ALL (S-5a)
    tether_camera,          // TETHER_CAMERA (TT-6)
    group_select,           // GROUP_n_SELECT (G-1)
    group_assign,           // GROUP_n_ASSIGN
    group_add_to_selection, // GROUP_n_ADD_TO_SELECTION: the group joins the selection
    group_add_selection,    // GROUP_n_ADD_SELECTION: the selection joins the group
    stop,                   // OR-01
    attack,
    move,
    attack_move,
    guard,
    waypoint,
    overview,               // TACTICAL_OVERVIEW
    place_beacon,           // PLACE_BEACON (HCB-12a)
    toggle_interface,       // TOGGLE_INTERFACE: the command bar and the radar (interface_visibility.hpp)
    player_list,            // TOGGLE_PLAYER_LIST: the multiplayer roster panel (mp_roster.hpp)
    reinforce,              // REINFORCE: a press of the reinforcements button (PU-70)
    mission_holocron,       // MISSION_HOLOCRON: shows or hides the objective list (WGP-212)
};
struct BattleKey final {
    BattleKeyAction action{};
    std::size_t group{}; // the control group 0..9 (group actions only)
    const KeyMapCommand* command{};
};
// The battle command whose effective chord is `chord` (KM-S5: the lowest index wins when two share one).
// Nothing for a chord no battle command answers to; an unbound command answers to nothing (KM-B2).
[[nodiscard]] std::optional<BattleKey> battle_key(const PlayerSettings&, const KeyChord& chord) noexcept;

// The camera's configured bindings answer to fixed keys (the arrows, C unit preview, Space battle camera, Home view reset).
// This is the key the camera should see for a pressed or released chord, so those follow the key map (KM-B2, KM-B6): the
// command's default key name when the chord is its effective one; "" when the chord is a default (for a scroll row also the
// camera choice's letter) its command has left; nothing otherwise (the key as it is). A release matches on the key alone,
// as the held modifiers may have changed.
[[nodiscard]] std::optional<std::string_view> camera_binding_key(const PlayerSettings&, const KeyChord& chord,
                                                                 bool released) noexcept;

// KM-B6: the way a held key scrolls the view, by the four scroll rows; nothing for a key that scrolls none. A row the
// player has not set follows the Camera keys choice: its arrow (with any modifier held), and with WASD also its bare
// letter. A row the player set scrolls on that chord only; an unbound one on none. The lower row wins a shared chord.
enum class CameraPan : std::uint8_t { forward, back, left, right };
[[nodiscard]] std::optional<CameraPan> camera_pan(const PlayerSettings&, const KeyChord& chord) noexcept;
// KM-B6: the Camera keys choice fills the four scroll rows: choosing one drops the keys the player set on them.
void set_camera_choice(PlayerSettings&, bool wasd);

// MISSION_HOLOCRON's default is Tab, which the galactic build tray (a project key, galaxy only) also holds. They may
// share it: in the galaxy the tray answers (KM-I6), in a battle there is no tray and the holocron does.
inline constexpr std::string_view build_tray_shared_command = "MISSION_HOLOCRON";
// Whether a retail command other than the shared one answers to `chord`, so the build tray may not take it.
[[nodiscard]] bool retail_blocks_build_tray(const PlayerSettings&, const KeyChord& chord) noexcept;

enum class KeyChordStatus : std::uint8_t {
    ok,
    unknown_command, // not a table command
    malformed,       // not a key chord, or more than one modifier (retail stores one, KM-S1)
    project_key,     // a project key holds it (KM-B4: SH-01 selection keys, build tray, console)
    camera,          // the ST-K3 camera preset scrolls on it (bare W/A/S/D while its scroll row follows the preset)
    duplicate,       // another command with a consumer answers to it
};
struct KeyChordCheck final {
    KeyChordStatus status{KeyChordStatus::ok};
    std::string_view holder; // the command that holds the chord (project_key, duplicate)
};
// Whether `command` may take `chord` (generalises selection_chord_status). `none` (unbinding) is always ok. Rows without a consumer reserve
// nothing, so they never cause a duplicate (KM-B3, KM-T6). Taking the chord the command already has is ok. `duplicate` is a
// warning, not a refusal (KM-I6: retail's editor lets two commands share a chord, the lower index fires, KM-S5); the other
// statuses refuse.
[[nodiscard]] KeyChordCheck chord_status(const PlayerSettings&, std::string_view command, std::string_view chord) noexcept;
// Stores `chord` as the command's override when chord_status says ok or duplicate (KM-I6); an override equal to the project
// default is erased instead, and `none` stores the unbound override. False (and nothing changed) otherwise.
bool set_command_key(PlayerSettings&, std::string_view command, std::string_view chord);

// KM-I6: the other command (a table row with a consumer) that answers to the same effective chord as `command`, the lowest
// index first; empty when none does, or when `command` has no consumer, is unbound or unknown. The page marks both rows.
[[nodiscard]] std::string_view shared_chord_holder(const PlayerSettings&, std::string_view command) noexcept;
// The command (a table row with a consumer) whose effective chord is `chord`, the lowest index first; empty when none.
// SH-01, the build tray and the console use it so a capture never takes a chord a rebound retail row answers to.
[[nodiscard]] std::string_view retail_holder_of(const PlayerSettings&, const KeyChord& chord) noexcept;
// The text of a command's effective chord for display; empty for an unbound command, an unknown one, or a row without a
// consumer that has no override (the page does not advertise a key that does nothing, KM-B3).
[[nodiscard]] std::string effective_key_text(const PlayerSettings&, std::string_view command);

// The key a refused row shows: the override it holds. Empty when it has none, and for a row that can be edited.
[[nodiscard]] std::string refused_row_key(const PlayerSettings&, const KeyMapCommand& row);

// KM-M2: drops every retail-command override from `draft` (all pages). Project keys (SELECT_OWN_*, the build
// tray, the console) and the camera preset stay. Returns how many overrides were dropped.
std::size_t restore_retail_defaults(PlayerSettings& draft);

} // namespace eawr::presentation::ui
