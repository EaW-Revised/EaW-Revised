#pragma once

#include <algorithm>
#include <cstdint>

namespace eawr::presentation::animation {

// UA-06 / AB-31: which S-foil clip a craft shows and since when. Nothing plays before the first switch.
struct SFoil final {
    bool on{};
    bool started{};
    bool alternate{};            // UNDEPLOY, the second of the pair
    double since{};              // presented tick of the switch
    std::uint32_t start_frame{};
    double rate{1.0};            // the type's Deployment_Anim_Rate
};

// The clip an S-foil state runs: its playable frames and its own rate.
struct SFoilClip final {
    std::uint32_t playable_frames{};
    double frames_per_second{};
};

// The clip frame shown at `tick`: the start frame plus the clip frames that have passed at the type's rate, held at
// the last playable frame. The sim's weapon bones follow the same clock in whole frames (WDP-03).
[[nodiscard]] inline double s_foil_frame(const SFoil& foil, const SFoilClip clip, const double tick,
                                         const double ticks_per_second) noexcept {
    const double elapsed = std::max(0.0, tick - foil.since);
    const double frame = foil.start_frame
        + elapsed * clip.frames_per_second * std::max(0.0, foil.rate) / ticks_per_second;
    return std::min(frame, std::max(0.0, static_cast<double>(clip.playable_frames) - 1.0));
}

// The state after a switch to `on`: the other clip starts at the frame that mirrors the running clip's remaining
// frames, or at 0 the first time. `running` is the clip `foil` shows; it is not read before the first switch.
[[nodiscard]] inline SFoil s_foil_switched(const SFoil& foil, const SFoilClip running, const bool on, const double tick,
                                           const double ticks_per_second, const double rate) noexcept {
    std::int64_t start = 0;
    if (foil.started) {
        const double frame = s_foil_frame(foil, running, tick, ticks_per_second);
        start = static_cast<std::int64_t>(running.playable_frames) - static_cast<std::int64_t>(frame) - 1;
    }
    return SFoil{on, true, !on, tick, static_cast<std::uint32_t>(std::max<std::int64_t>(start, 0)), rate};
}

} // namespace eawr::presentation::animation
