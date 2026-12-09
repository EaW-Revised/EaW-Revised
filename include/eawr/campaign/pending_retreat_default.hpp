#pragma once

namespace eawr::campaign {

// DEV-43 (#9634): whether Retreat at the pending-battle prompt is available when nobody switched it. ONE constant for both
// switches: the solo tweak (Options > Tweaks, GameplaySettings::pending_retreat_button) and the multiplayer room rule (the
// lobby host's setting, GalacticLobbyOptions::pending_retreat). The original game's prompt offers Fight and Auto-Resolve only; the
// owner decided on 2026-12-08 that the project's Retreat is ON by default (a deliberate deviation from retail, DEV-43). The
// default is what a player who never touched the tweak gets and what a NEW multiplayer room opens with. A value that is merely
// MISSING stays off: a settings file's absent key keeps this default, but a saved game, an old setup payload and an old room text
// carry no such bit and read as off (the original's prompt), so what was played is never changed under the player.
inline constexpr bool pending_retreat_default_on = true;

} // namespace eawr::campaign
