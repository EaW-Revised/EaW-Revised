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
// CU-03 (owner decision): the pointer art's scale for a viewport, the HUD's reference scale but never below the art's own size.
[[nodiscard]] double cursor_scale(std::uint32_t width, std::uint32_t height) noexcept;
// CU-02: wall time since this pointer was installed; no simulation clock.
[[nodiscard]] std::size_t cursor_frame(double seconds, std::uint32_t delay, std::size_t frames) noexcept;
}
