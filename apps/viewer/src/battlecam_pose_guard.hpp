#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

namespace eawr::presentation::godot_backend {

// K1204b crash: a cinematic battle camera followed a subject ~100000 units from the map and the camera-centred sky left the renderer's
// fixed-point range ("camera-centred sky transform exceeds the renderer range", Space battle presentation failed). Whatever a shot
// computes (a far subject, a stale or degenerate shot value, NaN keys) is checked here before it reaches the space view: a pose
// that is not finite, not within the range every sky matrix can follow, or degenerate keeps the last good pose, so a camera bug can
// never fail the battle. Engine-free.
struct BattlecamPose final {
    std::array<float, 3> eye{}, aim{};
};

inline constexpr float battlecam_max_coordinate = 40000.0F; // render units; the sky's Q24 matrices follow an eye up to ~59600
inline constexpr float battlecam_min_view_length = 1.0e-3F;
inline constexpr float battlecam_min_fov_degrees = 1.0F;
inline constexpr float battlecam_max_fov_degrees = 170.0F;

[[nodiscard]] inline bool battlecam_point_ok(const std::array<float, 3>& point) noexcept {
    for (const float value : point)
        if (!std::isfinite(value) || std::abs(value) > battlecam_max_coordinate) return false;
    return true;
}

// The cinematic camera's subject rule: a unit that is not on the map (its position outside the map's own bounds, from the map data) or
// that is still hidden in its hyperspace arrival (arrival frames 0 to 34, PU-36/PU-37) is never a subject. No bounds known: no map test.
struct BattlecamMapBounds final { double min_x{}, max_x{}, min_y{}, max_y{}; };
[[nodiscard]] inline bool battlecam_subject_ok(const double x, const double y, const bool arrival_hidden,
                                               const std::optional<BattlecamMapBounds>& bounds) noexcept {
    if (arrival_hidden || !std::isfinite(x) || !std::isfinite(y)) return false;
    return !bounds || (x >= bounds->min_x && x <= bounds->max_x && y >= bounds->min_y && y <= bounds->max_y);
}

[[nodiscard]] inline bool battlecam_pose_ok(const BattlecamPose& pose) noexcept {
    if (!battlecam_point_ok(pose.eye) || !battlecam_point_ok(pose.aim)) return false;
    const float dx = pose.aim[0] - pose.eye[0], dy = pose.aim[1] - pose.eye[1], dz = pose.aim[2] - pose.eye[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz) > battlecam_min_view_length;
}

[[nodiscard]] inline std::optional<float> battlecam_fov_ok(const std::optional<float> vertical_degrees) noexcept {
    if (!vertical_degrees) return std::nullopt;
    const float value = *vertical_degrees;
    if (!std::isfinite(value) || value < battlecam_min_fov_degrees || value > battlecam_max_fov_degrees) return std::nullopt;
    return value;
}

[[nodiscard]] inline std::optional<float> battlecam_roll_ok(const std::optional<float> radians) noexcept {
    if (!radians || !std::isfinite(*radians)) return std::nullopt;
    return *radians;
}

// Keeps the last good pose. `accept` returns the pose to draw (the new one when it is good, else the last good one) or nothing when
// there never was a good pose; `rejected` says whether the new pose was refused (the caller ends the shot).
class BattlecamPoseGuard final {
public:
    void reset() noexcept { last_.reset(); }
    [[nodiscard]] std::optional<BattlecamPose> accept(const BattlecamPose& pose, bool& rejected) noexcept {
        rejected = !battlecam_pose_ok(pose);
        if (!rejected) last_ = pose;
        return last_;
    }
private:
    std::optional<BattlecamPose> last_;
};

} // namespace eawr::presentation::godot_backend
