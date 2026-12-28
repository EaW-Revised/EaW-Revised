#pragma once

namespace eawr::presentation::idle_pose {

// A live ship's idle pose is made while the ship is drawn: a battle keeps every pooled copy composed, and posing the
// hidden ones cost more than posing the visible ones. A ship that becomes visible is posed in that same frame, for the
// same sample, so the first picture of it is the one it always had. This argument poses the hidden ships every step
// again, for A/B measurements and for bisecting a suspect pose.
inline constexpr const char* hidden_argument{"--eawr-idle-pose-hidden"};
inline bool pose_hidden{};

} // namespace eawr::presentation::idle_pose
