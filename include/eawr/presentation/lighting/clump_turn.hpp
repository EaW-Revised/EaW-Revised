#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/lighting/wind.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

// Where the cards of a grass object can be (docs/behaviour/vegetation-effects.md G-10). Everything that asks whether such an object
// is in the picture uses these functions: the land map, the box and the margin the engine gets, the view check and the texture stream.
namespace eawr::presentation::lighting::clump_turn {

// An affine transform, column-major: axes in 0..2, 4..6 and 8..10, the origin in 12..14.
using Place = std::array<float, 16>;
inline constexpr Place unmoved{1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F};

struct Box final {
    std::array<float, 3> low{std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity()};
    std::array<float, 3> high{-std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()};
    void hold(const std::array<float, 3>& point) noexcept {
        for (std::size_t axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], point[axis]);
            high[axis] = std::max(high[axis], point[axis]);
        }
    }
    [[nodiscard]] bool empty() const noexcept { return !(low[0] <= high[0]); }
};

// A corner turns about the vertical axis of its mesh through the stored middle of its clump (G-03), so it stays on a circle about
// that point, wherever the point lies. The circle through `place`, which takes the mesh to the space of the box, has exactly these ends.
inline void hold_turn(Box& box, const Place& place, const assets::Vec3f& corner, const std::array<float, 2>& middle) noexcept {
    const float arm = std::hypot(corner.x - middle[0], corner.y - middle[1]);
    std::array<float, 3> low{}, high{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const float centre = place[axis] * middle[0] + place[4 + axis] * middle[1] + place[8 + axis] * corner.z + place[12 + axis];
        const float reach = arm * std::hypot(place[axis], place[4 + axis]);
        low[axis] = centre - reach;
        high[axis] = centre + reach;
        if (!std::isfinite(low[axis]) || !std::isfinite(high[axis])) return; // a broken file: such a card is drawn nowhere
    }
    box.hold(low);
    box.hold(high);
}

// The farthest the wind moves a corner, in the world and along the ground (G-05). `tip` is the largest |1 - v| of the mesh. The
// effect does not limit the speed, and a file may give any BendScale.
[[nodiscard]] inline float wind_push(const float bend_scale, const float wind_speed, const float tip) noexcept {
    if (!(wind_speed > 0.0F)) return 0.0F;
    const float speed = bend_scale * wind_speed / wind::grass_fast_wind_speed;
    const float least = wind::grass_bend_bias * speed;
    const float most = least + wind::grass_bend_min + (wind::grass_bend_max - wind::grass_bend_min) * speed;
    return tip * std::max(std::abs(least), std::abs(most));
}

// The box after `place`, which takes its space to the world. The wind comes after that: it widens low and high by wind_push.
[[nodiscard]] inline Box carried(const Box& box, const Place& place) noexcept {
    Box result;
    if (box.empty()) return result;
    for (int corner = 0; corner < 8; ++corner) {
        const std::array<float, 3> at{(corner & 1) ? box.high[0] : box.low[0], (corner & 2) ? box.high[1] : box.low[1],
            (corner & 4) ? box.high[2] : box.low[2]};
        std::array<float, 3> point{};
        for (std::size_t axis = 0; axis < 3; ++axis)
            point[axis] = place[axis] * at[0] + place[4 + axis] * at[1] + place[8 + axis] * at[2] + place[12 + axis];
        result.hold(point);
    }
    return result;
}

// The engine wants the room before the transform. So much along each axis of a box is at least `push` in the world after `place`:
// the push divided by the scale of that axis, and correct for a leaning transform too. A thin object gets much room along its thin
// axis only, so its box stays sensible in the world. An object that is quite flat has no such room: the answer is infinite, and it
// must not be left out at all.
[[nodiscard]] inline std::array<float, 3> room_before(const Place& place, const float push) noexcept {
    if (!(push > 0.0F)) return {};
    constexpr float endless = std::numeric_limits<float>::infinity();
    const auto cross = [&place](const std::size_t left, const std::size_t right) {
        return std::array{place[left + 1] * place[right + 2] - place[left + 2] * place[right + 1],
            place[left + 2] * place[right] - place[left] * place[right + 2], place[left] * place[right + 1] - place[left + 1] * place[right]};
    };
    const std::array rows{cross(4, 8), cross(8, 0), cross(0, 4)}; // of the inverse, times the determinant
    const float determinant = std::abs(place[0] * rows[0][0] + place[1] * rows[0][1] + place[2] * rows[0][2]);
    if (!(determinant > 0.0F)) return {endless, endless, endless};
    std::array<float, 3> room{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        room[axis] = push * (std::hypot(rows[axis][0], rows[axis][1], rows[axis][2]) / determinant);
        if (!std::isfinite(room[axis])) return {endless, endless, endless};
    }
    return room;
}

} // namespace eawr::presentation::lighting::clump_turn
