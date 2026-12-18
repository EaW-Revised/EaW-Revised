#pragma once

#include <array>
#include <cstddef>
#include <span>

namespace eawr::presentation::ui {

// Whether (x, y) lies on a flat triangle list (three corners each, either winding, edges included). A shell button takes
// the pointer on its mesh, not on the mesh's bounding rectangle: the droid help mesh is L-shaped, so its rectangle also
// covers the button beside it (HCB-66). A triangle without area takes nothing.
[[nodiscard]] inline bool triangle_list_contains(const std::span<const std::array<float, 2>> corners, const float x,
                                                 const float y) noexcept {
    const auto side = [x, y](const std::array<float, 2>& a, const std::array<float, 2>& b) noexcept {
        return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]);
    };
    for (std::size_t i = 0; i + 2 < corners.size(); i += 3) {
        const auto& a = corners[i];
        const auto& b = corners[i + 1];
        const auto& c = corners[i + 2];
        if ((b[0] - a[0]) * (c[1] - a[1]) == (b[1] - a[1]) * (c[0] - a[0])) continue;
        const float ab = side(a, b), bc = side(b, c), ca = side(c, a);
        if ((ab >= 0 && bc >= 0 && ca >= 0) || (ab <= 0 && bc <= 0 && ca <= 0)) return true;
    }
    return false;
}

} // namespace eawr::presentation::ui
