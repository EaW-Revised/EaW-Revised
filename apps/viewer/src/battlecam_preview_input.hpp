#pragma once

// #9895: how the C-key unit preview turns pointer motion into its orbit (azimuth and elevation, degrees).
//
// The preview's eye stands on a sphere around the subject. The orbit angles are measured in the subject's own frame
// (BCAM-19: preview_offset, turned by the subject's model-to-world rotation), but the picture is always drawn with the
// world's up as the view's up. A subject that is banked, rolled over or on its side therefore has its orbit axes turned
// against the screen: with the plain mapping (pointer right = azimuth up, pointer up = elevation up) the same pointer
// motion moves the eye left instead of right on a ship that is upside down, and up and down swap with left and right on a
// ship that lies on its side. The step below maps the pointer by what the player sees: pointer right moves the eye to the
// view's right, pointer up moves it up on the screen, whatever the subject's attitude. For a subject that stands level it
// is the plain mapping exactly. Project rule BCAM-32 (docs/behaviour/tactical-camera-input.md): an input mapping of ours, not a
// captured retail fact.
//
// Two retail rules sit in front of that mapping (BCAM-33, debug build 2026-12-08): one pointer event moves ONE axis only (the larger one:
// horizontal at least vertical turns the azimuth, otherwise the elevation changes), and the elevation is limited to -80..80 degrees.
// The dominant axis is chosen on the screen axes, before the screen-direction mapping, so a rolled subject gets the same rule: the
// mapping then turns that one screen axis into whatever mix of azimuth and elevation moves the eye that way on the screen.
//
// Engine-free: no Godot, no simulation headers.

#include "battlecam_shots.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace eawr::presentation::godot_backend {

// The pointer's turn rate: BCAM-19 gives no measured value ("provisional"), kept from the first implementation.
inline constexpr float preview_pointer_degrees_per_pixel = 0.25F;

// The elevation limit of the preview, degrees either side of the level (retail BCAM-33; the free camera's -89..89 is another rule).
inline constexpr float preview_elevation_limit_degrees = 80.0F;

[[nodiscard]] inline float preview_clamp_elevation(const float elevation) noexcept {
    return std::fmax(-preview_elevation_limit_degrees, std::fmin(preview_elevation_limit_degrees, elevation));
}

// Retail's one-axis rule for a pointer event: the larger screen axis keeps its motion and the other one is dropped; a tie goes to the
// horizontal axis (the azimuth).
struct PreviewPointerAxes final {
    float dx{}, dy{};
};

[[nodiscard]] inline PreviewPointerAxes preview_dominant_axis(const float dx, const float dy) noexcept {
    return std::fabs(dx) >= std::fabs(dy) ? PreviewPointerAxes{dx, 0.0F} : PreviewPointerAxes{0.0F, dy};
}

using PreviewRotation = std::array<std::array<float, 3>, 3>; // the subject's model-to-world rotation, SOURCE space (z up)

struct PreviewPointerStep final {
    float azimuth{}, elevation{}; // degrees to add to the preview's azimuth and elevation
};

// Looking within about 2.9 degrees of the world's vertical there is no screen right and the plain mapping is used. The gate has a band so
// a subject hovering at its edge does not flip between the two mappings: the plain mapping is taken at or below `preview_vertical_enter`
// (the length of view x up) and held until the length passes `preview_vertical_leave` (about 4.6 degrees).
inline constexpr float preview_vertical_enter = 0.05F;
inline constexpr float preview_vertical_leave = 0.08F;

// `pointer_dx` is the pointer's motion to the right and `pointer_dy` its motion down, in pixels (the pointer event's relative motion);
// only the larger of the two is used (preview_dominant_axis).
// `rotation` is the subject's rotation the preview turns its offset by (the same one `preview_offset` is rotated with).
// `plain_held` is the caller's memory of the near-vertical gate between steps (false before the first one).
[[nodiscard]] inline PreviewPointerStep preview_pointer_step(const PreviewRotation& rotation, const float azimuth,
    const float elevation, const float pointer_dx, const float pointer_dy, bool& plain_held) noexcept {
    // A pointer move or an orbit that is not a number turns nothing: a NaN here would live in the preview's angles for good.
    if (!std::isfinite(pointer_dx) || !std::isfinite(pointer_dy) || !std::isfinite(azimuth) || !std::isfinite(elevation)) return {};
    const auto [dx, dy] = preview_dominant_axis(pointer_dx, pointer_dy);
    constexpr float radians = std::numbers::pi_v<float> / 180.0F;
    const PreviewPointerStep plain{dx * preview_pointer_degrees_per_pixel, -dy * preview_pointer_degrees_per_pixel};
    const float a = azimuth * radians, e = elevation * radians;
    const auto turn = [&rotation](const std::array<float, 3>& v) {
        std::array<float, 3> out{};
        for (std::size_t row = 0; row < 3; ++row)
            for (std::size_t col = 0; col < 3; ++col) out[row] += rotation[row][col] * v[col];
        return out;
    };
    const auto cross = [](const std::array<float, 3>& l, const std::array<float, 3>& r) {
        return std::array<float, 3>{l[1] * r[2] - l[2] * r[1], l[2] * r[0] - l[0] * r[2], l[0] * r[1] - l[1] * r[0]};
    };
    const auto dot = [](const std::array<float, 3>& l, const std::array<float, 3>& r) { return l[0] * r[0] + l[1] * r[1] + l[2] * r[2]; };
    // The matrix the preview turns its offset by carries the subject's placement scale (a uniform factor, 0.5 and 0.7 for ships on the
    // rig): only the directions count here, so every turned vector is brought back to length 1.
    const auto unit = [&dot](std::array<float, 3> v) {
        const float length = std::sqrt(dot(v, v));
        if (length > 1.0e-6F) for (float& c : v) c /= length;
        return v;
    };
    // The unit directions the eye moves in when the azimuth, and when the elevation, grows (in the subject's frame, then in
    // the world), and the view direction (eye to subject).
    const auto azimuth_direction = unit(turn({std::cos(a), std::sin(a), 0.0F}));
    const auto elevation_direction = unit(turn({-std::sin(e) * std::sin(a), std::sin(e) * std::cos(a), std::cos(e)}));
    const auto offset = preview_offset(1.0F, azimuth, elevation);
    const auto towards_eye = unit(turn({offset[0], offset[1], offset[2]}));
    const std::array<float, 3> view{-towards_eye[0], -towards_eye[1], -towards_eye[2]};
    // The picture is drawn with the world's up (+z, SOURCE space) as the view's up: screen right = view x up, screen up = right x view.
    const auto right_raw = cross(view, {0.0F, 0.0F, 1.0F});
    const float right_length = std::sqrt(dot(right_raw, right_raw));
    // Looking along the world's vertical there is no screen right: keep the plain mapping there (with the band, see above).
    if (!std::isfinite(right_length)) return plain;
    plain_held = right_length <= (plain_held ? preview_vertical_leave : preview_vertical_enter);
    if (plain_held) return plain;
    const std::array<float, 3> right{right_raw[0] / right_length, right_raw[1] / right_length, right_raw[2] / right_length};
    const auto up = cross(right, view);
    // Pointer right and pointer up, as the eye's wanted screen motion, projected on the two orbit directions.
    const float screen_right = dx, screen_up = -dy;
    const PreviewPointerStep mapped{
        preview_pointer_degrees_per_pixel * (screen_right * dot(azimuth_direction, right) + screen_up * dot(azimuth_direction, up)),
        preview_pointer_degrees_per_pixel * (screen_right * dot(elevation_direction, right) + screen_up * dot(elevation_direction, up))};
    // A subject whose rotation is not a number (or a degenerate one) falls back to the plain mapping, never to a NaN orbit.
    return std::isfinite(mapped.azimuth) && std::isfinite(mapped.elevation) ? mapped : plain;
}

// The same step without the gate's memory: a fresh gate (not held) at every call.
[[nodiscard]] inline PreviewPointerStep preview_pointer_step(const PreviewRotation& rotation, const float azimuth,
    const float elevation, const float dx, const float dy) noexcept {
    bool plain_held = false;
    return preview_pointer_step(rotation, azimuth, elevation, dx, dy, plain_held);
}

} // namespace eawr::presentation::godot_backend
