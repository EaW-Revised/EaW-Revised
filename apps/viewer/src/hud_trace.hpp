#pragma once

#include <array>
#include <cstddef>
#include <iterator>

namespace eawr::presentation::godot_backend::hud_trace {

// Main-thread parts of hud_ms in a space battle; the radar's own parts are minimap_prepare_ms and minimap_sync_ms.
// The clock is read only when --eawr-perf-trace is enabled.
enum Lap : std::size_t {
    battle_state,  // time panel, order and special buttons, notices, result
    picks,         // the pick list, built while the particle lane runs
    refresh,       // the pick list published, projected and matched with the selection
    card_model,    // the selection's cards and ability bar (model only)
    gestures,      // follow camera and scripted input
    hover,         // what the pointer is over
    world_draw,    // circles, bars, icons, reticles, pings
    cursor,        // placement preview and pointer shape
    roster,        // chat colours, research dock, player roster
    cards,         // order buttons, card, build and ability panels
    heroes,        // hero tray
    encyclopedia,  // hovered button or unit
    production,    // queue, credits, population, reinforcement pane
    count
};
inline constexpr const char* names[] = {
    "hud_battle_state_ms", "hud_picks_ms", "hud_refresh_ms", "hud_card_model_ms", "hud_gestures_ms",
    "hud_hover_ms", "hud_world_draw_ms", "hud_cursor_ms", "hud_roster_ms", "hud_cards_ms",
    "hud_heroes_ms", "hud_encyclopedia_ms", "hud_production_ms"
};
static_assert(std::size(names) == count);
using Laps = std::array<double, count>;

} // namespace eawr::presentation::godot_backend::hud_trace
