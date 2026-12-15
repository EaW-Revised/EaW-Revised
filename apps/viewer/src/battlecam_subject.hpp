#pragma once

#include "battlecam_rotation_filter.hpp"

#include <array>
#include <optional>

namespace eawr::presentation::godot_backend {

// #9831 BCAM-04 / BCAM-08: what an object-attached key follows. Retail resolves the key's object by its ID, with fog rendering off
// for the whole shot, and when the object no longer exists the key uses the last position it resolved (a cached attachment
// position); only a key with neither keeps the previous camera. Ours is a deliberate deviation from the first part: the pose table
// we read holds the player's sensor list, the fading ghosts and the map props, not every drawn unit, so a subject that leaves the
// player's sensors is followed only to its last seen position (a ghost's or a prop's drawn position) and a destroyed one to its last
// resolved pose; the camera never peeks at units the sensors miss. Whether retail shows such units in a shot is unproven (open item,
// settled by a retail capture). Either way the camera does not freeze: the lag keeps stepping toward the followed position.
struct BattlecamSubjectPose final {
    std::array<double, 3> position{}; // source (sim) coordinates
    RotationMatrix rotation{};        // model to world, rows
    float extent{};                   // model-box half-extent length (a target's, for the auto field of view); 0 for a subject
};

enum class BattlecamSubjectSource {
    none,    // nothing to follow: the camera keeps its last pose
    live,    // the subject is in the visible-unit list (position and rotation of this frame)
    tracked, // not in the sensor list but still in the pose table (a ghost or a prop): its drawn position, the last rotation
    cached   // gone: the last position and rotation that resolved
};

struct BattlecamSubjectResolution final {
    BattlecamSubjectSource source{BattlecamSubjectSource::none};
    BattlecamSubjectPose pose{};
};

// `live`: the subject's pose from the visible-unit list this frame (with its drawn model box). `tracked`: its position from the pose
// table (sensor list, ghosts, props). `cache`: the pose resolved last (the caller stores `pose` of every non-`none` result here).
[[nodiscard]] inline BattlecamSubjectResolution resolve_battlecam_subject(const std::optional<BattlecamSubjectPose>& live,
    const std::optional<std::array<double, 3>>& tracked, const std::optional<BattlecamSubjectPose>& cache) noexcept {
    if (live) return {BattlecamSubjectSource::live, *live};
    if (!cache) return {};
    BattlecamSubjectResolution result{BattlecamSubjectSource::cached, *cache};
    if (tracked) {
        result.source = BattlecamSubjectSource::tracked;
        result.pose.position = *tracked;
    }
    return result;
}

// The rotation a shot builds its offsets from. A subject that is not in the visible-unit list is followed with the rotation held from
// when it last was (`held`); its ship slot is not read: slots are recycled and the live box lookup does not check that the slot is
// still live, so it may now describe another ship. `live_box` runs only for a visible subject (`held` empty).
template <class LiveBox>
[[nodiscard]] inline std::optional<RotationMatrix> select_subject_rotation(const std::optional<RotationMatrix>& held, LiveBox&& live_box) {
    if (held) return held;
    return live_box();
}

} // namespace eawr::presentation::godot_backend
