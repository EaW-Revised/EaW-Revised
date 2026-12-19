#pragma once

#include "eawr/sim/math/fixed.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace eawr::sim::tactical {

// LR13-19. Both kinds of stationary deployment use the same mounted clip clock.
struct LandDeploymentClip {
    std::uint32_t stored_frames{};
    math::Fixed fps{};
    std::uint64_t almost_finished_ticks{}, held_ticks{};
};

// LC-31. The fire policy survives even when no usable clips could be bound.
// A missing clock can never grant access to a deployed weapon.
struct LandFireDeployment {
    struct Gate {
        bool mobile{}, deployed{};
    };
    struct Clocks {
        LandDeploymentClip deploy, undeploy;
        math::Fixed rate{};
    };
    Gate body;
    std::vector<Gate> mounts; // XML HardPoints order including inert slots
    std::optional<Clocks> clocks;

    // WLAB-09, LR13-19. An expiring slot cannot own a stationary phase.
    // A clip with only the duplicate terminal sample has no playable pose.
    void discard_unsupported_clocks(bool timed) {
        if (clocks && (timed || clocks->deploy.stored_frames == 1 || clocks->undeploy.stored_frames == 1))
            clocks.reset();
    }
};

} // namespace eawr::sim::tactical
