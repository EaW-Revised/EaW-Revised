#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace eawr::presentation::ui {

// Debug aid (#8454): "height stalks". A thin line from each unit down (or up) to the battle plane
// Z = 0 with a small Z label, drawn by the viewer only when `--eawr-debug-height-stalks` is passed.
// Presentation only: it reads the presented unit positions and never touches the sim, commands or
// replay data. Engine-free helpers so the text and the colour side are unit tested.

enum class HeightStalkSide : std::uint8_t { on_plane, above, below };

// The battle plane: orders in space are given on Z = 0 (docs/behaviour/foc-battle-selection.md P-3).
inline constexpr float height_stalk_plane_z = 0.0F;
// Units within this many world units of the plane count as on the plane (no label, grey stalk).
inline constexpr float height_stalk_plane_tolerance = 10.0F;
// Hard cap on stalks drawn in one frame (the nearest in the unit list order win).
inline constexpr std::uint32_t height_stalk_max = 1024;
inline constexpr std::uint32_t height_stalk_max_labels = 160;

[[nodiscard]] inline HeightStalkSide height_stalk_side(const float z) noexcept {
    const float height = z - height_stalk_plane_z;
    if (std::fabs(height) < height_stalk_plane_tolerance) return HeightStalkSide::on_plane;
    return height > 0.0F ? HeightStalkSide::above : HeightStalkSide::below;
}

// One stalk in world space: from the unit to the point of the battle plane with the same X and Y.
struct HeightStalk {
    std::array<float, 3> top{};
    std::array<float, 3> foot{};
    HeightStalkSide side{HeightStalkSide::on_plane};
};
[[nodiscard]] inline HeightStalk height_stalk(const std::array<float, 3>& position) noexcept {
    return {position, {position[0], position[1], height_stalk_plane_z}, height_stalk_side(position[2])};
}

// A unit the battle has but the viewer does not show: hidden by a script's Hide(true), or without a drawn model.
enum class HeightStalkMark : std::uint8_t { none, script_hidden, not_drawn };

// "Z +119", "Z -785": whole units, always signed.
[[nodiscard]] inline std::string height_stalk_label(const float z) {
    const auto rounded = static_cast<long long>(std::llround(z));
    return std::string("Z ") + (rounded >= 0 ? "+" : "") + std::to_string(rounded);
}

// "#4012 Type Z +119 [hidden]": the entity id, its type's name when known, the height, and the mark when there is one.
[[nodiscard]] inline std::string height_stalk_label(const float z, const std::uint64_t entity, const std::string_view type,
                                                    const HeightStalkMark mark) {
    std::string text = "#" + std::to_string(entity) + " ";
    if (!type.empty()) text.append(type).push_back(' ');
    text += height_stalk_label(z);
    if (mark == HeightStalkMark::script_hidden) text += " [hidden]";
    if (mark == HeightStalkMark::not_drawn) text += " [not drawn]";
    return text;
}

// Units on the plane stay unlabelled, so a full battle stays readable; a marked unit is always named, there is no model to see.
[[nodiscard]] constexpr bool height_stalk_labelled(const HeightStalkSide side, const HeightStalkMark mark) noexcept {
    return side != HeightStalkSide::on_plane || mark != HeightStalkMark::none;
}

} // namespace eawr::presentation::ui
