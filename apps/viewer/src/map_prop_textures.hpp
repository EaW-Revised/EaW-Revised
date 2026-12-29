#pragma once

#include "eawr/sim/commands.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

namespace eawr::presentation::godot_backend {

// FW-24 gives us sorted entity IDs independently of the unit roster. Only
// look ahead a bounded distance, even when many placements share a surface.
template<class Slots>
[[nodiscard]] std::vector<sim::AssetId> map_prop_surfaces(const Slots& slots,
    const std::vector<std::vector<sim::AssetId>>& hulls, const std::span<const sim::EntityId> props) {
    std::vector<sim::AssetId> result;
    if (props.empty()) return result;
    constexpr std::size_t max_slots = 256, max_references = 512, max_assets = 64;
    const auto count = std::min({slots.size(), hulls.size(), max_slots});
    std::size_t inspected{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto& slot = slots[i];
        if (!slot.live_entity || slot.launch_slot || slot.death_clone || slot.projectile_slot
            || slot.placement_preview || slot.breakoff
            || !std::binary_search(props.begin(), props.end(), slot.live_entity)) continue;
        for (const auto asset : hulls[i]) {
            if (std::find(result.begin(), result.end(), asset) == result.end()) result.push_back(asset);
            if (++inspected == max_references || result.size() == max_assets) return result;
        }
    }
    return result;
}

} // namespace eawr::presentation::godot_backend
