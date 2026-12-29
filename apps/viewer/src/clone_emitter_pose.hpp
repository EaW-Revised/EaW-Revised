#pragma once

#include "frame_timer.hpp"
#include "live_session_view.hpp"
#include "space_populate.hpp"
#include "unit_emitters.hpp"

#include <optional>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// #421: a death clone's pose and clip pose at a sample's tick.
[[nodiscard]] inline std::optional<UnitEmitters::ClonePose> clone_emitter_pose(const LiveSessionView& live_session,
        const SpacePopulation& population, UnitEmitters& emitters, const std::size_t ship, const double tick) {
    FrameTimer timer(emitters.clone_prepare_timer(), true);
    const auto shown = live_session.clone_frame(population, ship, tick);
    const animation::Player* player = population.live_clip(ship);
    if (!shown || (player != nullptr && !shown->death)) return std::nullopt;
    const auto transform = population.live_transform(shown->pose);
    if (!transform) return std::nullopt;
    // No death clip: no bones, so its proxies run on the rest pose (BP-46).
    if (player == nullptr) return UnitEmitters::ClonePose{*transform, {}};
    const auto held = population.held_clip_bones(ship, shown->death->position, shown->death->blend_from);
    if (!held.empty()) return UnitEmitters::ClonePose{*transform, std::vector<animation::BonePose>(held.begin(), held.end())};
    auto pose = animation::sample_death_frame(*player, *shown->death);
    if (!pose) return std::nullopt;
    return UnitEmitters::ClonePose{*transform, std::move(pose.value().bones)};
}

} // namespace eawr::presentation::godot_backend
