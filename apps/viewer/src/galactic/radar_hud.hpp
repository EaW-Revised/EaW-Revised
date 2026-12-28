#pragma once

#include "map_input.hpp"
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <array>
#include <functional>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {
// Main-viewport GUI admission owns every pointer event on the radar; accepted
// clicks call the existing map-input/camera intent, never a simulation object.
class EawrGalacticRadar final : public godot::Control {
    GDCLASS(EawrGalacticRadar, godot::Control)
public:
    EawrGalacticRadar();
    using Click = std::function<bool(eawr::viewer::galactic::PointerPoint, float, float)>;
    void set_actions(Click click, std::function<void(bool)> wheel, std::function<void(bool)> release);
    void set_enabled(bool enabled) { enabled_ = enabled; }
    // HCB-66: the pointer lands on the radar's shell mesh, three corners a triangle in fractions of this control's size;
    // empty keeps the whole rectangle.
    void set_hit_mesh(std::vector<std::array<float, 2>> mesh) { hit_mesh_ = std::move(mesh); }
    // Whether a point of the canvas is on the radar: the one answer for clicks, drags and the panels that give way to it.
    [[nodiscard]] bool covers(const godot::Vector2& point) const;
    bool _has_point(const godot::Vector2& point) const override;
    void _gui_input(const godot::Ref<godot::InputEvent>& event) override;
protected:
    static void _bind_methods() {}
private:
    Click click_;
    std::function<void(bool)> wheel_;
    std::function<void(bool)> release_;
    std::vector<std::array<float, 2>> hit_mesh_;
    bool enabled_{true};
};
} // namespace eawr::presentation::godot_backend
