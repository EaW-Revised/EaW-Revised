#pragma once

#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/sim/galactic/structure_requirement.hpp"
#include <set>

namespace eawr::campaign {

// GPF-01. Never infer a filter from a name, a missing offer or Is_Dummy alone.
// In particular, named dummy structures may represent persistent game rules.
[[nodiscard]] inline bool production_filter_marker(const units::GalacticType& type, data::retail::Layers layers) {
    if (!core::iequals(type.object_class, "DummyStructure")
        || type.behavior.size() != 1 || !core::iequals(type.behavior.front(), "DUMMY_ORBITAL_STRUCTURE")
        || type.build_cost_credits != sim::math::Fixed{} || type.build_time_seconds != sim::math::Fixed{})
        return false;
    const auto* dummy = data::retail::single(layers, "Is_Dummy");
    if (!dummy || data::retail::boolean(dummy->raw_text) != true) return false;
    const auto* limit = data::retail::single(layers, "Build_Max_Instances_Per_Planet");
    if (!limit) return false;
    const auto cap = data::retail::integer_value(limit->raw_text);
    return cap && cap->exact && cap->value == 0
        && !data::retail::single(layers, "Text_ID") && !data::retail::single(layers, "Icon_Name");
}

// GPF-01: a ground building has no dependency on the orbital build menu.
inline void classify_production_filters(sim::galactic::ProductionOffer& offer,
    const std::set<sim::galactic::TypeId>& markers) {
    if (offer.domain != sim::galactic::ProductionDomain::space || markers.empty()) return;
    for (auto& group : offer.required_structures)
        sim::galactic::StructureRequirement::classify(group, [&](auto id) { return markers.contains(id); });
}

} // namespace eawr::campaign
