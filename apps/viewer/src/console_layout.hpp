#pragma once

namespace eawr::presentation::godot_backend {

// The 25% minimum (also the original height) and 80% maximum are our presentation choices, not retail values.
[[nodiscard]] constexpr float console_height_fraction(float fraction) noexcept {
    return fraction < 0.25F ? 0.25F : (fraction > 0.8F ? 0.8F : fraction);
}

[[nodiscard]] constexpr float console_height(float window_height, float fraction) noexcept {
    return window_height > 0.0F ? window_height * console_height_fraction(fraction) : 0.0F;
}

constexpr float console_width_fraction = 0.5F;

[[nodiscard]] constexpr float console_width(float window_width, float window_height) noexcept {
    if (window_width <= 0.0F || window_height <= 0.0F) return 0.0F;
    const float cap = window_height * (16.0F / 9.0F) * console_width_fraction;
    return window_width < cap ? window_width : cap;
}

} // namespace eawr::presentation::godot_backend
