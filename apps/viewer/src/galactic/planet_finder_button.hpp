#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <utility>

namespace eawr::viewer::galactic {

// PS-11: the minimap's planet finder button. Project presentation values (DEV-25), no retail counterpart.
struct FinderRect {
    float x{}, y{}, width{}, height{};
    friend bool operator==(const FinderRect&, const FinderRect&) = default;
    // Touching edges do not count.
    [[nodiscard]] bool overlaps(const FinderRect& other) const {
        return x < other.x + other.width && other.x < x + width && y < other.y + other.height && other.y < y + height;
    }
};

// The button takes the zoom icon's size and sits beside it. Without an authored offset the first free place wins: the
// horizontal neighbour toward the radar's centre, then the vertical one toward it, then the two outward neighbours, then
// the diagonal. `obstacles` are the command bar's own controls; `bounds` is the bar's size. With no free place the first
// candidate stays. `offset` is the layout's Button_Offset, in zoom-icon sizes from the zoom icon's top left. A command bar
// without a zoom icon gets the radar's lower left corner.
[[nodiscard]] inline FinderRect planet_finder_button_rect(const FinderRect& radar, const std::optional<FinderRect>& zoom,
    const std::optional<std::pair<float, float>>& offset, std::span<const FinderRect> obstacles,
    const float bounds_width, const float bounds_height) {
    const float fallback = radar.width * 0.11F;
    const FinderRect anchor = zoom ? *zoom : FinderRect{radar.x, radar.y + radar.height - fallback, fallback, fallback};
    if (offset) return {anchor.x + offset->first * anchor.width, anchor.y + offset->second * anchor.height, anchor.width, anchor.height};
    if (!zoom) return anchor;
    const float gap = anchor.width / 14.0F;
    const float h = anchor.x + anchor.width * 0.5F <= radar.x + radar.width * 0.5F ? 1.0F : -1.0F;
    const float v = anchor.y + anchor.height * 0.5F <= radar.y + radar.height * 0.5F ? 1.0F : -1.0F;
    const std::array<std::pair<float, float>, 5> steps{{{h, 0.0F}, {0.0F, v}, {-h, 0.0F}, {0.0F, -v}, {h, v}}};
    std::optional<FinderRect> first;
    for (const auto& [dx, dy] : steps) {
        const FinderRect candidate{anchor.x + dx * (anchor.width + gap), anchor.y + dy * (anchor.height + gap),
            anchor.width, anchor.height};
        if (!first) first = candidate;
        if (candidate.x < 0.0F || candidate.y < 0.0F || candidate.x + candidate.width > bounds_width
            || candidate.y + candidate.height > bounds_height) continue;
        if (std::none_of(obstacles.begin(), obstacles.end(), [&](const auto& row) { return row.overlaps(candidate); }))
            return candidate;
    }
    return *first;
}

} // namespace eawr::viewer::galactic
