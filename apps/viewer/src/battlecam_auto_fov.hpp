#pragma once

#include "battlecam_tec.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

namespace eawr::presentation::godot_backend {

// BCAM-30: the hardpoint shot's automatic field of view. Retail draws a mode 0, 1 or 2 per shot. Mode 0 leaves the field of view
// alone. Mode 1 waits until half the shot (in frames) has passed, mode 2 until five frames before that. At that frame, and only
// when more than 35 frames of the shot remain, it measures how large the target's model box is from the camera
// (2 x atan(box half-extent length / distance)) and, when that differs from the current field of view by more than 10 degrees,
// inserts eased keys towards it (clamped to 25..55): mode 1 goes there in 6 frames, mode 2 goes three quarters of the way in 6
// frames and the rest of the way between frames 21 and 27 (counted from one frame after the trigger). It decides once.
// Values are the game's field-of-view degrees (what the camera setting and .tec files carry); the caller converts to vertical.
struct BattlecamAutoFov final {
    static constexpr std::uint32_t modes = 3U;
    static constexpr float min_degrees = 25.0F, max_degrees = 55.0F, threshold_degrees = 10.0F;
    static constexpr float min_remaining_frames = 35.0F;
    static constexpr float fallback_degrees = 55.0F; // BCAM-14: the game field of view when the camera cannot be read

    // The game's field of view (4:3 vertical half-angle = 3/4 of the horizontal tangent) from a drawn vertical one.
    [[nodiscard]] static float game_degrees_from_vertical(float vertical) noexcept {
        if (!(vertical > 0.0F) || !(vertical < 180.0F)) return fallback_degrees;
        return 2.0F * std::atan(std::tan(vertical * 0.5F * 3.14159265358979323846F / 180.0F) / 0.75F) * 180.0F / 3.14159265358979323846F;
    }

    std::uint32_t mode{};
    float trigger_frame{};
    std::vector<TecValueKey> keys; // empty until it has fired
    bool decided{};

    // `frames` = the shot length in logical frames; `draw` any value from the presentation random stream.
    [[nodiscard]] static BattlecamAutoFov make(std::uint32_t draw, float frames) {
        BattlecamAutoFov result;
        result.mode = draw % modes;
        if (result.mode == 1U) result.trigger_frame = std::floor(frames / 2.0F);
        if (result.mode == 2U) result.trigger_frame = std::floor(frames / 2.0F) - 5.0F;
        return result;
    }

    // The measured field of view (degrees) of a target box of `extent_length` seen from `distance`.
    [[nodiscard]] static float measured_degrees(float extent_length, float distance) noexcept {
        if (!(distance > 0.0F)) return max_degrees;
        return std::atan(extent_length / distance) * 57.295776F * 2.0F;
    }

    // Called once per rendered frame with the shot clock (frames), the shot length (frames), the current game field of view and the
    // measured one. Returns the field of view to use (game degrees), or nothing to leave the camera's own.
    [[nodiscard]] std::optional<float> evaluate(float frame, float frames, float base_degrees, float extent_length, float distance) {
        const float now = std::floor(frame);
        if (!decided && mode != 0U && trigger_frame > 0.0F && trigger_frame < now && frames - now > min_remaining_frames) {
            decided = true;
            const float wanted = measured_degrees(extent_length, distance);
            if (std::abs(base_degrees - wanted) > threshold_degrees) {
                const float target = std::clamp(wanted, min_degrees, max_degrees);
                const auto key = [&](float offset, float value) {
                    keys.push_back({static_cast<std::uint32_t>(now + offset), 1U, value, 0.1F, 0.1F});
                };
                key(1.0F, base_degrees);
                if (mode == 1U) {
                    key(7.0F, target);
                } else {
                    const float nearer = base_degrees + (target - base_degrees) * 0.75F;
                    key(7.0F, nearer);
                    key(22.0F, nearer);
                    key(28.0F, target);
                }
            }
        }
        if (keys.size() < 2U) return std::nullopt;
        return tec_fov(keys, frame);
    }
};
} // namespace eawr::presentation::godot_backend
