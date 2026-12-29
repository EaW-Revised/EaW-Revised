#pragma once

#include "eawr/presentation/live/live_units.hpp"
#include "eawr/scene/scene.hpp"

#include <array>
#include <cstddef>
#include <optional>

namespace eawr::presentation::live {

// TSC-06: the drawn model transform of a posed unit without its translation: yaw, pitch, roll, the model's fixed quarter turn
// and the scale (R-ROT-01). It is scene::placement_transform, which places the drawn craft, over the same rounded angles, so a
// story camera's offset cannot turn otherwise than the craft it is tied to. Empty where the pose does not convert.
[[nodiscard]] inline std::optional<std::array<std::array<double, 3>, 3>> drawn_model_axes(const LiveUnitPose& pose,
                                                                                         const sim::math::Fixed scale) {
    const auto yaw = scene::fixed_from_binary32(static_cast<float>(pose.yaw_degrees));
    const auto pitch = scene::fixed_from_binary32(static_cast<float>(pose.pitch_degrees));
    const auto roll = scene::fixed_from_binary32(static_cast<float>(pose.roll_degrees));
    if (!yaw || !pitch || !roll) return std::nullopt;
    const auto placed = scene::placement_transform({}, {}, {}, yaw.value(), pitch.value(), roll.value(), scale);
    if (!placed) return std::nullopt;
    std::array<std::array<double, 3>, 3> axes{};
    for (std::size_t row = 0; row < 3; ++row)
        for (std::size_t column = 0; column < 3; ++column)
            axes[row][column] = static_cast<double>(placed.value().rows[row][column].raw()) / static_cast<double>(sim::math::Fixed::scale);
    return axes;
}

} // namespace eawr::presentation::live
