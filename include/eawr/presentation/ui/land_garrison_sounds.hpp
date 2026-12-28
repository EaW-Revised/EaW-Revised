#pragma once

#include "eawr/sim/tactical/snapshot.hpp"

#include <map>
#include <span>
#include <utility>
#include <vector>

namespace eawr::presentation::ui {

// A squad that went into or came out of a garrison host between two published ticks.
struct GarrisonChange {
    sim::EntityId entrant{}, host{};
    sim::tactical::PlayerId owner{};
    bool entered{};
};
// The occupants last published: entrant to its host and owner.
using GarrisonInside = std::map<sim::EntityId, std::pair<sim::EntityId, sim::tactical::PlayerId>>;

// Updates `inside` to the published occupants and names the differences in ascending entrant order, the entries first. A
// squad that moved straight to another host is one entry.
[[nodiscard]] inline std::vector<GarrisonChange> garrison_changes(GarrisonInside& inside,
    const std::span<const sim::tactical::LandPassengerView> passengers) {
    GarrisonInside now;
    for (const auto& passenger : passengers) now.emplace(passenger.entrant, std::pair{passenger.host, passenger.owner});
    std::vector<GarrisonChange> changes;
    for (const auto& [entrant, held] : now) {
        const auto before = inside.find(entrant);
        if (before == inside.end() || before->second.first != held.first)
            changes.push_back({entrant, held.first, held.second, true});
    }
    for (const auto& [entrant, held] : inside)
        if (!now.contains(entrant)) changes.push_back({entrant, held.first, held.second, false});
    inside = std::move(now);
    return changes;
}

} // namespace eawr::presentation::ui
