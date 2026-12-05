#pragma once

#include "galaxy_view.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <string_view>

namespace eawr::viewer::galactic {

// WGP-02b: the game starts each object's light scale at white and multiplies its alpha by a fade of the camera's distance to the
// object's origin, unless the object's type sets Exclude_From_Distance_Fade. In galactic mode the fade is
// smoothstep(0, E / 2, d) * 0.9 + 0.1 where E is the length of the half-extent vector of the model's world bounding box and d is the
// eye-to-origin distance minus the near depth of the camera that renders the object's scene. The smoothstep is 0 at or below its
// lower edge, 1 at or above its upper edge and t * t * (3 - 2t) between.
[[nodiscard]] inline float distance_fade_smooth_step(const float low, const float high, const float value) noexcept {
    if (!(low < value)) return 0.0F;
    if (!(value < high)) return 1.0F;
    const float t = (value - low) / (high - low);
    return t * t * (3.0F - t * 2.0F);
}

// `half_extent` is the half-extent of the model's world bounding box (the model's bounds scaled by the object's scale). A model with
// no finite extent is never faded.
[[nodiscard]] inline float galactic_distance_fade(const Vec3& eye, const Vec3& origin, const float near_plane,
    const std::array<float, 3>& half_extent) noexcept {
    const float extent = std::sqrt(half_extent[0] * half_extent[0] + half_extent[1] * half_extent[1]
        + half_extent[2] * half_extent[2]);
    if (!std::isfinite(extent) || !(extent > 0.0F)) return 1.0F;
    const float dx = eye.x - origin.x, dy = eye.y - origin.y, dz = eye.z - origin.z;
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz) - near_plane;
    return distance_fade_smooth_step(0.0F, extent * 0.5F, distance) * 0.9F + 0.1F;
}

// The near depth of the pass that renders a layer: the nonworld passes use 10 (WGP-01a), the world scene the camera's own.
[[nodiscard]] inline float scene_near_plane(const std::size_t layer, const float camera_near) noexcept {
    return layer == 0 ? camera_near : 10.0F;
}

// How a surface takes the fade alpha: the additive programs draw their colour times the light-scale RGB and alpha (A-04), so the fade
// scales that colour (carried on the light scale, over any tint the object already has); the shield program takes it through its own
// distance-fade channel (the tactical scene's shield light scales stay as they were); every other surface blends with its alpha
// multiplied by the fade (carried as the unit opacity).
enum class DistanceFadeSurface { alpha, additive, shield };

[[nodiscard]] inline DistanceFadeSurface distance_fade_surface_kind(const std::string_view shader) noexcept {
    const auto has = [&](const std::string_view needle) {
        for (std::size_t i = 0; i + needle.size() <= shader.size(); ++i) {
            bool same = true;
            for (std::size_t j = 0; j < needle.size() && same; ++j) {
                char c = shader[i + j];
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                same = c == needle[j];
            }
            if (same) return true;
        }
        return false;
    };
    if (has("shield")) return DistanceFadeSurface::shield;
    return has("additive") ? DistanceFadeSurface::additive : DistanceFadeSurface::alpha;
}

} // namespace eawr::viewer::galactic
