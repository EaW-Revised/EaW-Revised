#pragma once

#include "edge_pointer.hpp"
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/window.hpp>

namespace eawr::presentation::godot_backend {

[[nodiscard]] inline PointerWindowMode pointer_window_mode(const godot::DisplayServer::WindowMode mode) noexcept {
    if (mode == godot::DisplayServer::WINDOW_MODE_FULLSCREEN) return PointerWindowMode::fullscreen;
    if (mode == godot::DisplayServer::WINDOW_MODE_EXCLUSIVE_FULLSCREEN) return PointerWindowMode::exclusive_fullscreen;
    return PointerWindowMode::windowed;
}

// The engine confines the pointer on macOS by placing it on every move (see pointer_return). There it stays free and
// keep_pointer_inside brings it back from another display.
#ifdef __APPLE__
inline constexpr godot::Input::MouseMode confined_mouse_mode = godot::Input::MOUSE_MODE_VISIBLE;
#else
inline constexpr godot::Input::MouseMode confined_mouse_mode = godot::Input::MOUSE_MODE_CONFINED;
#endif

inline void keep_pointer_inside(godot::DisplayServer& display, godot::Input& input, const bool confined) {
    if constexpr (confined_mouse_mode != godot::Input::MOUSE_MODE_CONFINED) {
        if (!confined) return;
        const godot::Vector2i at = display.mouse_get_position() - display.window_get_position();
        const godot::Vector2i size = display.window_get_size();
        if (const auto back = pointer_return(confined, {at.x, at.y}, {size.x, size.y}))
            input.warp_mouse(godot::Vector2(static_cast<float>(back->x), static_cast<float>(back->y)));
    }
}

// Every frame: puts the full-screen window above the Dock while the game is in front, and back. Does nothing outside macOS.
void cover_dock();

// DisplayServer reports desktop pixels; input and camera use viewport coordinates.
[[nodiscard]] inline godot::Vector2 polled_pointer(godot::Node3D& host) {
    const godot::Vector2i desktop = godot::DisplayServer::get_singleton()->mouse_get_position();
    const godot::Vector2i origin = host.get_window()->get_position();
    return host.get_viewport()->get_final_transform().affine_inverse().xform(godot::Vector2(desktop - origin));
}

} // namespace eawr::presentation::godot_backend
