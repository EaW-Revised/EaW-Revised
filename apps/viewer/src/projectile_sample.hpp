#pragma once

#include "eawr/sim/math/geometry.hpp"

#include <cstdint>
#include <optional>

namespace eawr::presentation::godot_backend {

// Catch-up evaluates the previous binding on a particle worker. Record the flight even when
// the pose was valid but its world transform overflowed, as on the serial path.
struct ProjectileSample final {
    struct Stamp final {
        std::uint64_t projectile;
        std::uint64_t tick;
    };
    Stamp posed;
    std::optional<sim::math::Mat3x4> transform;
};

} // namespace eawr::presentation::godot_backend
