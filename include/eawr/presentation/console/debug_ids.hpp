#pragma once

// #10014: the debug ID viewer's rules, engine free. A hovered galaxy fleet or planet and a hovered battle unit show the id the
// debug console takes (`kill <id>`, `selected`, `spawn ... <planet>`), for testers and modders. The viewer is part of the
// console: it is off until `debug_ids on` is typed there (#10137, owner 12-10) and exists only where the console may run, so it
// adds no option and no saved setting. Nothing here touches a session, a replay, a save or a hash; the hosting mode lends the
// facts and draws the text.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace eawr::presentation::console {

// What decides whether an id may be shown for one hovered object.
struct DebugIdContext {
    bool toggled{};         // the console's `debug_ids` switch of this game: off until typed, never saved (#10137)
    bool console_enabled{}; // Options > Tweaks "developer console" is on (the switch that gates the console itself)
    bool permitted{};       // the agreed setup permits debug commands: a single-human game, or a multiplayer room whose host allowed cheats
    bool live{};            // a live session that takes console commands (never a replay, a watched battle or a loading screen)
    bool visible{};         // the object is in the local player's fog-filtered view
};

// True only when the viewer is switched on and the console could run a command in this session on this object. Any missing
// condition shows nothing.
[[nodiscard]] constexpr bool debug_id_shown(const DebugIdContext& context) noexcept {
    return context.toggled && context.console_enabled && context.permitted && context.live && context.visible;
}

// The text appended to a hover line: `#<id> <name> (<faction>)`. An empty name or faction leaves its part out
// (`#4012`, `#4012 Name`, `#4012 (Faction)`).
[[nodiscard]] std::string debug_id_text(std::uint64_t id, std::string_view name, std::string_view faction);

// debug_id_text when the context allows it, else an empty string.
[[nodiscard]] std::string debug_id_line(const DebugIdContext& context, std::uint64_t id, std::string_view name,
    std::string_view faction);

// What the copy chord puts on the clipboard: the bare decimal id, the form `kill` and `selected` take.
[[nodiscard]] std::string debug_id_clipboard_text(std::uint64_t id);

// One hovered icon can stand for several fleets: one line each, at most `cap` lines, then `+N more`.
struct DebugIdEntry {
    std::uint64_t id{};
    std::string name;
    std::string faction;
};
inline constexpr std::size_t debug_id_line_cap = 6;
[[nodiscard]] std::string debug_id_lines(const DebugIdContext& context, std::span<const DebugIdEntry> entries,
    std::size_t cap = debug_id_line_cap);

// The copy chord: Ctrl+Shift+C pressed (not an auto-repeat) with no other modifier, while an id is hovered. It is a key press, never
// a mouse click: a battle ctrl+click on an own unit is retail select-all-of-this-type (select-all-of-the-type-on-screen), and the click must stay a
// selection. Ctrl+Shift+C is no default chord of the key map (docs/ui/keyboard-map.md: Ctrl+C and Shift+C are abilities, each with
// exactly its own modifier), so the chord answers nothing else.
struct DebugIdKeyPress {
    bool pressed{};   // a key-down event, not a release
    bool echo{};      // an auto-repeat of a held key
    bool ctrl{};
    bool shift{};
    bool alt{};
    bool meta{};
    bool key_c{};     // the C key (physical position)
};
[[nodiscard]] constexpr bool debug_id_copy_chord(const DebugIdKeyPress& key) noexcept {
    return key.pressed && !key.echo && key.ctrl && key.shift && !key.alt && !key.meta && key.key_c;
}

} // namespace eawr::presentation::console
