#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace eawr::presentation::godot_backend {

// BCAM-25: the shared handheld noise effect. Retail defaults (the effect constructor): frequency 10 (noise travel of frequency/1000
// per logical frame), 20 left/right and 20 up/down, ease-in 0, ease-out 0.1 (fractions of the effect's length). The effect moves
// the camera by camera_share (1/10) of the offset and a far aim point (1000 units along the view) by all of it. Per-shot choices live in the shot table
// (battlecam_shots.hpp); the noise is the debug build's own fixed 3-octave noise (no seed; the seed argument is kept for the callers and unused).
struct BattlecamShake final {
    float frequency{10.0F};
    float amplitude_right{20.0F}, amplitude_up{20.0F};
    float ease_in{0.0F}, ease_out{0.1F};
    float length_scale{1.0F}; // the effect lasts length_scale x the shot (hardpoint, frigate: 2)
    static constexpr float camera_share = 0.1F;
    static constexpr float logical_rate = 30.0F;

    // The offset (right, up) in world units at `elapsed` seconds into a shot of `shot_duration` seconds.
    [[nodiscard]] std::array<float, 2> offset([[maybe_unused]] std::uint32_t seed, float elapsed, float shot_duration) const noexcept {
        const float length = shot_duration * length_scale;
        if (!(length > 0.0F)) return {};
        const float t = std::clamp(elapsed / length, 0.0F, 1.0F);
        float envelope = 1.0F;
        if (ease_in > 0.0F) envelope = std::min(envelope, t / ease_in);
        if (ease_out > 0.0F) envelope = std::min(envelope, (1.0F - t) / ease_out);
        envelope = std::clamp(envelope, 0.0F, 1.0F);
        const float travel = elapsed * logical_rate * frequency * 0.001F;
        return {amplitude_right * envelope * fractal_noise(travel, 0.0F, 0.0F), amplitude_up * envelope * fractal_noise(travel, 0.0F, 100.0F)};
    }

    // BCAM-25 noise: the debug build's camera shake samples a 3-octave gradient (Perlin) noise. Each octave takes the sample position
    // scaled again by its weight (1, 1.9, 1.9^2: the position is scaled cumulatively, so the octave frequencies are 1, 1.9 and 6.859)
    // and adds its value divided by that weight; the gradient noise uses a fixed 256-entry permutation (read twice), 16 gradient
    // directions and a cubic smoothstep between lattice points. The table is the published reference permutation of gradient noise;
    // the debug build's table was compared entry by entry and is identical. The effect has no seed: its noise offset is 0, so the right
    // axis samples (x, 0, 0) and the up axis (x, 0, 100) with x = frames * frequency / 1000; the right axis starts at 0, the up axis near
    // 0 (about -0.54 units: the cumulative octave scaling of z = 100 leaves the lattice, as in the debug build).
    [[nodiscard]] static float gradient_noise(float x, float y, float z) noexcept {
        static constexpr std::array<std::uint8_t, 256> permutation{
            151, 160, 137, 91, 90, 15, 131, 13, 201, 95, 96, 53, 194, 233, 7, 225,
            140, 36, 103, 30, 69, 142, 8, 99, 37, 240, 21, 10, 23, 190, 6, 148,
            247, 120, 234, 75, 0, 26, 197, 62, 94, 252, 219, 203, 117, 35, 11, 32,
            57, 177, 33, 88, 237, 149, 56, 87, 174, 20, 125, 136, 171, 168, 68, 175,
            74, 165, 71, 134, 139, 48, 27, 166, 77, 146, 158, 231, 83, 111, 229, 122,
            60, 211, 133, 230, 220, 105, 92, 41, 55, 46, 245, 40, 244, 102, 143, 54,
            65, 25, 63, 161, 1, 216, 80, 73, 209, 76, 132, 187, 208, 89, 18, 169,
            200, 196, 135, 130, 116, 188, 159, 86, 164, 100, 109, 198, 173, 186, 3, 64,
            52, 217, 226, 250, 124, 123, 5, 202, 38, 147, 118, 126, 255, 82, 85, 212,
            207, 206, 59, 227, 47, 16, 58, 17, 182, 189, 28, 42, 223, 183, 170, 213,
            119, 248, 152, 2, 44, 154, 163, 70, 221, 153, 101, 155, 167, 43, 172, 9,
            129, 22, 39, 253, 19, 98, 108, 110, 79, 113, 224, 232, 178, 185, 112, 104,
            218, 246, 97, 228, 251, 34, 242, 193, 238, 210, 144, 12, 191, 179, 162, 241,
            81, 51, 145, 235, 249, 14, 239, 107, 49, 192, 214, 31, 181, 199, 106, 157,
            184, 84, 204, 176, 115, 121, 50, 45, 127, 4, 150, 254, 138, 236, 205, 93,
            222, 114, 67, 29, 24, 72, 243, 141, 128, 195, 78, 66, 215, 61, 156, 180};
        const auto perm = [](int i) { return static_cast<int>(permutation[static_cast<std::size_t>(i) & 255U]); };
        const auto step = [](float t) { return t * t * (3.0F - t * 2.0F); };
        const auto lerp = [](float from, float to, float t) { return from + (to - from) * t; };
        const auto gradient = [](int hash, float gx, float gy, float gz) {
            const int h = hash & 15;
            const float a = h < 8 ? gx : gy;
            const float b = h < 4 ? gy : (h == 12 || h == 14 ? gx : gz);
            return ((hash & 1) == 0 ? a : -a) + ((hash & 2) == 0 ? b : -b);
        };
        const float floor_x = std::floor(x), floor_y = std::floor(y), floor_z = std::floor(z);
        const int cx = static_cast<int>(floor_x) & 255, cy = static_cast<int>(floor_y) & 255, cz = static_cast<int>(floor_z) & 255;
        const float fx = x - floor_x, fy = y - floor_y, fz = z - floor_z;
        const float u = step(fx), v = step(fy), w = step(fz);
        const int a0 = perm(perm(cx) + cy), a1 = perm(perm(cx) + cy + 1), b0 = perm(perm(cx + 1) + cy), b1 = perm(perm(cx + 1) + cy + 1);
        const float back = lerp(lerp(gradient(perm(a0 + cz), fx, fy, fz), gradient(perm(b0 + cz), fx - 1.0F, fy, fz), u),
                                lerp(gradient(perm(a1 + cz), fx, fy - 1.0F, fz), gradient(perm(b1 + cz), fx - 1.0F, fy - 1.0F, fz), u), v);
        const float front = lerp(lerp(gradient(perm(a0 + cz + 1), fx, fy, fz - 1.0F), gradient(perm(b0 + cz + 1), fx - 1.0F, fy, fz - 1.0F), u),
                                 lerp(gradient(perm(a1 + cz + 1), fx, fy - 1.0F, fz - 1.0F), gradient(perm(b1 + cz + 1), fx - 1.0F, fy - 1.0F, fz - 1.0F), u), v);
        return lerp(back, front, w);
    }
    [[nodiscard]] static float fractal_noise(float x, float y, float z) noexcept {
        float sum = 0.0F, weight = 1.0F;
        for (int octave = 0; octave < 3; ++octave) {
            x *= weight; y *= weight; z *= weight;
            sum += gradient_noise(x, y, z) / weight;
            weight *= 1.9F;
        }
        return sum;
    }

    // The view's right, up and forward unit axes (source space, z up); false for a vertical or degenerate view.
    struct Basis final { std::array<float, 3> right, up, forward; };
    [[nodiscard]] static bool view_basis(const std::array<float, 3>& eye, const std::array<float, 3>& aim, Basis& basis) noexcept {
        const std::array<float, 3> forward{aim[0] - eye[0], aim[1] - eye[1], aim[2] - eye[2]};
        const float horizontal = std::hypot(forward[0], forward[1]);
        const float length = std::hypot(horizontal, forward[2]);
        if (!(horizontal > 1.0e-6F) || !(length > 1.0e-6F)) return false;
        basis.right = {forward[1] / horizontal, -forward[0] / horizontal, 0.0F};
        basis.up = {-forward[0] * forward[2] / (horizontal * length), -forward[1] * forward[2] / (horizontal * length),
                    horizontal / length};
        basis.forward = {forward[0] / length, forward[1] / length, forward[2] / length};
        return true;
    }

    // Retail aims the view at a point `far_aim_distance` along the view direction, then shifts it by the whole offset along the
    // view's right and up, and the eye by camera_share of it (debug-build camera transform). The view therefore turns by about
    // offset / far_aim_distance for every subject, whatever its size or distance; the aim point itself (the tracked craft) is no
    // longer displaced by the offset. A vertical or degenerate view is left alone.
    static constexpr float far_aim_distance = 1000.0F;
    static void apply(std::array<float, 3>& eye, std::array<float, 3>& aim, const std::array<float, 2>& shake) noexcept {
        Basis basis{};
        if (!view_basis(eye, aim, basis)) return;
        apply_offset(eye, aim, world_offset(eye, aim, shake));
    }

    // The shake's offset as a world vector: `shake` (right, up) along the view's right and up axes. A vertical or degenerate
    // view has no basis: no offset.
    [[nodiscard]] static std::array<float, 3> world_offset(const std::array<float, 3>& eye, const std::array<float, 3>& aim,
                                                           const std::array<float, 2>& shake) noexcept {
        Basis basis{};
        if (!view_basis(eye, aim, basis)) return {};
        return {shake[0] * basis.right[0] + shake[1] * basis.up[0], shake[0] * basis.right[1] + shake[1] * basis.up[1],
                shake[0] * basis.right[2] + shake[1] * basis.up[2]};
    }

    // The retail composition of ALL active camera effects (debug build camera transform, BCAM-25/BCAM-26): every effect's offset is
    // added into one world vector; the eye then moves by camera_share of the sum and the view is aimed at a point
    // far_aim_distance along the view, moved by all of it. The chase spiral goes through this too (its 10R push moves the eye by
    // R, not 10R). A degenerate view is left alone.
    static void apply_offset(std::array<float, 3>& eye, std::array<float, 3>& aim, const std::array<float, 3>& offset) noexcept {
        const std::array<float, 3> forward{aim[0] - eye[0], aim[1] - eye[1], aim[2] - eye[2]};
        const float length = std::hypot(std::hypot(forward[0], forward[1]), forward[2]);
        if (!(length > 1.0e-6F)) return;
        for (std::size_t i = 0; i < 3; ++i) {
            aim[i] = eye[i] + far_aim_distance * forward[i] / length + offset[i];
            eye[i] += camera_share * offset[i];
        }
    }
};
} // namespace eawr::presentation::godot_backend
