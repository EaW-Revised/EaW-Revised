#pragma once

#include "battlecam_shake.hpp"

#include <array>
#include <cmath>
#include <cstdint>

namespace eawr::presentation::godot_backend {

// BCAM-26: the chase's second noise effect. Frequency 0.001 and seeded by the camera's WORLD POSITION (the noise is read at
// position x frequency, so a camera at the same place always gets the same offset and a moving camera drifts through the
// field), amplitudes 10R / R / 10R along the view's right / up / forward (the forward axis is the push in and out), R = the
// subject's box half-extent length, no easing. Moves the camera only; the aim point stays.
struct BattlecamSpiral final {
    float frequency{0.001F};
    std::array<float, 3> amplitude_scale{10.0F, 1.0F, 10.0F}; // times R

    // Smooth 3D value noise in [-1, 1] of a lattice hash: deterministic, no stored state.
    [[nodiscard]] static float noise3(std::uint32_t channel, float x, float y, float z) noexcept {
        const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
        const auto lattice = [&](std::int64_t i, std::int64_t j, std::int64_t k) {
            std::uint32_t h = channel * 0x9E3779B9U ^ static_cast<std::uint32_t>(i) * 0x85EBCA6BU
                ^ static_cast<std::uint32_t>(j) * 0xC2B2AE35U ^ static_cast<std::uint32_t>(k) * 0x27D4EB2FU;
            h ^= h >> 16U; h *= 0x7FEB352DU; h ^= h >> 15U; h *= 0x846CA68BU; h ^= h >> 16U;
            return static_cast<float>(h >> 8U) / 8388607.5F - 1.0F;
        };
        const auto smooth = [](float t) { return t * t * (3.0F - 2.0F * t); };
        const float tx = smooth(x - fx), ty = smooth(y - fy), tz = smooth(z - fz);
        const auto i = static_cast<std::int64_t>(fx), j = static_cast<std::int64_t>(fy), k = static_cast<std::int64_t>(fz);
        float plane[2]{};
        for (std::int64_t dk = 0; dk < 2; ++dk) {
            const float a = lattice(i, j, k + dk) + (lattice(i + 1, j, k + dk) - lattice(i, j, k + dk)) * tx;
            const float b = lattice(i, j + 1, k + dk) + (lattice(i + 1, j + 1, k + dk) - lattice(i, j + 1, k + dk)) * tx;
            plane[dk] = a + (b - a) * ty;
        }
        return plane[0] + (plane[1] - plane[0]) * tz;
    }

    // (right, up, forward) offset for a camera at `position`.
    [[nodiscard]] std::array<float, 3> offset(const std::array<float, 3>& position, float radius) const noexcept {
        const float x = position[0] * frequency, y = position[1] * frequency, z = position[2] * frequency;
        std::array<float, 3> result{};
        for (std::uint32_t axis = 0; axis < 3; ++axis)
            result[axis] = amplitude_scale[axis] * radius * noise3(axis, x, y, z);
        return result;
    }

    // Moves `eye` (the position is read before the move). A degenerate view is left alone.
    void apply(std::array<float, 3>& eye, const std::array<float, 3>& aim, float radius) const noexcept {
        BattlecamShake::Basis basis{};
        if (!BattlecamShake::view_basis(eye, aim, basis)) return;
        const auto move = offset(eye, radius);
        for (std::size_t i = 0; i < 3; ++i) eye[i] += move[0] * basis.right[i] + move[1] * basis.up[i] + move[2] * basis.forward[i];
    }
};
} // namespace eawr::presentation::godot_backend
