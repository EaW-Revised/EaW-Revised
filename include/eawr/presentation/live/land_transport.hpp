#pragma once

#include "eawr/platform/live_session.hpp"
#include "eawr/presentation/animation/idle_playback.hpp"
#include "eawr/presentation/animation/land_locomotion_clips.hpp" // include-guard: keep (land_clip_subdivisions)
#include "eawr/presentation/audio/animation_sfx.hpp"
#include "eawr/sim/tactical/fog_cells.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/units/land_companies.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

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

// LR5-08/09/18. The part of a transport's LAND or TAKEOFF clip one tick played, for the AnimationSFXMaps.txt rows of that
// clip: the original has no unit tag for the landing and takeoff sounds.
struct LandTransportClipSpan {
    const units::LandLandingData* transport{};
    bool takeoff{};
    audio::AnimationClipSpan span;
    sim::math::Vec3 position;
};

class LandTransportClips final {
public:
    // Takes the viewer's own transports at one completed tick, in tick order, and gives the spans of those in sight. A hidden
    // transport keeps its clock, so coming into sight never replays a row that has passed.
    template<class Emit>
    void advance(const std::span<const platform::LiveLandTransport> rows, const sim::tactical::PlayerId viewer,
                 const std::uint64_t tick, const platform::LiveFog* fog, const bool reveal, Emit emit) {
        next_.clear();
        for (const auto& row : rows) {
            const auto presented = static_cast<double>(tick);
            const auto pose = land_transport_pose(row, viewer, tick, presented, nullptr, true);
            if (!pose) continue;
            Playing playing{row.state.company, row.state.created_frame, row.state.point, pose->takeoff,
                static_cast<std::int64_t>(pose->sample.position)};
            const auto before = std::find_if(playing_.begin(), playing_.end(), [&](const Playing& old) {
                return old.company == playing.company && old.created == playing.created && old.point == playing.point
                    && old.takeoff == playing.takeoff;
            });
            const bool known = before != playing_.end();
            // A battle joined or restored during the clip starts from where it stands. A few skipped ticks are not that.
            const bool started = known || (row.state.phase != platform::LiveLandLanding::Phase::unloading
                && tick - row.state.phase_frame <= first_ticks);
            if (started) {
                const auto span = audio::animation_clip_span(known, known ? before->position : -1, playing.position, false);
                if (span && land_transport_pose(row, viewer, tick, presented, fog, reveal))
                    emit(LandTransportClipSpan{row.transport, pose->takeoff, *span, pose->position});
            }
            next_.push_back(playing);
        }
        std::swap(playing_, next_);
    }
    void clear() noexcept { playing_.clear(); }

private:
    static constexpr std::uint64_t first_ticks = 8;
    struct Playing {
        sim::tactical::TypeId company{};
        std::uint64_t created{};
        sim::math::Vec2 point{};
        bool takeoff{};
        std::int64_t position{};
    };
    std::vector<Playing> playing_, next_;
};

} // namespace eawr::presentation::live
