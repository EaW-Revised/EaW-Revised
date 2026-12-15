#pragma once

#include "eawr/sim/galactic/corruption_actions.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include <cstddef>

namespace eawr::sim::galactic {
// WGCH-04/49: copied observer-local facts, not an execution capability.
struct ObservedCorruptionChoice {
    unsigned slot{}; // authored slot 1..3, including gaps
    corruption_actions::Prepared prepared;
    bool affordable{}, units_satisfied{}, missions_satisfied{}, planets_satisfied{};
    // Always true on a live host since WGCH-199: a choice whose mission battle can't be built takes the direct route, so
    // every row has a route. Kept only for the presentation fixtures that still draw a greyed row (#7466).
    bool mission_available{true};
    std::optional<PreparedAbility> live_prepared{};
    std::optional<CorruptionChoice> live_choice{};
    // WGCI-3: copied inspection values; no action capability or canonical state.
    std::size_t available_units{};
    unsigned completed_missions{};
    TypeId required_unit_type{}; // WGCH-124 representative art, independent of the pooled count
    friend bool operator==(const ObservedCorruptionChoice&, const ObservedCorruptionChoice&) = default;
};
struct CorruptionMenu {
    PlayerId player{};
    EntityId actor{};
    corruption_actions::Id ability{};
    PlanetId planet{};
    std::vector<ObservedCorruptionChoice> choices;
    std::uint64_t preparation{};
    bool information_only{};
    friend bool operator==(const CorruptionMenu&, const CorruptionMenu&) = default;
};
// The campaign host supplies its fixture, tutorial admission and routing names.
// No live campaign producer or action executor is installed by this seam.
[[nodiscard]] std::optional<CorruptionMenu> observed_corruption_menu(
    const corruption_actions::Fixture&, PlayerId local_player, const ObservedPlanet&,
    corruption_actions::Id actor, bool tutorial_allowed,
    std::span<const corruption_actions::Id> activated_abilities);
} // namespace eawr::sim::galactic
