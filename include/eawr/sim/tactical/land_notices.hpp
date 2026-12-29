#pragma once

#include "eawr/sim/tactical/types.hpp"

#include <array>
#include <cstdint>

namespace eawr::sim::tactical {

// BA-L-04: the remaining seconds of a Domination hold (LC-71) that are announced. The original compares the remaining
// services with these four fixed times; no data sets them.
inline constexpr std::array<std::uint32_t, 4> domination_marks{60, 30, 15, 5};

// What a land tick has to announce, in service order. Presentation only: never state, hash, replay or save.
struct LandNotice {
    enum class Kind : std::uint8_t { domination_mark, point_contested };
    Kind kind{};
    PlayerId player{};       // who holds, or whose point starts to turn neutral
    TypeId type{};           // the contested point's type; zero for a mark
    std::uint32_t seconds{}; // one of domination_marks; zero for a contested point
    friend bool operator==(const LandNotice&, const LandNotice&) = default;
};

} // namespace eawr::sim::tactical
