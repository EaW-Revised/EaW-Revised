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
    std::string_view ab10;      // the AB-10 ability this row binds; empty for other rows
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
// project default (the ST-K3 camera preset moves W/A/S/D's commands), else the table default. Nothing for a
// command the table does not know, and nothing for an unbound command (`none`: no fallback to the default).
[[nodiscard]] std::optional<KeyChord> effective_key(const PlayerSettings&, std::string_view command) noexcept;
[[nodiscard]] std::optional<KeyChord> effective_key(const PlayerSettings&, const KeyMapCommand& command) noexcept;

// What a tactical key does in battle input (#9031 consumers): the rows with a consumer outside AB-10 (the ability
// rows go through ability_hotkey) that the battle input reads. SCROLL_* (camera bindings) are not among them.
enum class BattleKeyAction : std::uint8_t {
    select_all,             // SELECT_ALL (S-5a)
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
};
struct BattleKey final {
    BattleKeyAction action{};
    std::size_t group{}; // the control group 0..9 (group actions only)
    const KeyMapCommand* command{};
};
// The battle command whose effective chord is `chord` (KM-S5: the lowest index wins when two share one).
// Nothing for a chord no battle command answers to; an unbound command answers to nothing (KM-B2).
[[nodiscard]] std::optional<BattleKey> battle_key(const PlayerSettings&, const KeyChord& chord) noexcept;

enum class KeyChordStatus : std::uint8_t {
    ok,
    unknown_command, // not a table command
    malformed,       // not a key chord, or more than one modifier (retail stores one, KM-S1)
    project_key,     // a project key holds it (KM-B4: SH-01 selection keys, build tray, console)
    camera,          // the ST-K3 camera preset pans on it (bare W/A/S/D while the preset is on)
    duplicate,       // another command with a consumer answers to it
};
struct KeyChordCheck final {
    KeyChordStatus status{KeyChordStatus::ok};
    std::string_view holder; // the command that holds the chord (project_key, duplicate)
};
// Whether `command` may take `chord` (generalises selection_chord_status). `none` (unbinding) is always ok. Rows without a consumer reserve
// nothing, so they never cause a duplicate (KM-B3, KM-T6). Taking the chord the command already has is ok.
[[nodiscard]] KeyChordCheck chord_status(const PlayerSettings&, std::string_view command, std::string_view chord) noexcept;
// Stores `chord` as the command's override after chord_status says ok; an override equal to the project
// default is erased instead, and `none` stores the unbound override. False (and nothing changed) otherwise.
bool set_command_key(PlayerSettings&, std::string_view command, std::string_view chord);

// KM-M2: drops every retail-command override from `draft` (all pages). Project keys (SELECT_OWN_*, the build
// tray, the console) and the camera preset stay. Returns how many overrides were dropped.
std::size_t restore_retail_defaults(PlayerSettings& draft);

} // namespace eawr::presentation::ui
