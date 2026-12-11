#pragma once

#include <array>
#include <cmath>

namespace eawr::presentation::godot_backend {

// BCAM-24: per-shot camera lag. Retail (30 logical frames/s) sets camera = previous * lag + key * (1 - lag) on the camera
// POSITION only; the aim point is never smoothed. Here the same filter is stepped by elapsed shot time, so a 30 Hz step gives
// exactly the per-frame result and a longer render step gives the equivalent power (lag^frames). The values live in the shot table
// (battlecam_shots.hpp), not here.
inline constexpr float battlecam_logical_rate = 30.0F;

class BattlecamLag final {
public:
    void reset() noexcept { valid_ = false; }
    // `elapsed` is the shot clock in seconds. A call with an unchanged clock (a repeated pose in one frame, or a paused
    // shot) keeps the smoothed position; the first call after reset() starts at the key position (a cut).
    [[nodiscard]] std::array<float, 3> step(const std::array<float, 3>& key, float lag, double elapsed) noexcept {
        if (!(lag > 0.0F)) { // lag 0 = the key position itself, and leaves no state behind
            valid_ = false;
            return key;
        }
        if (!valid_ || elapsed < last_elapsed_) {
            position_ = key;
            valid_ = true;
        } else {
            const double frames = (elapsed - last_elapsed_) * static_cast<double>(battlecam_logical_rate);
            const auto keep = static_cast<float>(std::pow(static_cast<double>(lag), frames));
            for (std::size_t i = 0; i < 3; ++i) position_[i] = position_[i] * keep + key[i] * (1.0F - keep);
        }
        last_elapsed_ = elapsed;
        return position_;
    }
    // The lag on a key that rides a moving pivot (the C preview, BCAM-28): the filter runs on the key's offset from the pivot, so the
    // pivot's own travel is followed exactly and only the changes of the offset (the player's orbit input, the subject's turn) are
    // smoothed. The same law as step() on a still pivot; on a moving one the eye stays at the commanded distance instead of trailing
    // the subject like a chase camera. The first call after reset() starts at the key (a cut).
    [[nodiscard]] std::array<float, 3> step_about(const std::array<float, 3>& pivot, const std::array<float, 3>& key, float lag, double elapsed) noexcept {
        if (!(lag > 0.0F)) {
            valid_ = false;
            return key;
        }
        const auto offset = step({key[0] - pivot[0], key[1] - pivot[1], key[2] - pivot[2]}, lag, elapsed);
        return {pivot[0] + offset[0], pivot[1] + offset[1], pivot[2] + offset[2]};
    }
private:
    std::array<float, 3> position_{};
    double last_elapsed_{};
    bool valid_{};
};
} // namespace eawr::presentation::godot_backend
