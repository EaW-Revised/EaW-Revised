#pragma once

#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/sim/tactical/land_terrain.hpp"

#include <optional>

namespace eawr::presentation::live {

// MM-11: the HUD has inverted its square projection already. Padding is not
// ground. A known playable inset further restricts the sampled terrain.
[[nodiscard]] inline std::optional<ui::WorldPick> land_minimap_ground(
    const sim::tactical::LandTerrain& terrain, sim::math::Fixed x, sim::math::Fixed y) {
    if (!terrain.playable_centre(x, y).value_or(true)) return std::nullopt;
    const auto height = terrain.height_at(x, y);
    if (!height) return std::nullopt;
    // A radar point never promotes a blip, remembered object or world pick to a target.
    return ui::WorldPick{{x, y, *height}};
}

// Only a plain point move is supported by the land session. Do not silently
// reinterpret attack-move, guard or queue gestures as that move.
[[nodiscard]] constexpr bool land_minimap_move_allowed(ui::OrderMode mode, bool ctrl, bool alt) noexcept {
    return !ctrl && !alt && (mode == ui::OrderMode::none || mode == ui::OrderMode::move);
}

} // namespace eawr::presentation::live
