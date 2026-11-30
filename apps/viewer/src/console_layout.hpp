#pragma once

namespace eawr::presentation::godot_backend {

constexpr float console_width_fraction = 0.5F;

[[nodiscard]] constexpr float console_width(float window_width, float window_height) noexcept {
    if (window_width <= 0.0F || window_height <= 0.0F) return 0.0F;
    const float cap = window_height * (16.0F / 9.0F) * console_width_fraction;
    return window_width < cap ? window_width : cap;
}

} // namespace eawr::presentation::godot_backend
