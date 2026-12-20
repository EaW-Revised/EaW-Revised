#pragma once

// WSPL-12: the tiling of the SUPER_LASER's segmented line.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace eawr::presentation::godot_backend::laser_line {

// One stretch of the line, in world distance from the muzzle, and the texture U at its two ends (0..1).
struct Tile {
    float from{}, to{}, u_from{}, u_to{};
};

// A resource guard against malformed mod data (a hair-thin line over a long range), not a retail limit.
inline constexpr std::size_t max_tiles = 4096;

// U counts the distance along the line in line widths, so one copy of the texture covers one width of length.
// Each logical frame moves U on by one `frames`-th of a copy (Num_Anim_Frames; 0: no animation). The line is cut
// wherever U reaches a whole number; the emitter's sampler wraps, so the copies join (WSPL-15).
[[nodiscard]] inline std::vector<Tile> tiles(const float length, const float width, const std::uint64_t frame,
                                             const std::int32_t frames) {
    std::vector<Tile> result;
    if (!(length > 0.0F) || !(width > 0.0F) || !std::isfinite(length) || !std::isfinite(width)) return result;
    const float offset = frames > 0
        ? static_cast<float>(frame % static_cast<std::uint64_t>(frames)) / static_cast<float>(frames) : 0.0F;
    float from = 0.0F;
    float u = offset;
    while (from < length && result.size() < max_tiles) {
        const float to = std::min(length, from + (1.0F - u) * width);
        if (!(to > from)) break;
        const float end = to < length ? 1.0F : u + (to - from) / width;
        result.push_back({from, to, u, end});
        from = to;
        u = 0.0F;
    }
    return result;
}

} // namespace eawr::presentation::godot_backend::laser_line
