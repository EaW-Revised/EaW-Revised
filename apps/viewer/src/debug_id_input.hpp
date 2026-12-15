#pragma once

// #10014: a Godot key event as the debug ID viewer's copy chord (Ctrl+Shift+C, see debug_ids.hpp). Header-only.

#include "eawr/presentation/console/debug_ids.hpp"

#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/input_event_key.hpp>

namespace eawr::presentation::godot_backend {

[[nodiscard]] inline bool debug_id_copy_pressed(const godot::InputEventKey& event) {
    const auto physical = event.get_physical_keycode();
    const auto code = physical != godot::KEY_NONE ? physical : event.get_keycode();
    return console::debug_id_copy_chord({event.is_pressed(), event.is_echo(), event.is_ctrl_pressed(), event.is_shift_pressed(),
        event.is_alt_pressed(), event.is_meta_pressed(), code == godot::KEY_C});
}

} // namespace eawr::presentation::godot_backend
