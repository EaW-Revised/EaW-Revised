#pragma once

#include "battlecam_shake.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace eawr::presentation::godot_backend {

// BCAM-26: the chase's second noise effect. Frequency 0.001 and seeded by the camera's WORLD POSITION (the noise is read at
// position x frequency, so a camera at the same place always gets the same offset and a moving camera drifts through the
// field), amplitudes 10R / R / 10R along the view's right / up / forward (the forward axis is the push in and out), R = the
// subject's box half-extent length, no easing. The debug build's noise is the same single-octave gradient noise the shake's
// three octaves are made of (the right axis is read at the scaled position, the up axis 100 further along the last coordinate,
// the third axis 203.14159 further again; no noise offset). The effect is not a camera move of its own: its offset is added to
// the shake's and the sum is applied once (BattlecamShake::apply_offset): the eye moves a tenth of it, the far aim point all of it.
struct BattlecamSpiral final {
    float frequency{0.001F};
    std::array<float, 3> amplitude_scale{10.0F, 1.0F, 10.0F}; // times R

    // Gradient noise of the scaled position; the second and third axes read the last coordinate 100 and 303.14159 further.
    [[nodiscard]] static float noise3(std::uint32_t channel, float x, float y, float z) noexcept {
        constexpr float second_axis_step = 100.0F, third_axis_step = 203.14159F;
        const float along = channel == 0 ? 0.0F : channel == 1 ? second_axis_step : second_axis_step + third_axis_step;
        return BattlecamShake::gradient_noise(x, y, z + along);
    }

    // (right, up, forward) offset for a camera at `position`.
    [[nodiscard]] std::array<float, 3> offset(const std::array<float, 3>& position, float radius) const noexcept {
        const float x = position[0] * frequency, y = position[1] * frequency, z = position[2] * frequency;
        std::array<float, 3> result{};
        for (std::uint32_t axis = 0; axis < 3; ++axis)
            result[axis] = amplitude_scale[axis] * radius * noise3(axis, x, y, z);
        return result;
    }

    // The offset as a world vector for the view from `eye` to `aim` (the eye is read before any effect moves it). A vertical or
    // degenerate view has no axes: no offset.
    [[nodiscard]] std::array<float, 3> world_offset(const std::array<float, 3>& eye, const std::array<float, 3>& aim, float radius) const noexcept {
        BattlecamShake::Basis basis{};
        if (!BattlecamShake::view_basis(eye, aim, basis)) return {};
        const auto move = offset(eye, radius);
        std::array<float, 3> result{};
        for (std::size_t i = 0; i < 3; ++i) result[i] = move[0] * basis.right[i] + move[1] * basis.up[i] + move[2] * basis.forward[i];
        return result;
    }

    // The spiral alone, composed as the debug build composes any camera effect.
    void apply(std::array<float, 3>& eye, std::array<float, 3>& aim, float radius) const noexcept {
        BattlecamShake::Basis basis{};
        if (!BattlecamShake::view_basis(eye, aim, basis)) return;
        BattlecamShake::apply_offset(eye, aim, world_offset(eye, aim, radius));
    }
};

// The ordinary shot's camera effects in one step (retail adds them into one offset): the handheld shake `shake_offset` (right, up)
// and the chase spiral, both read on the view as it is before any effect. Nothing active: the pose is untouched.
inline void apply_battlecam_effects(std::array<float, 3>& eye, std::array<float, 3>& aim,
                                    const std::optional<std::array<float, 2>>& shake_offset,
                                    const std::optional<BattlecamSpiral>& spiral, float radius) noexcept {
    if (!shake_offset && !spiral) return;
    BattlecamShake::Basis basis{};
    if (!BattlecamShake::view_basis(eye, aim, basis)) return;
    std::array<float, 3> total{};
    if (shake_offset) total = BattlecamShake::world_offset(eye, aim, *shake_offset);
    if (spiral) {
        const auto push = spiral->world_offset(eye, aim, radius);
        for (std::size_t i = 0; i < 3; ++i) total[i] += push[i];
    }
    BattlecamShake::apply_offset(eye, aim, total);
}
} // namespace eawr::presentation::godot_backend
