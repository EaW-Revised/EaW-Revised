#pragma once

#include "resize_settle.hpp"

#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <algorithm>
#include <cstdint>

// #9053: while the window is being dragged to a new size, our own per-resize work waits for the drag to settle.
// The root viewport keeps following the window (its render targets and the swapchain stay Godot's: switching the
// root Window to a scaled "viewport" content mode during the drag lost the Vulkan device on NVIDIA). What waits
// is the work this code adds on top of each size: the VRAM budget probe and render-profile apply, the galaxy's
// layer SubViewport sizes, the loading screen and options page rebuilds, the battle's viewport forward. Each asks
// root_resize_settling() and skips while it is true. When the drag settles the root viewport re-emits its
// size_changed once, so every listener runs once at the final size; polled readers see the size on that frame.
namespace eawr::presentation::godot_backend {

struct RootResizeSettle final {
    ResizeSettle settle;
    std::uint64_t changes_at_start{};
};

[[nodiscard]] inline RootResizeSettle& root_resize_settle_state() noexcept {
    static RootResizeSettle state{};
    return state;
}

// True during a window drag (from the third quick size change until the window keeps one size for the quiet
// interval). Main thread only.
[[nodiscard]] inline bool root_resize_settling() noexcept { return root_resize_settle_state().settle.holding(); }

// Once per frame on the main thread, before anything reads the root viewport's size.
inline void settle_root_resize(godot::Window& window) {
    RootResizeSettle& state = root_resize_settle_state();
    const auto* time = godot::Time::get_singleton();
    if (time == nullptr) return;
    const godot::Vector2i size = window.get_size();
    const auto step = state.settle.observe({static_cast<std::uint32_t>(std::max(0, size.x)),
        static_cast<std::uint32_t>(std::max(0, size.y))}, time->get_ticks_msec());
    if (step == ResizeSettle::Step::settling) {
        state.changes_at_start = state.settle.changes();
        godot::UtilityFunctions::print("EAWR resize settle: window drag, per-resize work waits (window ", size, ")");
    } else if (step == ResizeSettle::Step::settled) {
        godot::UtilityFunctions::print("EAWR resize settle: settled at ", size, " after ",
            static_cast<int64_t>(state.settle.changes() - state.changes_at_start), " more window sizes");
        // The listeners that skipped during the drag compare against what they built last and run once now.
        static_cast<void>(window.emit_signal("size_changed"));
    }
}

} // namespace eawr::presentation::godot_backend
