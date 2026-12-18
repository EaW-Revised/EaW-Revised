#pragma once

namespace eawr::presentation::godot_backend {

// Starting from the Steam library (opt-in, eawr/platform/steam_launch.hpp): loads the player's own installed Steam
// library and initialises it, only when the stand-in named one and Steam started the game. Nothing else is called.
// Does nothing on every other start and on other platforms.
void load_player_steam_library();
// Shuts the library down again when it was initialised.
void unload_player_steam_library();

} // namespace eawr::presentation::godot_backend
