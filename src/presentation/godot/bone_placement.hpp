#pragma once

#include "eawr/presentation/animation/animation.hpp"

#include <cmath>
#include <cstddef>

namespace eawr::presentation::godot_backend::detail {

// SAC-38: the bone keeps every length and angle and does not mirror, so it may move from the vertices into the world transform.
// The margin is the rounding of an animated bone times its inverse bind.
[[nodiscard]] inline bool turns_and_shifts(const animation::Matrix& bone) noexcept {
    constexpr float margin = 1.0e-3F;
    const auto dot = [&](const std::size_t a, const std::size_t b) {
        return bone[a] * bone[b] + bone[a + 1U] * bone[b + 1U] + bone[a + 2U] * bone[b + 2U];
    };
    for (const std::size_t axis : {0U, 4U, 8U}) if (!(std::fabs(dot(axis, axis) - 1.0F) <= margin)) return false;
    if (!(std::fabs(dot(0U, 4U)) <= margin && std::fabs(dot(0U, 8U)) <= margin && std::fabs(dot(4U, 8U)) <= margin)) return false;
    if (!std::isfinite(bone[12U]) || !std::isfinite(bone[13U]) || !std::isfinite(bone[14U])) return false;
    return bone[0U] * (bone[5U] * bone[10U] - bone[6U] * bone[9U]) - bone[4U] * (bone[1U] * bone[10U] - bone[2U] * bone[9U])
        + bone[8U] * (bone[1U] * bone[6U] - bone[2U] * bone[5U]) > 0.0F;
}

} // namespace eawr::presentation::godot_backend::detail
