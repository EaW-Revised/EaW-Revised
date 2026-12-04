#pragma once

// #9031: a Godot key event as a key-map chord (docs/ui/keyboard-map.md), so the viewer's key consumers compare the
// pressed key with ui::effective_key instead of KEY_* literals. Header-only: no viewer source list entry.

#include "eawr/presentation/ui/key_map.hpp"

#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/input_event_key.hpp>

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace eawr::presentation::godot_backend {

// A Godot key code as a key-map key name (the names ui::parse_key_chord takes); empty for a key the map has no
// name for.
[[nodiscard]] inline std::string_view key_map_name(const std::int64_t code) noexcept {
    using namespace godot;
    static constexpr std::string_view letters[] = {"A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
        "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z"};
    static constexpr std::string_view digits[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
    static constexpr std::string_view pad[] = {"Num0", "Num1", "Num2", "Num3", "Num4", "Num5", "Num6", "Num7", "Num8", "Num9"};
    static constexpr std::string_view functions[] = {"F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11",
        "F12", "F13", "F14", "F15", "F16", "F17", "F18", "F19", "F20", "F21", "F22", "F23", "F24"};
    const auto at = [code](const Key first, const Key last) -> std::ptrdiff_t {
        const auto low = static_cast<std::int64_t>(first);
        return code >= low && code <= static_cast<std::int64_t>(last) ? static_cast<std::ptrdiff_t>(code - low) : -1;
    };
    if (const auto i = at(KEY_A, KEY_Z); i >= 0) return letters[static_cast<std::size_t>(i)];
    if (const auto i = at(KEY_0, KEY_9); i >= 0) return digits[static_cast<std::size_t>(i)];
    if (const auto i = at(KEY_KP_0, KEY_KP_9); i >= 0) return pad[static_cast<std::size_t>(i)];
    if (const auto i = at(KEY_F1, KEY_F24); i >= 0) return functions[static_cast<std::size_t>(i)];
    switch (code) {
    case KEY_UP: return "Up";
    case KEY_DOWN: return "Down";
    case KEY_LEFT: return "Left";
    case KEY_RIGHT: return "Right";
    case KEY_INSERT: return "Insert";
    case KEY_DELETE: return "Delete";
    case KEY_HOME: return "Home";
    case KEY_END: return "End";
    case KEY_PAGEUP: return "PageUp";
    case KEY_PAGEDOWN: return "PageDown";
    case KEY_ENTER: return "Enter";
    case KEY_TAB: return "Tab";
    case KEY_SPACE: return "Space";
    case KEY_ESCAPE: return "Escape";
    case KEY_BACKSPACE: return "Backspace";
    case KEY_SCROLLLOCK: return "ScrollLock";
    case KEY_PAUSE: return "Pause";
    case KEY_QUOTELEFT: return "QuoteLeft";
    case KEY_KP_SUBTRACT: return "NumMinus";
    case KEY_KP_ADD: return "NumPlus";
    case KEY_KP_MULTIPLY: return "NumStar";
    case KEY_KP_DIVIDE: return "NumSlash";
    case KEY_KP_PERIOD: return "NumPeriod";
    case KEY_KP_ENTER: return "NumEnter";
    case KEY_BRACKETLEFT: return "[";
    case KEY_BRACKETRIGHT: return "]";
    case KEY_SEMICOLON: return ";";
    case KEY_APOSTROPHE: return "'";
    case KEY_COMMA: return ",";
    case KEY_PERIOD: return ".";
    case KEY_SLASH: return "/";
    case KEY_BACKSLASH: return "\\";
    case KEY_MINUS: return "-";
    case KEY_EQUAL: return "=";
    default: return {};
    }
}

// The Godot key code of a key-map key name (the inverse of key_map_name); 0 for a name the map has none for. The scripted
// `key:` step builds its key events with it, so the options screen's tests go through the real input path (#9031 PR 3).
[[nodiscard]] inline std::int64_t key_map_code_of(const std::string_view name) noexcept {
    using namespace godot;
    if (name.empty()) return 0;
    const auto special = static_cast<std::int64_t>(KEY_SPECIAL);
    for (std::int64_t code = 0; code < 0x200; ++code) {
        if (key_map_name(code) == name) return code;
        if (key_map_name(special + code) == name) return special + code;
    }
    return 0;
}

// The physical key (the layout-independent position, KM-B2), else the logical one for an event without it.
[[nodiscard]] inline std::int64_t key_map_code(const godot::InputEventKey& event) {
    const auto physical = event.get_physical_keycode();
    return static_cast<std::int64_t>(physical != godot::KEY_NONE ? physical : event.get_keycode());
}

// The chord of a key event: its key and the held Ctrl, Shift and Alt (Meta is not a key-map modifier).
[[nodiscard]] inline presentation::ui::KeyChord key_map_chord(const godot::InputEventKey& event) {
    return presentation::ui::KeyChord{event.is_ctrl_pressed(), event.is_shift_pressed(), event.is_alt_pressed(),
                                      key_map_name(key_map_code(event))};
}

} // namespace eawr::presentation::godot_backend
