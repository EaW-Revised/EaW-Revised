#pragma once
#include "eawr/sim/galactic/types.hpp"

#include <optional>
#include <span>

namespace eawr::sim::galactic {
// WGM-153: the logical orbit slot is independent of the fleet's world position.
[[nodiscard]] core::Result<void> place_fleet_in_orbit(FleetMotion& motion, math::Vec3 planet);

struct FleetDeparture {
    math::Fixed base_speed{};
    std::vector<EntityId> packed, left_behind;
    friend bool operator==(const FleetDeparture&, const FleetDeparture&) = default;
};
// WGM-24..27/87/92. Pure admission/packing; caller commits identity transfers only
// after path/endpoints have also validated. Unverified packing cut-off ties refuse.
[[nodiscard]] core::Result<FleetDeparture> prepare_fleet_departure(const Fleet& fleet, const MovementSetup& inputs);
[[nodiscard]] core::Result<void> validate_movement_setup(const GalacticSetup& setup);
// WGM-84/85: the bribe `mover` pays to depart along `path` with `departing` (the members that leave, without
// prepare_fleet_departure's left_behind). The departure charge's own rule: each intermediate planet with an owner whose
// orbit the mover does not hold, squadrons and fleets counted by their leaf types, Cheap or Expensive by the owner's
// Easily_Bribed; nothing unless the mover benefits from corruption. `planets` ascending ID. Nullopt when `movement`
// does not describe a member.
[[nodiscard]] std::optional<math::Fixed> quote_route_bribe(PlayerId mover, std::span<const FleetMember> departing,
    std::span<const PlanetId> path, const MovementSetup& movement, std::span<const Planet> planets,
    const PoliticalControlSetup* control, const ProductionSetup* production);
} // namespace eawr::sim::galactic
