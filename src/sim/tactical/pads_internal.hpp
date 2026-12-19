#pragma once

#include "eawr/sim/tactical/pads.hpp"

namespace eawr::sim::tactical::detail {

// WHZ-44/45: after service gates and owner selection, both paths use the same clock.
[[nodiscard]] PlayerId advance_capture(const CaptureProfile& profile, PadState& state,
    PlayerId owner, PlayerId wanted, std::span<const std::pair<PlayerId, math::Fixed>> adjustments);

} // namespace eawr::sim::tactical::detail
