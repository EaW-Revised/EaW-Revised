#pragma once

// WGUI-177: one rule that fits a centred galaxy window to the planets drawn in it, shared by the galaxy radar and
// the campaign preview (WGP-73). Positions are the authored `Galactic_Position`; X and Y are fitted separately.

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

namespace eawr::presentation::ui {

// Half-widths of a window centred on the galaxy's origin.
struct GalaxyExtents final {
    float x{};
    float y{};
};

// `base` grows on an axis where a finite position lies outside it; the grown axis gets a 5 % margin. An axis that
// holds every position keeps the base half-width.
template <class Range, class Position>
[[nodiscard]] GalaxyExtents fit_galaxy_extents(const GalaxyExtents base, const Range& items, Position&& position) {
    GalaxyExtents result = base;
    for (const auto& item : items) {
        const std::pair<float, float> at = position(item);
        if (!std::isfinite(at.first) || !std::isfinite(at.second)) continue;
        result.x = std::max(result.x, std::abs(at.first));
        result.y = std::max(result.y, std::abs(at.second));
    }
    if (result.x > base.x) result.x /= 0.95F;
    if (result.y > base.y) result.y /= 0.95F;
    return result;
}

// WGP-73: the preview's window before fitting.
inline constexpr GalaxyExtents campaign_preview_extents{220.0F, 260.0F};

// The point of `position` inside a window of `extents`, 0..1 from the left and from the top (the galaxy's Y runs up).
[[nodiscard]] inline std::pair<float, float> galaxy_window_point(const GalaxyExtents extents,
                                                                 const std::pair<float, float> position) {
    const float x = (position.first + extents.x) / (2.0F * extents.x);
    const float y = (position.second + extents.y) / (2.0F * extents.y);
    return {std::clamp(x, 0.0F, 1.0F), 1.0F - std::clamp(y, 0.0F, 1.0F)};
}

} // namespace eawr::presentation::ui
