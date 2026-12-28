#pragma once

#include "eawr/sim/tactical/snapshot.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>

namespace eawr::presentation::live {

// BP-45: the engine emitters' brightness from the step between two consecutive snapshots of one unit: 0.2 at rest,
// 1 at its maximum speed, 0 with the engines off. Nullopt (no update: the emitters keep what they have) without an
// earlier snapshot or for a type without a positive maximum speed.
[[nodiscard]] inline std::optional<double> engine_brightness(const sim::tactical::TacticalInstance* const before,
                                                             const sim::tactical::TacticalInstance* const now,
                                                             const bool engines_online) {
    if (before == nullptr || now == nullptr || !now->durability || !now->durability->max_speed
        || now->durability->max_speed->raw() <= 0) return std::nullopt;
    const auto real = [](const sim::math::Fixed value) {
        return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
    };
    double step = 0.0;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double delta = real(now->fixed_transform.rows[axis][3]) - real(before->fixed_transform.rows[axis][3]);
        step += delta * delta;
    }
    return engines_online ? std::clamp(std::sqrt(step) * 0.8 / real(*now->durability->max_speed) + 0.2, 0.0, 1.0) : 0.0;
}

// FW-32: the brightness of one of a unit's own emitters. `own` is an engine's from its speed (BP-45), 1 for smoke and fire, and
// `model` the one strength its model is drawn with, whatever thins it out: fog, cloak colour, nebula or the distance of a retreat.
// The original submits the particles of a model in full down to a strength of 0.01 and not at all below it (PS-40).
[[nodiscard]] inline float emitter_brightness(const float own, const float model) noexcept { return model < 0.01F ? 0.0F : own; }

} // namespace eawr::presentation::live
