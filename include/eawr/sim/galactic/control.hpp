#pragma once

#include "eawr/sim/galactic/types.hpp"
#include "eawr/core/load_note.hpp"

#include <optional>
#include <span>
#include <map>

namespace eawr::sim::galactic {

struct ControlStep {
    PlanetControl state;
    core::LoadNoteBuffer notes; // one staged owner per planet, merged after phase join
    bool owner_changed{}, stop_production{}, degraded{};
    std::uint64_t route_visits{}, member_visits{}; // deterministic work, never state
};

[[nodiscard]] core::Result<void> validate_control_setup(const GalacticSetup& setup);
// GPC-01: sparse lifecycle writes; actor location zero means in transit/absent.
bool update_control_actor(PoliticalControlSetup&, const CensusObject&);
bool erase_control_actor(PoliticalControlSetup&, EntityId);
// WGM-106: an ordinary transport needs at least one direct payload combatant
// with positive current-type power that does not stay inside transports.
// No recursive capability or independent payload death filter is applied.
[[nodiscard]] core::Result<bool> has_ground_capability(const PoliticalControlSetup&,
    FleetMember, const MovementSetup*);
// GGS-11 / WGM-39: allied surface linking needs transport behavior, independently
// of ground-combat participation. A nonallied destination retains WGM-106.
[[nodiscard]] core::Result<bool> can_land_transport(const PoliticalControlSetup&,
    const FleetControlSetup&, PlayerId player, PlayerId planet_owner, FleetMember, const MovementSetup*);
// WGM-39/42: a surface's ground holder is its ground base owner, else the owner of its first landed force
// (zero for an empty or unknown surface). Occupation is independent of combat capability.
[[nodiscard]] PlayerId surface_ground_holder(const PoliticalControlSetup&, PlanetId planet);
// WGM-42/107: defense is a ground base, otherwise the first live ground-capable landed entry.
[[nodiscard]] bool surface_defended_against(const PoliticalControlSetup&, PlayerId player, PlanetId planet,
    const MovementSetup* = nullptr);
// WGM-C01/C03 and WGM-27: live occupation, independent of political ownership.
[[nodiscard]] core::Result<PlayerId> orbital_occupation(const PoliticalControlSetup*,
    PlanetId, std::span<const Fleet>, const MovementSetup*, std::span<const CensusObject> = {});
// WGM-61..63 / WGM-99: where a player's orbital (surface false) or surface (surface true) retreat from `source`
// goes: the nearest planet by its tier order (orbital occupation, base ownership, neutral planet, any planet),
// strict squared distance, later-created planet wins a tie, and `source` itself when no other planet exists. An orbital
// retreat never picks `source` before that; a surface retreat leaves it out of the last tier only (#7983), so its new fleet can
// stay in this orbit. `base_first` swaps the first two tiers of a surface retreat: only the return of a played land battle that a
// story linked asks so. `source_orbit` names who holds the orbit of `source` for a surface retreat, where the live galaxy no longer
// shows it; without it surface_retreat_orbit_holder answers. `planets` are ascending by identity.
[[nodiscard]] core::Result<PlanetId> select_retreat_destination(std::span<const Planet> planets,
    const PoliticalControlSetup* control, std::span<const Fleet> fleets, const MovementSetup* movement,
    std::span<const CensusObject> actors, PlanetId source, PlayerId owner, bool surface,
    std::optional<PlayerId> source_orbit = {}, bool base_first = false);
// WGM-140 (#7983): who holds the orbit of `source` when `owner` chooses where its landed transports go. They already are in that orbit,
// in a new fleet that entered it last.
[[nodiscard]] core::Result<PlayerId> surface_retreat_orbit_holder(const PoliticalControlSetup* control, PlanetId source,
    PlayerId owner, std::span<const Fleet> fleets, const MovementSetup* movement, std::span<const CensusObject> actors);
// WGM-66: each planet's production controller, derived from its live queues: the owner of the front entry of the ground queue, then of
// the space queue (the one in progress), none while a queue is idle. Planets are paired by identity. Returns whether any row changed.
[[nodiscard]] bool derive_production_controllers(PoliticalControlSetup&, const ProductionSetup&);
// WGM-65..74: one planet from immutable copied live presence and previous control.
// WGM-70: a supplied production row replaces retained special contributions
// with its current ground/space structures; absent rows retain explicit inputs.
[[nodiscard]] core::Result<ControlStep> calculate_planet_control(const PoliticalControlSetup& inputs,
    const ControlPlanet& planet, const PlanetControl& previous, std::span<const Fleet> orbit,
    const MovementSetup* movement, std::span<const Route> routes, std::uint64_t frame,
    std::span<const CensusObject> actors = {},
    const std::map<FleetId, core::Result<bool>>* live_skip = nullptr,
    const PlanetProduction* live_production = nullptr);

} // namespace eawr::sim::galactic
