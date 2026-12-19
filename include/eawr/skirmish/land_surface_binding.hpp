#pragma once

#include "eawr/sim/tactical/land_surface_state.hpp"
#include "eawr/units/unit_tables.hpp"

#include <string_view>
#include <utility>
#include <vector>

namespace eawr::skirmish {

// Call at setup after placed/pad selectors have joined the mounted tables.
// The physical object's own type supplies both the behaviour and ordered list.
[[nodiscard]] inline sim::tactical::LandSurfaceBinding bind_land_surface(
    const units::UnitTables& tables, sim::tactical::TypeId type, std::string_view name) {
    std::vector<sim::tactical::LandSurfaceProfile> occurrences;
    if (tables.domain != sim::tactical::BattleDomain::land) return {type, {}};
    const auto* selector = tables.land_surface_selector(name);
    if (selector && selector->surface_fx && selector->state == sim::tactical::LandSurfaceState::authored) {
        occurrences.reserve(selector->names.size());
        for (const auto& reference : selector->names) {
            const auto* profile = tables.land_surface_profile(reference);
            auto& slot = occurrences.emplace_back();
            if (profile) slot = *profile;
            slot.name = reference;
        }
    }
    return {type, std::move(occurrences)};
}

} // namespace eawr::skirmish
