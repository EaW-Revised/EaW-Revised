#pragma once

// The galactic story host's side of EawrTray (docs/ui/tray-lua-api.md; a project addition, not retail Lua). The two
// functions are write-only: they stage presentation output for the player's screen, which is never saved, hashed or
// replayed, and nothing reads it back, so no script can behave differently between peers.

#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/sim/galactic/story_goals.hpp"

#include <span>
#include <string_view>
#include <vector>

namespace eawr::campaign {

// The staged form of a tray request: the request name, the player's id, then the request's parameters (all text).
inline constexpr std::string_view verb_story_tray = "galactic.story_tray";

// Replaces the do-nothing EawrTray functions of a story scheduler with the real ones. Nothing happens for a content
// that does not name EawrTray.
void register_story_tray_bindings(script::authoritative::ScriptScheduler&, const GalacticStoryPlayers&);

// Appends the tray requests among one story service's presentation output, in order, for the player each one names.
void publish_story_tray_requests(std::span<const script::authoritative::ScriptCommand> presentation,
    std::vector<sim::galactic::story::PresentationEvent>& out);

} // namespace eawr::campaign
