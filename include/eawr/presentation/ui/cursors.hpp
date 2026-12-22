#pragma once
#include "eawr/presentation/ui/command_sink.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::ui {
enum class CursorTarget : std::uint8_t { none, enemy, friendly, terrain, space_position };
struct CursorInput final {
    bool dragging{};
    bool camera_pan{};
    bool camera_rotate{};
    bool hud{};
    bool own_selection{};
    bool movable_selection{};
    bool selectable{};
    bool hostile{};
    bool passable{true};
    bool placing{};
    bool placement_valid{};
    bool repair{};
    // CU-16: a click would enter the hovered garrison host, or empty the selected one.
    bool garrison_in{};
    bool garrison_out{};
    bool ctrl{};
    bool alt{};
    OrderMode mode{OrderMode::none};
    CursorTarget ability{CursorTarget::none};
    bool ability_valid{};
    std::optional<std::uint32_t> special_weapon;
    bool special_weapon_valid{};
    // CU-13/CU-14: the command bar's own pointer. `locked` is the story's control lock, `grabbing` a control being dragged,
    // `can_grab` a shown, enabled drag-and-drop control under the pointer.
    bool locked{};
    bool grabbing{};
    bool can_grab{};
};
// CU-04..11: pure resolution of already evaluated input, with no world scans.
[[nodiscard]] std::string_view battle_cursor(const CursorInput& input) noexcept;
// A modal or blocked world keeps cursor ownership during a tactical cinematic.
[[nodiscard]] constexpr bool hide_battlecam_cursor(bool active, bool world_allowed, bool modal) noexcept {
    return active && world_allowed && !modal;
}
// Retain diagnostic transitions only. Comparing an unchanged ID never constructs a string,
// including after the bounded history fills; callers may pass temporary views.
class CursorHistory final {
public:
    struct Sample { std::uint64_t frame{}; std::string id; std::string hover; };
    void record(std::uint64_t frame, std::string_view id, std::string_view hover);
    [[nodiscard]] const std::vector<Sample>& samples() const noexcept { return samples_; }
private:
    std::string id_;
    std::string hover_;
    std::vector<Sample> samples_;
};
// CU-15 (owner 2026-12-09): the player's pointer size, 1..3. Level 1 (the default) is the art's own texture pixels (CU-03),
// level 3 the size before 2026-12-08 (the HUD's reference scale, never below the art's size), level 2 halfway between them.
inline constexpr int cursor_size_minimum = 1;
inline constexpr int cursor_size_maximum = 3;
inline constexpr int cursor_size_default = 1;
// The pointer art's scale for a level and a viewport. An out-of-range level is clamped; an empty viewport is 1.
[[nodiscard]] double cursor_scale(int level, std::uint32_t width, std::uint32_t height) noexcept;
// A hardware pointer is at most 256 pixels on a side: the scale stops where the largest frame reaches it.
[[nodiscard]] double cursor_fit_scale(double scale, int largest_side) noexcept;
// One frame and its hot spot at a scale: the frame's pixels (rounded, at least 1) and the hot spot (rounded down, inside the frame).
struct CursorPixels final {
    int width{};
    int height{};
    int hot_x{};
    int hot_y{};
    friend bool operator==(const CursorPixels&, const CursorPixels&) = default;
};
[[nodiscard]] CursorPixels cursor_pixels(int width, int height, int hot_x, int hot_y, double scale) noexcept;
// CU-02: wall time since this pointer was installed; no simulation clock.
[[nodiscard]] std::size_t cursor_frame(double seconds, std::uint32_t delay, std::size_t frames) noexcept;
}
