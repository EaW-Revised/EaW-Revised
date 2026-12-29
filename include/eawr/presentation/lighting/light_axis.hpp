#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

// A bone that the file turns towards the light about its own upright axis (docs/behaviour/vegetation-effects.md T-10): the flat
// shadow meshes of trees hang on such bones.
namespace eawr::presentation::lighting {

// The three columns of a bone's basis, render basis: right, up and back.
using BoneAxes = std::array<std::array<float, 3>, 3>;

[[nodiscard]] inline std::array<float, 3> axis_cross(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
[[nodiscard]] inline float axis_dot(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
[[nodiscard]] inline float axis_length(const std::array<float, 3>& a) noexcept { return std::hypot(a[0], a[1], a[2]); }

// False for a bone that a pose flattened or collapsed: nothing can be turned then.
[[nodiscard]] inline bool axes_usable(const BoneAxes& bone) noexcept {
    const float whole = axis_length(bone[0]) * axis_length(bone[1]) * axis_length(bone[2]);
    const float room = std::abs(axis_dot(bone[0], axis_cross(bone[1], bone[2])));
    return std::isfinite(whole) && whole > 1e-18F && room > 1e-5F * whole;
}

// Where the bone's axes go: up keeps its direction, back points to the light as far as that allows, and all three get the length
// of up, as in the original. Empty for axes that are not usable and for a light that stands along up or gives no direction.
[[nodiscard]] inline std::optional<BoneAxes> axes_to_light(const BoneAxes& bone, const std::array<float, 3>& toward_light) noexcept {
    const float whole = axis_length(toward_light);
    if (!axes_usable(bone) || !std::isfinite(whole) || !(whole > 0.0F)) return std::nullopt;
    const float length = axis_length(bone[1]);
    std::array<float, 3> up{}, back{};
    for (std::size_t i = 0; i < 3; ++i) up[i] = bone[1][i] / length;
    const float rise = axis_dot(toward_light, up);
    for (std::size_t i = 0; i < 3; ++i) back[i] = toward_light[i] - rise * up[i];
    const float level = axis_length(back);
    if (!(level > 1e-4F * whole)) return std::nullopt;
    for (std::size_t i = 0; i < 3; ++i) back[i] = back[i] / level * length;
    BoneAxes result{axis_cross(up, back), {}, back};
    for (std::size_t i = 0; i < 3; ++i) result[1][i] = up[i] * length;
    return result;
}

// The matrix after the bone's own that takes its axes there: bone * turn = axes_to_light.
[[nodiscard]] inline std::optional<BoneAxes> turn_to_light(const BoneAxes& bone, const std::array<float, 3>& toward_light) noexcept {
    const auto wanted = axes_to_light(bone, toward_light);
    if (!wanted) return std::nullopt;
    const std::array<std::array<float, 3>, 3> rows{axis_cross(bone[1], bone[2]), axis_cross(bone[2], bone[0]), axis_cross(bone[0], bone[1])};
    const float room = axis_dot(bone[0], rows[0]);
    BoneAxes turn{};
    for (std::size_t column = 0; column < 3; ++column)
        for (std::size_t row = 0; row < 3; ++row) turn[column][row] = axis_dot(rows[row], (*wanted)[column]) / room;
    return turn;
}

} // namespace eawr::presentation::lighting
