#pragma once

namespace eawr::presentation::ui {

// Whether a live battle tints its models with the players' colours (#3076, MAT-11, #8554). FoC colorizes models for the skirmish
// game mode only: a campaign battle (`borrowed_battle`) and the main-menu attract battle (no human seat, no lobby) run without it,
// so their ships keep the normal look: the faction's colour-off colour, never the coloured faction `Color`.
[[nodiscard]] constexpr bool battle_colorization_enabled(const bool borrowed_battle, const bool attract) noexcept {
    return !borrowed_battle && !attract;
}

} // namespace eawr::presentation::ui
