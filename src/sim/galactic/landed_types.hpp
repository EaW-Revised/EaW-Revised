#pragma once

#include "eawr/sim/galactic/types.hpp"

#include <algorithm>
#include <vector>

namespace eawr::sim::galactic::detail {

// WGS-79: the exact current types inside the transports landed on a planet, in landed then child order. `current` maps a
// contained member to its current type; the live session and a published snapshot keep their actors in different containers.
template<class Current>
[[nodiscard]] std::vector<TypeId> landed_types(const ControlPlanet& planet, const MovementSetup* movement, Current current) {
    std::vector<TypeId> landed;
    if (!movement) return landed;
    for (const auto& force : planet.landed) {
        const auto contents = std::lower_bound(movement->contents.begin(), movement->contents.end(), force.id,
            [](const MovementContents& row, const EntityId id) { return row.container < id; });
        if (contents == movement->contents.end() || contents->container != force.id) continue;
        for (const auto& child : contents->children) landed.push_back(current(child));
    }
    return landed;
}

} // namespace eawr::sim::galactic::detail
