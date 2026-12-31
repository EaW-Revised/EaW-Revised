#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

// Which pieces of a level water plane a camera sees (docs/behaviour/land-water-draw.md).
namespace eawr::presentation::water_view {

// The layer that the mirror picture's camera sees, and no other camera does; a program knows that camera by CAMERA_VISIBLE_LAYERS.
inline constexpr std::uint32_t mirror_layer = 1U << 18U;

// A level rectangle: least x, least z, greatest x, greatest z.
using Rectangle = std::array<float, 4>;
using Place = std::array<float, 2>; // x, z
// A convex area on the plane, its corners in order around it. A rectangle cut by the six sides of a view has at most ten.
struct Area final {
    std::array<Place, 10> corners{};
    std::size_t count{};
    void add(const Place& corner) noexcept {
        if (count < corners.size()) corners[count++] = corner;
    }
    [[nodiscard]] std::span<const Place> around() const noexcept { return std::span(corners).first(count); }
};
// A camera: unit axes, the tangents of half its angles, and its near and far plane, both measured along `ahead`.
struct View final {
    std::array<float, 3> eye{}, right{}, up{}, ahead{};
    float tan_x{}, tan_y{}, near_plane{}, far_plane{};
};

// The part of the level rectangle at `height` that lies in the view, up to its far plane; also when the horizon is in the picture.
[[nodiscard]] inline Area seen_area(const View& view, const float height, const Rectangle& water) noexcept {
    Area area;
    area.add({water[0], water[1]});
    area.add({water[2], water[1]});
    area.add({water[2], water[3]});
    area.add({water[0], water[3]});
    const auto along = [&](const std::array<float, 3>& axis, const Place& place) {
        return axis[0] * (place[0] - view.eye[0]) + axis[1] * (height - view.eye[1]) + axis[2] * (place[1] - view.eye[2]);
    };
    // Keeps what is not below 0 of `inside`, which grows evenly over the plane.
    const auto cut = [&area](const auto& inside) {
        Area kept;
        for (std::size_t index = 0; index < area.count; ++index) {
            const Place &from = area.corners[index], &to = area.corners[(index + 1) % area.count];
            const float a = inside(from), b = inside(to);
            if (a >= 0.0F) kept.add(from);
            if ((a >= 0.0F) != (b >= 0.0F)) {
                const float part = a / (a - b);
                kept.add({from[0] + (to[0] - from[0]) * part, from[1] + (to[1] - from[1]) * part});
            }
        }
        area = kept;
    };
    cut([&](const Place& place) { return along(view.ahead, place) - view.near_plane; });
    cut([&](const Place& place) { return view.far_plane - along(view.ahead, place); });
    for (const float side : {-1.0F, 1.0F}) {
        cut([&](const Place& place) { return view.tan_x * along(view.ahead, place) - side * along(view.right, place); });
        cut([&](const Place& place) { return view.tan_y * along(view.ahead, place) - side * along(view.up, place); });
    }
    return area;
}

// Whether the convex area and the rectangle share a place; touching counts.
[[nodiscard]] inline bool overlaps(const Area& seen, const Rectangle& piece) noexcept {
    if (seen.count == 0) return false;
    Area corners;
    corners.add({piece[0], piece[1]});
    corners.add({piece[2], piece[1]});
    corners.add({piece[2], piece[3]});
    corners.add({piece[0], piece[3]});
    const auto apart = [&](const float x, const float z) {
        const auto range = [&](const Area& shape) {
            std::array<float, 2> result{shape.corners[0][0] * x + shape.corners[0][1] * z, shape.corners[0][0] * x + shape.corners[0][1] * z};
            for (const Place& corner : shape.around()) {
                const float at = corner[0] * x + corner[1] * z;
                result = {std::min(result[0], at), std::max(result[1], at)};
            }
            return result;
        };
        const auto a = range(seen), b = range(corners);
        return a[1] < b[0] || b[1] < a[0];
    };
    if (apart(1.0F, 0.0F) || apart(0.0F, 1.0F)) return false;
    for (std::size_t index = 0; index < seen.count; ++index) {
        const Place &from = seen.corners[index], &to = seen.corners[(index + 1) % seen.count];
        if (apart(to[1] - from[1], from[0] - to[0])) return false;
    }
    return true;
}

[[nodiscard]] inline bool any_seen(const Area& seen, const std::span<const Rectangle> pieces) noexcept {
    return std::any_of(pieces.begin(), pieces.end(), [&seen](const Rectangle& piece) { return overlaps(seen, piece); });
}

} // namespace eawr::presentation::water_view
