#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

// DEV-64: which objects cast. The original asks an object for its shadow only when it reaches into a box around the ground in view that
// goes on for a fixed distance towards the light. Everything here is in the render basis (y up).
namespace eawr::presentation::lighting::caster_reach {

using Point = std::array<double, 3>;

// The fixed distance. The original keeps it in the program; no data file or effect sets it.
inline constexpr double default_distance = 200.0;
// Project policy: the limit follows a view that draws back only after this many units, so that a camera that trembles or drifts to
// and fro switches no shadow on and off. A caster never goes earlier than in the original.
inline constexpr double slack = 10.0;

struct Ground final {
    std::array<float, 3> low{}, high{};
    friend bool operator==(const Ground&, const Ground&) = default;
};
struct Reach final {
    Ground ground;
    double distance{default_distance};
    friend bool operator==(const Reach&, const Reach&) = default;
};
struct View final {
    std::array<float, 3> eye{}, target{}, up{0.0F, 1.0F, 0.0F};
    double half_tan_y{}, aspect{1.0}, nearest{1.0}, farthest{1.0}; // the tangent of half the vertical angle; depths of the picture
};

[[nodiscard]] inline double along(const Point& a, const Point& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
[[nodiscard]] inline Point unit(const Point& a) noexcept {
    const double length = std::sqrt(along(a, a));
    return length > 0.0 ? Point{a[0] / length, a[1] / length, a[2] / length} : Point{};
}
[[nodiscard]] inline Point across(const Point& a, const Point& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
[[nodiscard]] inline Point wide(const std::array<float, 3>& a) noexcept {
    return {static_cast<double>(a[0]), static_cast<double>(a[1]), static_cast<double>(a[2])};
}

// How far towards the light the ground in view comes, measured along `toward_light` (length 1). The ground is taken as the original
// takes it: the level planes at the heights 0 and 150, at the lowest ground and at the lens, each as large as the map, as far as
// the picture shows them.
[[nodiscard]] inline double sunward_edge(const View& view, const Ground& ground, const Point& toward_light) noexcept {
    const Point eye = wide(view.eye), aim = wide(view.target);
    const Point forward = unit({aim[0] - eye[0], aim[1] - eye[1], aim[2] - eye[2]});
    const Point right = unit(across(forward, wide(view.up))), upward = across(right, forward);
    const double tan_y = view.half_tan_y, tan_x = view.half_tan_y * view.aspect;
    const Point lens{eye[0] + forward[0] * view.nearest, eye[1] + forward[1] * view.nearest, eye[2] + forward[2] * view.nearest};
    double edge = along(lens, toward_light);
    struct Side final { Point normal; double offset; }; // seen where normal . (point - eye) + offset >= 0
    const auto slope = [&forward](const double tangent, const Point& axis, const double sign) {
        return Point{forward[0] * tangent + axis[0] * sign, forward[1] * tangent + axis[1] * sign, forward[2] * tangent + axis[2] * sign};
    };
    const std::array<Side, 6> sides{{{forward, -view.nearest}, {{-forward[0], -forward[1], -forward[2]}, view.farthest},
        {slope(tan_x, right, 1.0), 0.0}, {slope(tan_x, right, -1.0), 0.0}, {slope(tan_y, upward, 1.0), 0.0}, {slope(tan_y, upward, -1.0), 0.0}}};
    for (const double height : {0.0, 150.0, static_cast<double>(ground.low[1]), lens[1]}) {
        const double x0 = ground.low[0], x1 = ground.high[0], z0 = ground.low[2], z1 = ground.high[2];
        std::array<Point, 12> corners{{{x0, height, z0}, {x1, height, z0}, {x1, height, z1}, {x0, height, z1}}};
        std::size_t count = 4;
        for (const Side& side : sides) {
            const auto inside = [&](const Point& point) {
                return along(side.normal, {point[0] - eye[0], point[1] - eye[1], point[2] - eye[2]}) + side.offset;
            };
            std::array<Point, 12> kept{};
            std::size_t size = 0;
            for (std::size_t index = 0; index < count; ++index) {
                const Point& a = corners[index];
                const Point& b = corners[(index + 1) % count];
                const double at_a = inside(a), at_b = inside(b);
                if (at_a >= 0.0 && size < kept.size()) kept[size++] = a;
                if ((at_a >= 0.0) != (at_b >= 0.0) && size < kept.size()) {
                    const double share = at_a / (at_a - at_b);
                    kept[size++] = {a[0] + (b[0] - a[0]) * share, a[1] + (b[1] - a[1]) * share, a[2] + (b[2] - a[2]) * share};
                }
            }
            corners = kept;
            count = size;
        }
        for (std::size_t index = 0; index < count; ++index) edge = std::max(edge, along(corners[index], toward_light));
    }
    return edge;
}

// The limit to use after `present`: it follows `wanted` at once when that grows, and with the slack when it shrinks.
[[nodiscard]] inline double held(const double present, const double wanted) noexcept { return std::clamp(present, wanted, wanted + slack); }

// Whether an object lies beyond the limit as a whole: its bounding sphere (centre, radius) does not reach back to it.
[[nodiscard]] inline bool beyond(const double limit, const Point& toward_light, const std::array<float, 4>& sphere) noexcept {
    return along({static_cast<double>(sphere[0]), static_cast<double>(sphere[1]), static_cast<double>(sphere[2])}, toward_light)
        - static_cast<double>(sphere[3]) > limit;
}

} // namespace eawr::presentation::lighting::caster_reach
