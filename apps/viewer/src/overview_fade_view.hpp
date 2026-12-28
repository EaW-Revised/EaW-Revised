#pragma once

#include "eawr/presentation/ui/overview_ui.hpp"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace eawr::presentation::godot_backend {

// #848 V-5g (docs/behaviour/foc-battle-selection.md): the cross-fade of every tactical overview level
// change. request() keeps the image the viewport last drew (world, HUD and all, still the old level)
// as a GPU-side copy; each later frame draws it over the whole view at the fixed step's opacity (0.9
// down to 0.1 over nine drawn frames). The copy stays on the GPU: no readback, so a level change does
// not stall the frame. The RenderingDevice answers only on the render thread, so the copy is queued
// there, ahead of the frame that needs it, and the main thread waits for nothing. Without a
// RenderingDevice backend (the Compatibility fallback) no image is kept and the frames are only counted.
class OverviewFadeView final {
public:
    explicit OverviewFadeView(godot::Node& host);
    ~OverviewFadeView();
    OverviewFadeView(const OverviewFadeView&) = delete;
    OverviewFadeView& operator=(const OverviewFadeView&) = delete;

    // A level change, before the new level's frame draws: hold `viewport`'s last drawn image.
    void request(godot::Viewport& viewport);
    // Once per frame, before it draws: the held image's opacity for it, or hidden.
    void frame();
    [[nodiscard]] std::optional<float> opacity() const noexcept { return opacity_; }
    [[nodiscard]] std::uint64_t requests() const noexcept { return fade_.requests(); }
    // The report's "overview_fade" object.
    [[nodiscard]] std::string report_json() const;

    // What the queued render-thread work shares with the view; it can outlive the view.
    struct Held;

private:
    void lay_out();

    presentation::ui::OverviewFade fade_;
    godot::CanvasLayer* layer_{};
    // The full-view quad. A canvas item of our own, not a node: its texture changes on the render
    // thread, and a node would be told about that on the wrong thread.
    godot::RID item_;
    godot::Vector2 size_;
    bool shown_{};
    godot::Ref<godot::ShaderMaterial> material_;
    std::shared_ptr<Held> held_;
    std::optional<float> opacity_;
};

} // namespace eawr::presentation::godot_backend
