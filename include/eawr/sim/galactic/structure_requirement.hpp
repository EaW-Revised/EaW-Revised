#pragma once

#include "eawr/sim/galactic/types.hpp"
#include <span>
#include <vector>

namespace eawr::sim::galactic {

// GPF-01. Keep the classification in the immutable offer, including pooled saves
// and replays. Zero is never an object identity. Reserve it only as a prefix
// on a pair of distinct alternatives. Ordinary groups keep their exact bytes.
struct StructureRequirement {
    std::span<const TypeId> alternatives;
    bool menu_filter{};

    [[nodiscard]] static StructureRequirement read(std::span<const TypeId> group) {
        if (group.size() == 3 && group[0] == 0 && group[1] && group[2] && group[1] != group[2])
            return {group.subspan(1), true};
        return {group, false};
    }

    template<class IsMarker>
    static void classify(std::vector<TypeId>& group, IsMarker marker) {
        if (group.size() == 2 && group[0] && group[1] && group[0] != group[1]
            && marker(group[0]) && marker(group[1]))
            group.insert(group.begin(), TypeId{});
    }
};

} // namespace eawr::sim::galactic
