#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace eawr::presentation::godot_backend {

// BCAM-27: target overshoot (look-ahead of the aim point). Retail keeps one second (logical rate + 1 samples, newest first) of
// the true target position, a smoothed copy of it (the mean of the last `inertia` seconds), and the velocity and acceleration of
// that smoothed copy. Once per logical frame it adds a sample, averages the velocity and acceleration over the last `reaction`
// seconds with weights that grow towards older samples (i / samples + 1), and aims at
//   smoothed position `reaction` seconds ago + average velocity x (reaction + inertia / 2) x rate + average acceleration.
// The aim point therefore trails a turning subject and leads a steady one. Defaults: reaction 0.7 s, inertia 0.5 s. The history is
// initialised to the first target (a still start); a shot kind without the look-ahead aims at the exact target. The filter is
// stepped by the shot clock, one sample per elapsed logical frame, so any render rate gives the same result.
struct BattlecamOvershootSettings final {
    float reaction{0.7F};
    float inertia{0.5F};
};

class BattlecamOvershoot final {
public:
    static constexpr float logical_rate = 30.0F;
    using Vec = std::array<float, 3>;

    void reset() noexcept { valid_ = false; }

    // `elapsed` is the shot clock in seconds, `target` the exact aim point. Returns the aim point to look at.
    [[nodiscard]] Vec step(const Vec& target, const BattlecamOvershootSettings& settings, double elapsed) {
        const auto frame = static_cast<long long>(std::floor(elapsed * static_cast<double>(logical_rate) + 1.0e-6));
        if (!valid_ || frame < last_frame_) start(target, frame);
        // Retail runs the update once per new frame (a repeated frame returns the last result); a render step of several frames
        // feeds the same target for each of them.
        for (long long f = last_frame_ + 1; f <= frame; ++f) push(target, settings);
        last_frame_ = frame;
        return last_;
    }

private:
    void start(const Vec& target, long long frame) {
        samples_ = static_cast<std::size_t>(logical_rate) + 1U;
        true_.assign(samples_, target);
        predicted_.assign(samples_, target);
        velocity_.assign(samples_, Vec{});
        acceleration_.assign(samples_, Vec{});
        weight_.resize(samples_);
        weight_sum_.resize(samples_);
        float sum = 0.0F;
        for (std::size_t i = 0; i < samples_; ++i) {
            weight_[i] = static_cast<float>(i) / static_cast<float>(samples_) + 1.0F;
            sum += weight_[i];
            weight_sum_[i] = sum;
        }
        last_ = target;
        last_frame_ = frame;
        valid_ = true;
    }

    static void shift_in(std::vector<Vec>& history, const Vec& value) {
        std::rotate(history.rbegin(), history.rbegin() + 1, history.rend()); // the oldest sample drops off the end
        history.front() = value;
    }

    void push(const Vec& target, const BattlecamOvershootSettings& settings) {
        const auto n1 = std::min(static_cast<std::size_t>(std::max(0.0F, logical_rate * settings.reaction)), samples_ - 1U);
        const auto n2 = std::min(static_cast<std::size_t>(std::max(0.0F, logical_rate * settings.inertia)), samples_);
        Vec smoothed = target;
        if (n2 != 0U) {
            for (std::size_t k = 0; k + 1U < n2; ++k)
                for (std::size_t i = 0; i < 3; ++i) smoothed[i] += true_[k][i];
            for (auto& value : smoothed) value *= 1.0F / static_cast<float>(n2);
        }
        shift_in(true_, target);
        shift_in(predicted_, smoothed);
        Vec v{}, a{};
        for (std::size_t i = 0; i < 3; ++i) v[i] = predicted_[0][i] - predicted_[1][i];
        shift_in(velocity_, v);
        for (std::size_t i = 0; i < 3; ++i) a[i] = velocity_[0][i] - velocity_[1][i];
        shift_in(acceleration_, a);
        Vec velocity_sum{}, acceleration_sum{};
        for (std::size_t k = 0; k < n1; ++k)
            for (std::size_t i = 0; i < 3; ++i) {
                velocity_sum[i] += velocity_[k][i] * weight_[k];
                acceleration_sum[i] += acceleration_[k][i] * weight_[k];
            }
        const float normal = n1 > 0U ? 1.0F / weight_sum_[n1 - 1U] : 0.0F;
        const float reach = (settings.reaction + settings.inertia / 2.0F) * logical_rate;
        for (std::size_t i = 0; i < 3; ++i)
            last_[i] = predicted_[n1][i] + velocity_sum[i] * normal * reach + acceleration_sum[i] * normal;
    }

    std::vector<Vec> true_, predicted_, velocity_, acceleration_;
    std::vector<float> weight_, weight_sum_;
    std::size_t samples_{};
    long long last_frame_{};
    Vec last_{};
    bool valid_{};
};
} // namespace eawr::presentation::godot_backend
