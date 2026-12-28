#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

// BML-06 (docs/behaviour/batch-mesh-light.md): a see-through prop is sorted with the middle of its merged object. The engine sorts by
// the distance from the camera to the middle of the box an object has, less a fixed amount per object. So a prop gets a box with that
// middle and its place in the group as the amount, once, and nothing is sent while the camera moves.
namespace eawr::presentation::godot_backend::sort_box {

struct Box final {
    std::array<float, 3> low{}, high{};
};

// The smallest box around `mesh` that has its middle at `middle`: the engine must still find the object wherever it shows.
[[nodiscard]] inline Box around(const Box& mesh, const std::array<float, 3>& middle) noexcept {
    Box result;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const float reach = std::max(std::abs(mesh.low[axis] - middle[axis]), std::abs(mesh.high[axis] - middle[axis]));
        result.low[axis] = middle[axis] - reach;
        result.high[axis] = middle[axis] + reach;
    }
    return result;
}

// A later member of the group counts as nearer by this much, so it is drawn later. The step is far above the rounding of the
// distances on the largest maps, and all steps of a usual group together are less than a unit.
inline constexpr float step = 1.0F / 64.0F;

} // namespace eawr::presentation::godot_backend::sort_box
