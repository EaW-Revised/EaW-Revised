#pragma once

#include "eawr/sim/tactical/instance.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <span>

namespace eawr::presentation::live {

// FC-61, UA-05: a turret object that loses base power requests POWERDOWN, and POWERUP when the power is back.
struct BasePowerPose final {
    bool up{};      // POWERUP, else POWERDOWN
    double frame{}; // into that clip, held at its last playable frame
};

struct BasePowerClip final {
    std::uint32_t playable_frames{};
    double frames_per_second{};
};

class BasePowerClips final {
public:
    // Every published tick, over every instance and not only the drawn ones, so that a tower that lost its power
    // out of sight is not shown switching off when it is seen again.
    void observe(const std::span<const sim::tactical::TacticalInstance> instances, const std::uint64_t tick) {
        if (observed_ == tick) return;
        observed_ = tick;
        for (const auto& instance : instances) {
            const bool off = instance.unpowered && instance.object_turret.has_value();
            const auto found = states_.find(instance.entity_id);
            if (found == states_.end()) {
                // An object with power has nothing to play until it loses it.
                if (off) states_.emplace(instance.entity_id, State{false, tick, tick});
                continue;
            }
            found->second.seen = tick;
            if (found->second.up != off) continue;
            found->second.up = !off;
            found->second.since = tick;
        }
        std::erase_if(states_, [&](const auto& entry) { return entry.second.seen != tick; });
    }

    // The pose at `tick`: POWERDOWN once and then held while the power is out, POWERUP once after it. Nothing before the
    // first outage, once POWERUP has run out (the object is back to its own pose), and for a clip the model lacks.
    [[nodiscard]] std::optional<BasePowerPose> pose(const sim::EntityId entity, const double tick, const BasePowerClip& down,
                                                    const BasePowerClip& up) const {
        const auto found = states_.find(entity);
        if (found == states_.end()) return std::nullopt;
        const auto& state = found->second;
        const auto& clip = state.up ? up : down;
        if (clip.playable_frames == 0 || !(clip.frames_per_second > 0.0)) return std::nullopt;
        const double frame = std::max(0.0, tick - static_cast<double>(state.since)) * clip.frames_per_second
            / sim::tactical::logical_frames_per_second;
        const double last = static_cast<double>(clip.playable_frames) - 1.0;
        if (state.up && frame > last) return std::nullopt;
        return BasePowerPose{state.up, std::min(frame, last)};
    }

private:
    struct State final {
        bool up{};
        std::uint64_t since{}, seen{};
    };
    std::map<sim::EntityId, State> states_;
    std::optional<std::uint64_t> observed_;
};

} // namespace eawr::presentation::live
