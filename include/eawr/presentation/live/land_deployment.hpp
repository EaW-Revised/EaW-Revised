#pragma once

#include "eawr/platform/live_session.hpp"
#include "eawr/presentation/animation/land_locomotion_clips.hpp" // include-guard: keep (land_clip_subdivisions)
#include "eawr/presentation/animation/unit_clips.hpp" // include-guard: keep (clip_types)
#include "eawr/sim/tactical/land_session.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace eawr::presentation::live {

struct LandDeploymentPose {
    std::size_t type{};
    std::uint64_t position{}; // land_clip_subdivisions
    sim::math::Fixed rate{};
};

// #11920. Each fresh group restarts the same clip. The end of a
// descent holds the wide stance while the next three soldiers get ready.
inline constexpr std::uint64_t land_drop_idle_blend_ticks = 6;
struct LandDropPose {
    std::size_t type{};
    std::uint64_t frame{};
};
[[nodiscard]] inline LandDropPose land_drop_pose(std::uint64_t elapsed) {
    using Drop = sim::tactical::LandTroopDrop;
    namespace clips = animation::clip_types;
    if (elapsed >= Drop::finished) return {clips::idle, 0};
    if (elapsed >= Drop::pack) return {clips::undeploy, elapsed - Drop::pack};
    if (elapsed >= Drop::lift) return {clips::rope_lift, elapsed - Drop::lift};
    if (elapsed >= Drop::third) return {clips::troopdrop, elapsed - Drop::third};
    if (elapsed >= Drop::second) return {clips::troopdrop, elapsed - Drop::second};
    if (elapsed >= Drop::first) return {clips::troopdrop, elapsed - Drop::first};
    if (elapsed >= Drop::ropes) return {clips::rope_drop, elapsed - Drop::ropes};
    return {clips::deploy, elapsed};
}

// LR13-19, WLAB-17, LC-31. Both stationary services publish elapsed logical
// ticks. Readiness can precede the final pose, and alignment can hold the clock.
template<class PlayableFrames>
[[nodiscard]] std::optional<LandDeploymentPose> land_deployment_pose(
        const sim::tactical::LandSessionContent& content, sim::tactical::TypeId member_type,
        const platform::LiveLandMemberMotion& member, PlayableFrames playable_frames) {
    using State = sim::tactical::LandWalkState;
    using sim::math::Fixed;
    const bool entering = member.state == State::deploying || member.state == State::deployed;
    if (!entering && member.state != State::undeploying) return {};
    const auto* clock = content.deployment_clip(member_type, entering);
    if (!clock || clock->stored_frames < 2) return {};
    const auto type = entering ? animation::clip_types::deploy : animation::clip_types::undeploy;
    if (playable_frames(type) != clock->stored_frames - 1) return {};

    const auto builder = content.builders.find(member_type);
    const auto rate = builder != content.builders.end() ? builder->second.rate
        : content.fire_deployments.at(member_type).clocks->rate;
    Fixed effective;
    if (!sim::math::try_multiply(clock->fps, rate, effective) || effective.raw() <= 0) return {};

    // Use the loader's Q24 product once over the full interval. The duplicate
    // terminal sample is excluded. Compare before multiplying unbounded ticks.
    constexpr auto parts = animation::land_clip_subdivisions;
    static_assert(Fixed::scale % parts == 0);
    constexpr std::uint64_t divisor = (Fixed::scale / parts) * sim::tactical::logical_frames_per_second;
    const auto last = static_cast<std::uint64_t>(clock->stored_frames - 2) * parts;
    if (builder == content.builders.end() && content.fire_deployments.at(member_type).automatic) {
        const auto position = static_cast<std::uint64_t>(member.deployment_frame.raw()) / (Fixed::scale / parts);
        return LandDeploymentPose{type, position > last ? last : position, rate};
    }
    const auto step = static_cast<std::uint64_t>(effective.raw());
    const auto position = member.deployment_ticks >= clock->held_ticks || member.deployment_ticks > last * divisor / step
        ? last : member.deployment_ticks * step / divisor;
    return LandDeploymentPose{type, position, rate};
}

} // namespace eawr::presentation::live
