#pragma once

#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eawr::sim::tactical {

// #11920. Logical frames from the first deploy pose. The two Naboo trials
// differed by one sample at the drop boundaries. Use the full stance trial.
// Each descent holds its final pose until the next group takes the ropes.
struct LandTroopDrop {
    EntityId carrier{}, squad{};
    TypeId company{};
    std::uint64_t started{};
    std::array<EntityId, 3> riders{};
    static constexpr std::uint64_t ropes = 91, first = 122, second = 153, third = 185,
        lift = 215, pack = 245, finished = 335;
    [[nodiscard]] bool valid(std::uint64_t tick) const {
        return carrier && company && started <= tick && tick - started <= finished;
    }
};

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
    // LDA-01. The locomotor owns these phases independently of any modal ability.
    bool automatic{}, shield_only_deployed{};
    bool auto_deploys{true}; // WLAB-90: Auto_Deploys, Yes when the tag is absent
    math::Fixed walk_distance{}, walk_speed{}, walk_rate{};
    std::string shield_mesh{};

    // WLAB-09, LR13-19. An expiring slot cannot own a stationary phase.
    // A clip with only the duplicate terminal sample has no playable pose.
    void discard_unsupported_clocks(bool timed) {
        if (clocks && (timed || clocks->deploy.stored_frames == 1 || clocks->undeploy.stored_frames == 1))
            clocks.reset();
    }
};

} // namespace eawr::sim::tactical
