#pragma once

#include <cmath>
#include <cstdint>
#include <string>

namespace eawr::presentation::ui {

// Debug aid (#8454): "height stalks". A thin line from each unit down (or up) to the battle plane
// Z = 0 with a small Z label, drawn by the viewer only when `--eawr-debug-height-stalks` is passed.
// Presentation only: it reads the presented unit positions and never touches the sim, commands or
// replay data. Engine-free helpers so the text and the colour side are unit tested.

enum class HeightStalkSide : std::uint8_t { on_plane, above, below };

// Units within this many world units of Z = 0 count as on the plane (no label, grey stalk).
inline constexpr float height_stalk_plane_tolerance = 10.0F;
// Hard cap on stalks drawn in one frame (the nearest in the unit list order win).
inline constexpr std::uint32_t height_stalk_max = 1024;
inline constexpr std::uint32_t height_stalk_max_labels = 160;

[[nodiscard]] inline HeightStalkSide height_stalk_side(const float z) noexcept {
    if (std::fabs(z) < height_stalk_plane_tolerance) return HeightStalkSide::on_plane;
    return z > 0.0F ? HeightStalkSide::above : HeightStalkSide::below;
}

// "Z +119", "Z -785": whole units, always signed.
[[nodiscard]] inline std::string height_stalk_label(const float z) {
    const auto rounded = static_cast<long long>(std::llround(z));
    return std::string("Z ") + (rounded >= 0 ? "+" : "") + std::to_string(rounded);
}

} // namespace eawr::presentation::ui
