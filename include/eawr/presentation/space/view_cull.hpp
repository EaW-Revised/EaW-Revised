#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace eawr::presentation::space {

// The radius a sphere needs after a placement with these three columns. A part that hangs turned on a stretched object reaches
// further along a diagonal than along any one column, so this bounds the largest stretch in every direction. It is exact, the
// longest column, when the columns stand square to each other.
[[nodiscard]] inline float stretched_radius(const float radius, const std::array<float, 3>& x, const std::array<float, 3>& y,
    const std::array<float, 3>& z) noexcept {
    const auto along = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        return std::fabs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]);
    };
    const float xy = along(x, y), xz = along(x, z), yz = along(y, z);
    return radius * std::sqrt(std::max({along(x, x) + xy + xz, along(y, y) + xy + yz, along(z, z) + xz + yz}));
}

// Whether a drawn ship can reach the screen, in the render basis: a sphere at `centre`, swept by
// `sweep` for the shadow it casts. Conservative: false only when both ends of the capsule lie outside
// the same plane of the camera's widened frustum (near at the eye, no far plane).
class ViewCull final {
public:
    // The frustum is widened by this factor each way.
    static constexpr float widen = 1.15F;

    // `half_tan_y` is the tangent of half the vertical field of view, `aspect` width over height.
    ViewCull(const std::array<float, 3>& eye, const std::array<float, 3>& target,
        const std::array<float, 3>& up_hint, const float half_tan_y, const float aspect) noexcept
        : eye_(eye), tan_x_(half_tan_y * aspect * widen), tan_y_(half_tan_y * widen),
          side_x_(std::sqrt(1.0F + tan_x_ * tan_x_)), side_y_(std::sqrt(1.0F + tan_y_ * tan_y_)) {
        forward_ = normal({target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]});
        right_ = normal(cross(forward_, up_hint));
        up_ = cross(right_, forward_);
    }

    [[nodiscard]] bool visible(const std::array<float, 3>& centre, const float radius,
        const std::array<float, 3>& sweep) const noexcept {
        const std::array<float, 3> a{centre[0] - eye_[0], centre[1] - eye_[1], centre[2] - eye_[2]};
        const std::array<float, 3> b{a[0] + sweep[0], a[1] + sweep[1], a[2] + sweep[2]};
        const float depth_a = dot(a, forward_), depth_b = dot(b, forward_);
        if (depth_a < -radius && depth_b < -radius) return false;
        const auto outside = [&](const std::array<float, 3>& axis, const float tan, const float side) {
            const float x_a = dot(a, axis), x_b = dot(b, axis);
            const float reach_a = depth_a * tan + radius * side, reach_b = depth_b * tan + radius * side;
            return (x_a > reach_a && x_b > reach_b) || (-x_a > reach_a && -x_b > reach_b);
        };
        return !outside(right_, tan_x_, side_x_) && !outside(up_, tan_y_, side_y_);
    }

private:
    [[nodiscard]] static float dot(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    }
    [[nodiscard]] static std::array<float, 3> cross(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
        return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    }
    [[nodiscard]] static std::array<float, 3> normal(std::array<float, 3> v) noexcept {
        const float length = std::sqrt(dot(v, v));
        if (length > 0.0F) for (float& component : v) component /= length;
        return v;
    }
    std::array<float, 3> eye_{}, forward_{}, right_{}, up_{};
    float tan_x_{}, tan_y_{}, side_x_{}, side_y_{};
};

} // namespace eawr::presentation::space
