#pragma once

// DC-2 (#8371): the one part of the console the menus see. The front end and the skirmish setup read Escape from the
// engine every frame (a key that closed the settings screen must not count as a new press), so consuming the key event
// is not enough: while the console is open, and until the Escape press that closed it is released, they read "not
// down" through this gate. Nothing here costs anything while the console was never opened.

namespace eawr::presentation::godot_backend {

// What a mode that polls Escape must use instead of the raw engine state.
[[nodiscard]] bool console_escape_down(bool raw_down) noexcept;

} // namespace eawr::presentation::godot_backend
