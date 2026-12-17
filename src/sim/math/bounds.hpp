#pragma once

#include "eawr/sim/math/geometry.hpp"

namespace eawr::sim::math {

struct TransformedBounds {
    Vec3 min{}, max{};
};

// The extrema of transform_point over all eight corners, including when
// the two input endpoints are reversed on one or more axes.
[[nodiscard]] core::Result<TransformedBounds> transform_bounds(const Mat3x4& matrix, Vec3 a, Vec3 b);

} // namespace eawr::sim::math
