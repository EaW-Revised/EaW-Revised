#pragma once

#include "eawr/sim/galactic/snapshot.hpp"

#include <algorithm>
#include <utility>
#include <vector>

namespace eawr::sim::galactic::detail {

// What a container holds, for one publication's observer views: the movement owner keeps membership order, and the actor
// rows fill in for a container it has no row for. Movement rows are stored by container and actor rows by ID, so only the
// actors inside a container are collected; a map of every actor was built here for each published tick (#10790).
class ContainerContents final {
public:
    explicit ContainerContents(const GalacticSnapshot& snapshot)
        : movement_(snapshot.movement()), actors_(snapshot.actor_records()) {
        for (std::size_t index = 0; index < actors_.size(); ++index)
            if (actors_[index].container) inside_.emplace_back(actors_[index].container, index);
        // Stable: the actors of one container stay in record order.
        std::stable_sort(inside_.begin(), inside_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }

    // Calls `accept` for each child of `container` in membership order until it returns true.
    template <class Accept> void visit(const EntityId container, Accept&& accept) const {
        if (movement_) {
            const auto row = std::lower_bound(movement_->contents.begin(), movement_->contents.end(), container,
                [](const auto& value, const EntityId id) { return value.container < id; });
            if (row != movement_->contents.end() && row->container == container) {
                for (const auto& child : row->children)
                    if (accept(child)) return;
                return;
            }
        }
        for (auto at = std::lower_bound(inside_.begin(), inside_.end(), container,
                 [](const auto& value, const EntityId id) { return value.first < id; });
             at != inside_.end() && at->first == container; ++at)
            if (accept(FleetMember{actors_[at->second].id, actors_[at->second].current_type})) return;
    }

private:
    const MovementSetup* movement_{};
    std::span<const CensusObject> actors_;
    std::vector<std::pair<EntityId, std::size_t>> inside_;
};

} // namespace eawr::sim::galactic::detail
