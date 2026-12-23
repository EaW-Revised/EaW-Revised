#include "eawr/presentation/ui/cursors.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include <algorithm>
#include <cmath>

namespace eawr::presentation::ui {
std::string_view battle_cursor(const CursorInput& input) noexcept {
    if (input.dragging) return "POINTER_DRAG_SELECT_MODE";
    if (input.camera_pan) return "POINTER_MAP_SCROLLING_MODE";
    if (input.camera_rotate) return "POINTER_MAP_ROTATING_MODE";
    // CU-13/CU-14: over the HUD, targeting keeps its own pointer; otherwise the command bar's pointer comes first.
    if (!input.hud || (!input.special_weapon && input.ability == CursorTarget::none)) {
        if (input.locked) return "POINTER_WAIT";
        if (input.grabbing) return "POINTER_GRABBING";
        if (input.can_grab) return "POINTER_CAN_GRAB";
    }
    if (input.hud) return "POINTER_NORMAL";
    // WSW-15/31: the target action selects the cursor independently of weapon index.
    if (input.special_weapon) {
        if (!input.special_weapon_valid) return "POINTER_ATTACK_WITH_SPECIAL_WEAPON_INVALID";
        switch (*input.special_weapon) {
        case 0: return "POINTER_ATTACK_WITH_SPECIAL_WEAPON_0";
        case 1: return "POINTER_ATTACK_WITH_SPECIAL_WEAPON_1";
        case 2: return "POINTER_ATTACK_WITH_SPECIAL_WEAPON_2";
        default: return "POINTER_ATTACK_WITH_SPECIAL_WEAPON_INVALID";
        }
    }
    if (input.mode == OrderMode::waypoint) return input.passable ? "POINTER_WAYPOINT_PLACEMENT" : "POINTER_CANT_MOVE";
    if (input.mode == OrderMode::attack) return input.passable && input.hostile && input.own_selection
        ? "POINTER_ATTACK_ONLY_MODE_UNIT_TARGETED" : "POINTER_ATTACK_ONLY_MODE_NO_UNIT_TARGETED";
    if (input.mode == OrderMode::move) return input.passable
        ? "POINTER_MOVE_ONLY_MODE_PASSABLE_TARGETED" : "POINTER_MOVE_ONLY_MODE_NO_PASSABLE_TARGETED";
    if (!input.passable) return "POINTER_CANT_MOVE";
    switch (input.ability) {
    case CursorTarget::enemy: return input.ability_valid ? "POINTER_TARGET_SPECIAL_ABILITY_TO_ENEMY_OBJECT"
        : "POINTER_TARGET_SPECIAL_ABILITY_TO_ENEMY_OBJECT_INVALID";
    case CursorTarget::friendly: return input.ability_valid ? "POINTER_TARGET_SPECIAL_ABILITY_TO_FRIENDLY_OBJECT"
        : "POINTER_TARGET_SPECIAL_ABILITY_TO_FRIENDLY_OBJECT_INVALID";
    case CursorTarget::terrain: return input.ability_valid ? "POINTER_TARGET_SPECIAL_ABILITY_TO_PASSABLE_TERRAIN"
        : "POINTER_TARGET_SPECIAL_ABILITY_TO_PASSABLE_TERRAIN_INVALID";
    case CursorTarget::space_position: return input.ability_valid ? "POINTER_TARGET_SPECIAL_ABILITY_TO_SPACE_POSITION"
        : "POINTER_TARGET_SPECIAL_ABILITY_TO_SPACE_POSITION_INVALID";
    case CursorTarget::none: break;
    }
    if (input.placing) return input.placement_valid ? "POINTER_REINFORCEMENTS_LANDING_POINT" : "POINTER_CANT_MOVE";
    if (input.repair) return "POINTER_REPAIR_HARDPOINT";
    if (!input.ctrl && !input.alt && input.mode == OrderMode::none) {
        if (input.garrison_out) return "POINTER_GARRISON_OUT";
        if (input.garrison_in) return "POINTER_GARRISON_IN";
    }
    if (input.own_selection && input.hostile) return "POINTER_ATTACK";
    if ((input.selectable || input.movable_selection) && (input.mode == OrderMode::guard || (input.ctrl && input.alt)))
        return "POINTER_GUARD";
    if (input.selectable) return "POINTER_SELECT";
    if (!input.movable_selection) return "POINTER_NORMAL";
    if (input.alt) return "POINTER_WAYPOINT_PLACEMENT";
    if (input.ctrl || input.mode == OrderMode::attack_move) return "POINTER_ATTACK_MOVE";
    return "POINTER_MOVE";
}
void CursorHistory::record(const std::uint64_t frame, const std::string_view id, const std::string_view hover) {
    if (id_ == id && hover_ == hover) return;
    if (samples_.size() < 256) samples_.push_back({frame, std::string(id), std::string(hover)});
    id_ = id;
    hover_ = hover;
}
double cursor_scale(const int level, const std::uint32_t width, const std::uint32_t height) noexcept {
    // CU-15: level 3 is the size the pointer had while it followed the HUD (the reference scale, never below the art's own
    // size); level 1 is the art; level 2 is the linear middle, so the three sizes are evenly spaced in pixels.
    const double top = std::max(1.0, reference_space({width, height}).scale);
    const int clamped = std::clamp(level, cursor_size_minimum, cursor_size_maximum);
    return 1.0 + (top - 1.0) * static_cast<double>(clamped - cursor_size_minimum) / static_cast<double>(cursor_size_maximum - cursor_size_minimum);
}
double cursor_fit_scale(const double scale, const int largest_side) noexcept {
    if (!std::isfinite(scale) || scale <= 0.0) return 1.0;
    return std::min(scale, 256.0 / static_cast<double>(std::max(1, largest_side)));
}
CursorPixels cursor_pixels(const int width, const int height, const int hot_x, const int hot_y, const double scale) noexcept {
    CursorPixels result;
    result.width = std::max(1, static_cast<int>(std::lround(width * scale)));
    result.height = std::max(1, static_cast<int>(std::lround(height * scale)));
    result.hot_x = std::min(static_cast<int>(std::floor(hot_x * scale)), result.width - 1);
    result.hot_y = std::min(static_cast<int>(std::floor(hot_y * scale)), result.height - 1);
    return result;
}
std::size_t cursor_frame(const double seconds, const std::uint32_t delay, const std::size_t frames) noexcept {
    if (frames < 2 || !std::isfinite(seconds) || seconds <= 0.0) return 0;
    const double period = (static_cast<double>(delay) + 1.0) * 0.016;
    return static_cast<std::size_t>(std::fmod(std::floor(seconds / period), static_cast<double>(frames)));
}
}
