#pragma once

#include "eawr/sim/math/fixed.hpp"

namespace eawr::units {

// LSL-02: the debug build's object type defaults for a tag a land or space type does not author.
inline constexpr sim::math::Fixed type_default_max_speed = sim::math::Fixed::from_raw(sim::math::Fixed::scale / 4); // 0.25
inline constexpr sim::math::Fixed type_default_max_rate_of_turn = sim::math::Fixed::from_raw((sim::math::Fixed::scale * 23 + 5) / 10); // 2.3

} // namespace eawr::units
