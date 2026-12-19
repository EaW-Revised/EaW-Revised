#pragma once

#include "eawr/sim/math/fixed.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eawr::sim::tactical {

// LC-16..20. Keep unresolved data distinct from authored zero, including zero delay.
enum class LandSurfaceState : std::uint8_t { missing, ambiguous, malformed, authored };

struct LandSurfaceScalar {
    LandSurfaceState state{LandSurfaceState::missing};
    std::optional<math::Fixed> value;
    bool operator==(const LandSurfaceScalar&) const = default;
};

struct LandSurfaceSettings {
    LandSurfaceScalar defense_mod, damage_mod;
    LandSurfaceScalar fow_reveal_range_mod, fire_range_mod;
    LandSurfaceScalar speed_mod;
    LandSurfaceScalar terrain_damage, terrain_damage_delay_seconds;
    bool operator==(const LandSurfaceSettings&) const = default;
};

struct LandSurfaceProfile {
    // SurfaceFXTriggerType is a data enum. Its values are independent of TED surface IDs.
    std::string name;
    LandSurfaceState trigger_state{LandSurfaceState::missing};
    std::optional<std::uint64_t> trigger;
    LandSurfaceState definition{LandSurfaceState::missing};
    struct Material {
        std::int32_t surface{};
        LandSurfaceState state{LandSurfaceState::missing};
        LandSurfaceSettings settings;
        bool operator==(const Material&) const = default;
    };
    std::vector<Material> materials;
    bool operator==(const LandSurfaceProfile&) const = default;

    struct Lookup {
        LandSurfaceState state;
        const LandSurfaceSettings* settings;
    };
    // Pass LandTerrain::surface_at(x, y) directly (WLEN-32..34). No default row,
    // profile combination, ownership decision or clock conversion at this boundary.
    [[nodiscard]] Lookup row(const std::optional<std::int32_t> surface) const noexcept {
        if (!surface) return {LandSurfaceState::missing, nullptr};
        if (trigger_state != LandSurfaceState::authored) return {trigger_state, nullptr};
        if (definition != LandSurfaceState::authored) return {definition, nullptr};
        for (const auto& material : materials) {
            if (material.surface == *surface)
                return {material.state, material.state == LandSurfaceState::authored ? &material.settings : nullptr};
        }
        return {LandSurfaceState::missing, nullptr};
    }
};

} // namespace eawr::sim::tactical
