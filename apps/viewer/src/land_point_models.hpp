#pragma once

#include "eawr/battle/start.hpp"
#include "eawr/units/land_companies.hpp"
#include "eawr/scene/space_population.hpp"

#include <map>
#include <set>
#include <span>

namespace eawr::presentation::godot_backend {

// A static reinforcement source can have a faction model without capture behaviour.
// Only a station replacement needs that model. A plain map object keeps its own art.
enum class LandPointModel { none, capture, reinforcement };

[[nodiscard]] inline LandPointModel land_point_model(const units::LandStaticObject& row) {
    if (row.capture_point) return LandPointModel::capture;
    if (row.reinforcement_point) return LandPointModel::reinforcement;
    return LandPointModel::none;
}

[[nodiscard]] inline std::map<sim::EntityId, sim::tactical::TypeId> land_reinforcement_stations(
    std::span<const battle::StartUnit> units, const std::set<sim::tactical::TypeId>& reinforcement_types) {
    std::map<sim::EntityId, sim::tactical::TypeId> stations;
    for (const auto& unit : units)
        if (unit.map_record && unit.role == battle::UnitRole::station && reinforcement_types.contains(unit.state.type_id))
            stations.emplace(unit.state.entity_id, unit.state.type_id);
    return stations;
}

// A live land capture or reinforcement point can be declared as a Marker and still own a world model.
[[nodiscard]] inline scene::LiveUnitTags land_model_tags(const scene::Placement& placement, scene::LiveUnitTags tags) {
    if (placement.capture_point || placement.reinforcement_point) tags.marker = false;
    return tags;
}

// Match the live population's admission before retiring the static placement.
[[nodiscard]] inline bool drawable_land_point(const scene::Placement& placement,
                                              const scene::LiveUnitTags& tags, float mesh_detail) {
    return (placement.composable() || (placement.particle_root && scene::drawable_projectile_effects(placement)))
        && scene::classify_live_unit(placement, land_model_tags(placement, tags), false, mesh_detail).role == scene::SpaceRole::drawn;
}

} // namespace eawr::presentation::godot_backend
