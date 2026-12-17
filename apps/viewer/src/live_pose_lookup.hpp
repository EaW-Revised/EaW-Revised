#pragma once

#include "eawr/presentation/live/live_units.hpp"

#include <map>
#include <span>

namespace eawr::presentation::live {

// Both live interpolation and the frame map are in ascending entity order. Keep the nodes
// for continuing units. A spinning craft can only fill a gap, as in the original two emplace loops.
template<class Frame>
void refresh_unit_frames(std::map<sim::EntityId, Frame>& frames, std::span<const LiveUnitPose> poses,
                         std::span<const LiveUnitPose> spinning) {
    const auto frame_of = [](const LiveUnitPose& pose) {
        return Frame{pose.position, pose.yaw_degrees, pose.type, pose.roll_degrees, pose.pitch_degrees};
    };
    auto next = frames.begin();
    for (const auto& pose : poses) {
        while (next != frames.end() && next->first < pose.entity) next = frames.erase(next);
        if (next != frames.end() && next->first == pose.entity) {
            next->second = frame_of(pose);
            ++next;
        } else {
            frames.emplace_hint(next, pose.entity, frame_of(pose));
        }
    }
    frames.erase(next, frames.end());
    for (const auto& pose : spinning) frames.emplace(pose.entity, frame_of(pose));
}

// Only an attached story camera needs this lookup. Read the actual interpolated pose,
// including retreat motion and fading units. A later entity or script key used to overwrite
// an earlier one. The caller retains the snapshot backing the poses during this call.
[[nodiscard]] inline const LiveUnitPose* story_unit_pose(std::span<const LiveUnitPose> poses, sim::EntityId id) {
    for (auto it = poses.rbegin(); it != poses.rend(); ++it) {
        if (it->entity == id || (id != 0 && it->instance && it->instance->script_identity == id)) return &*it;
    }
    return nullptr;
}

} // namespace eawr::presentation::live
