#pragma once

#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/land_locomotion_clips.hpp"

namespace eawr::presentation::animation {

// Ordinary blends run both clip clocks. On interruption, collapse the old
// mixture into one local pose at the switch tick, even on consecutive switches.
class LandBlend {
public:
    [[nodiscard]] bool active() const noexcept { return duration_ != 0; }
    [[nodiscard]] float weight(std::uint64_t tick, double fraction = 0) const noexcept {
        return land_outgoing_weight(tick - start_, duration_, fraction);
    }
    [[nodiscard]] std::span<const BonePose> stance() const noexcept { return stance_; }
    void reset() noexcept { duration_ = 0; stance_.clear(); }

    [[nodiscard]] bool sample(const Player& current, std::uint64_t position, const Player* outgoing,
        std::uint64_t outgoing_position, float amount, Pose& output) const {
        if (amount <= 0) return false;
        if (!stance_.empty())
            return static_cast<bool>(current.sample_transition(position, land_clip_subdivisions, stance_, amount, output));
        return outgoing && current.blend_compatible(*outgoing)
            && current.sample_blend(position, *outgoing, outgoing_position, land_clip_subdivisions, amount, output);
    }

    void begin(std::uint64_t tick, std::uint64_t duration, const Player* current, std::uint64_t position,
        const Player* outgoing, std::uint64_t outgoing_position, Pose& scratch) {
        if (duration && current && sample(*current, position, outgoing, outgoing_position, weight(tick), scratch))
            stance_.swap(scratch.bones);
        else stance_.clear();
        start_ = tick;
        duration_ = current ? duration : 0;
    }

private:
    std::uint64_t start_{}, duration_{};
    std::vector<BonePose> stance_;
};

} // namespace eawr::presentation::animation
