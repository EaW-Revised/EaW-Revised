#pragma once

#include <cstdint>

namespace eawr::sim::tactical {

// LR8-20: what a right click on a garrisonable host would do with the selection, for the mouse pointer.
enum class LandGarrisonPointer : std::uint8_t { none, enter, leave };

} // namespace eawr::sim::tactical
