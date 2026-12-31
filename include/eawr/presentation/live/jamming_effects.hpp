#pragma once

#include "eawr/sim/tactical/instance.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <span>

namespace eawr::presentation::live {

// Where the particle of `owner` stands: at the shown owner. A squadron's team container has no model, so it stands at the
// centre of the team's shown craft (as WLU-09 places the lure particle). Nothing while the player sees none of them.
// `shown(entity)` gives the drawn position of an entity, or nothing.
template <typename Shown>
[[nodiscard]] std::optional<std::array<double, 3>> jamming_position(const sim::EntityId owner,
    const std::span<const sim::tactical::Squadron> squadrons, const Shown& shown) {
    const auto team = std::find_if(squadrons.begin(), squadrons.end(),
        [&](const auto& row) { return row.container == owner; });
    if (team == squadrons.end()) return shown(owner);
    std::array<double, 3> sum{};
    std::size_t count = 0;
    for (const auto member : team->members) {
        const std::optional<std::array<double, 3>> at = shown(member);
        if (!at) continue;
        for (std::size_t axis = 0; axis < sum.size(); ++axis) sum[axis] += (*at)[axis];
        ++count;
    }
    if (count == 0) return std::nullopt;
    for (auto& value : sum) value /= static_cast<double>(count);
    return sum;
}

} // namespace eawr::presentation::live
