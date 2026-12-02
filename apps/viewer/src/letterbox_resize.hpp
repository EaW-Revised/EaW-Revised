#pragma once

#include "root_resize_settle.hpp"
#include "ui/kit.hpp"

#include <godot_cpp/classes/canvas_item.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <cstdint>

// #9087: fit_letterbox_canvas for a menu canvas whose text is rasterised at its drawn scale. A window drag gives a
// new scale on every frame, and each new scale rasterised all of the canvas's glyphs again into new atlas textures
// (on the GTX 970 with vsync off the main menu lost the Vulkan device a few frames into a drag, in the UI pass).
// While the drag lasts (root_resize_settling()) the canvas keeps following the window, but its text is held at the
// viewport's own level and drawn stretched; when the drag settles it is rasterised once at the final scale.
// Main thread, once per frame, in place of fit_letterbox_canvas.
namespace eawr::presentation::godot_backend {

[[nodiscard]] inline LetterboxLayout fit_letterbox_canvas_during_resize(godot::Control& canvas,
    const godot::Vector2& viewport, const godot::Vector2& reference) {
    // The held canvas keeps the mode it had before the drag, to restore when the drag settles.
    constexpr const char* held_mode = "eawr_text_held_mode";
    const auto step = text_hold_step(root_resize_settling(), canvas.has_meta(held_mode));
    if (step == TextHoldStep::hold) {
        canvas.set_meta(held_mode, static_cast<std::int64_t>(canvas.get_oversampling_with_scale()));
        canvas.set_oversampling_with_scale(godot::CanvasItem::OVERSAMPLING_WITH_SCALE_DISABLED);
    }
    // Held, the scale still follows the window; the text oversampling refresh inside keeps the held mode.
    const LetterboxLayout layout = fit_letterbox_canvas(canvas, viewport, reference);
    if (step == TextHoldStep::release) {
        const auto mode = static_cast<godot::CanvasItem::OversamplingWithScale>(
            static_cast<std::int64_t>(canvas.get_meta(held_mode)));
        canvas.remove_meta(held_mode);
        // Switching the mode back recomputes the level of the canvas and its descendants from the settled transform.
        canvas.set_oversampling_with_scale(mode);
    }
    return layout;
}

} // namespace eawr::presentation::godot_backend
