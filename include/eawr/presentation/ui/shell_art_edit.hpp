#pragma once

#include "eawr/data/ui/shell_anchors.hpp"

#include <span>
#include <vector>

// Cutting a HUD shell's textured triangles (shell units, y up), with the texture coordinates kept: the parts outside a
// set of holes, or the part inside one rectangle moved elsewhere. Engine-free; presentation only. The galactic build
// tray uses it to leave out the bar plate beyond a narrowed tray and to carry the art under the controls that ride on it
// (docs/ui/galactic-build-tray.md, GBT-18).
namespace eawr::presentation::ui {

struct ShellRect final {
    float x0{}, y0{}, x1{}, y1{};  // x0 < x1, y0 < y1
    [[nodiscard]] bool contains(const float x, const float y) const noexcept {
        return x >= x0 && x <= x1 && y >= y0 && y <= y1;
    }
    friend bool operator==(const ShellRect&, const ShellRect&) = default;
};

// The triangles of `triangles` with every part inside any of `holes` cut away.
[[nodiscard]] std::vector<data::ui::ShellTriangle> outside_rects(std::span<const data::ui::ShellTriangle> triangles,
    std::span<const ShellRect> holes);

// The part of `triangles` inside `rect`, moved by (`dx`, `dy`) shell units.
[[nodiscard]] std::vector<data::ui::ShellTriangle> inside_rect(std::span<const data::ui::ShellTriangle> triangles,
    const ShellRect& rect, float dx, float dy);

} // namespace eawr::presentation::ui
