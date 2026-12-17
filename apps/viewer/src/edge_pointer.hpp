#pragma once

#include "eawr/presentation/ui/input_routing.hpp"
#include <algorithm>
#include <cmath>
#include <optional>

namespace eawr::presentation::godot_backend {

enum class PointerWindowMode { windowed, fullscreen, exclusive_fullscreen };

[[nodiscard]] inline bool pointer_confined(const PointerWindowMode mode, const bool focused,
    const bool minimized, const bool blocked) noexcept {
    return mode != PointerWindowMode::windowed && focused && !minimized && !blocked;
}

// macOS slides the Dock in at the bottom edge even when a full-screen program asks for it to be hidden. A window above the Dock's level
// covers it. Only while the game is in front: another program must be able to show itself.
[[nodiscard]] inline bool window_above_dock(const PointerWindowMode mode, const bool focused) noexcept {
    return mode == PointerWindowMode::exclusive_fullscreen && focused;
}

struct PointerPixel {
    int x{};
    int y{};
    bool operator==(const PointerPixel&) const = default;
};

// Where a confined pointer that left the window goes back to; nothing while it is inside. macOS cuts the fraction off every position
// a program gives the pointer, so one placed on every move can drift up and left: it is only placed once it is really outside.
// The margin covers the last row and column, which macOS can report as the window's full size.
[[nodiscard]] inline std::optional<PointerPixel> pointer_return(const bool confined, const PointerPixel pointer,
    const PointerPixel window) noexcept {
    constexpr int margin = 4;
    if (!confined || window.x <= 0 || window.y <= 0) return std::nullopt;
    if (pointer.x >= -margin && pointer.y >= -margin && pointer.x <= window.x + margin && pointer.y <= window.y + margin)
        return std::nullopt;
    return PointerPixel{std::clamp(pointer.x, 0, window.x - 1), std::clamp(pointer.y, 0, window.y - 1)};
}

[[nodiscard]] inline bool preview_pointer_captured(const bool preview, const bool focused,
    const bool minimized, const bool blocked) noexcept {
    return preview && focused && !minimized && !blocked;
}

[[nodiscard]] inline bool map_pointer_feed_allowed(const presentation::ui::PointerFeedState& feed,
    const bool focused, const bool menu_open, const bool blocked) noexcept {
    return focused && !menu_open && !blocked && presentation::ui::world_feeds_pointer_position(feed);
}

[[nodiscard]] inline bool galactic_pointer_feed_allowed(const bool world_allowed, const bool focused,
    const bool minimized, const bool modal_open) noexcept {
    return world_allowed && focused && !minimized && !modal_open;
}

template <typename Sample, typename Clear>
inline void route_pointer_sample(const bool allowed, const float x, const float y, Sample sample, Clear clear) {
    if (allowed && std::isfinite(x) && std::isfinite(y)) sample(x, y);
    else clear();
}

} // namespace eawr::presentation::godot_backend
