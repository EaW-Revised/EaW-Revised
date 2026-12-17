#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

// #10304: the screen-space pick of a fleet marker in transit, for its hover card. Pure geometry: the camera basis is in render space
// (the same eye, forward, right and up the planet pick uses), the markers are render-space points.
namespace eawr::viewer::galactic {

struct TransitPickMarker final {
    std::uint64_t fleet{};
    std::array<float, 3> point{};
};

struct TransitPickCamera final {
    std::array<float, 3> eye{}, forward{}, right{}, up{};
    float tangent{};            // tan(vertical fov / 2)
    float width{}, height{};    // viewport pixels
    float near_plane{};
};

// The marker nearest the pointer within `radius` pixels of its projected centre, in front of the near plane; a tie goes to the lower
// fleet id. None when no marker qualifies.
[[nodiscard]] inline std::optional<std::uint64_t> pick_transit_marker(const std::span<const TransitPickMarker> markers,
    const TransitPickCamera& camera, const float x, const float y, const float radius) {
    if (!(camera.height > 0.0F) || !(camera.tangent > 0.0F)) return std::nullopt;
    const auto dot = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    std::optional<std::uint64_t> best;
    float nearest = radius * radius;
    bool found = false;
    for (const auto& marker : markers) {
        const std::array<float, 3> offset{marker.point[0] - camera.eye[0], marker.point[1] - camera.eye[1], marker.point[2] - camera.eye[2]};
        const float depth = dot(offset, camera.forward);
        if (depth <= camera.near_plane) continue;
        const float scale = camera.height / (2.0F * depth * camera.tangent);
        const float dx = camera.width * 0.5F + dot(offset, camera.right) * scale - x;
        const float dy = camera.height * 0.5F - dot(offset, camera.up) * scale - y;
        const float distance = dx * dx + dy * dy;
        if (distance < nearest || (found && distance == nearest && marker.fleet < *best)) {
            nearest = distance; best = marker.fleet; found = true;
        }
    }
    return best;
}

} // namespace eawr::viewer::galactic
