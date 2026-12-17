#pragma once

#include "eawr/platform/live_session.hpp"
#include "eawr/presentation/animation/idle_playback.hpp"
#include "eawr/presentation/animation/land_locomotion_clips.hpp" // include-guard: keep (land_clip_subdivisions)
#include "eawr/sim/tactical/fog_cells.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/units/land_companies.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace eawr::presentation::live {

struct LandTransportPose {
    sim::math::Vec3 position;
    sim::math::Fixed yaw;
    bool takeoff;
    animation::ClipPosition sample;
};

// LR5-05/08/09/15/18. The feed is private even under reveal. A transport has
// no roster visibility bit, so test the landing point in the matching grid.
[[nodiscard]] inline std::optional<LandTransportPose> land_transport_pose(
        const platform::LiveLandTransport& bound, const sim::tactical::PlayerId viewer,
        const std::uint64_t tick, const double presented, const platform::LiveFog* fog, const bool reveal) noexcept {
    using Phase = platform::LiveLandLanding::Phase;
    const auto& state = bound.state;
    if (!bound.transport || state.owner != viewer || state.phase == Phase::waiting
        || tick <= state.phase_frame || std::floor(presented) != static_cast<double>(tick)) return {};
    const sim::math::Vec3 position{state.point.x, state.point.y, state.transport_z};
    if (!reveal && (!fog || fog->player != viewer || fog->tick != tick
        || (!fog->revealed_all && !sim::tactical::fog_point_revealed(fog->rules, fog->values, position)))) return {};

    const auto& data = *bound.transport;
    const bool takeoff = state.phase == Phase::departing;
    const auto frames = takeoff ? data.takeoff_clip_frames : data.landing_clip_frames;
    const auto rate = takeoff ? data.takeoff_clip_fps : data.landing_clip_fps;
    if (!frames || rate.raw() <= 0) return {};
    // Frame N first appears at completed tick N + 1. Use the authored rate,
    // not the rounded logical phase length. Player::sample_position includes
    // the stored endpoint at playable_frames(), held across all unload waits.
    const double elapsed = presented - static_cast<double>(state.phase_frame) - 1.0;
    const double fps = static_cast<double>(rate.raw()) / sim::math::Fixed::scale;
    const double frame = state.phase == Phase::unloading ? static_cast<double>(frames)
        : std::min<double>(frames, elapsed * fps / sim::tactical::logical_frames_per_second);
    constexpr auto parts = animation::land_clip_subdivisions;
    return LandTransportPose{position, state.yaw, takeoff,
        {static_cast<std::uint64_t>(std::round(frame * parts)), parts}};
}

} // namespace eawr::presentation::live
