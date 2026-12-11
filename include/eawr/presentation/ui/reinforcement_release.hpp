#pragma once

#include <cstdint>

// WR-93 to WR-96 (docs/behaviour/walks/reinforcements.md): what a unit taken out of the reinforcement pool does when the
// left button is released, and what the world gestures do to a unit on the pointer. Engine free.
namespace eawr::presentation::ui {

// What the pointer is over.
enum class DropSurface : std::uint8_t {
    world,        // no HUD part
    pool_control, // the reinforcements button, the pane's close button or one of its slots
    hud,          // any other HUD part, the pane's own art included
};

enum class DropOutcome : std::uint8_t {
    deploy, // WR-15: ask for arrival at the point under the pointer
    cancel, // the unit stays in the pool and the placement ends
    hold,   // nothing is asked and the unit stays on the pointer
};

// WR-93, WR-94: a HUD part never lets the release through to the battle behind it.
[[nodiscard]] constexpr DropOutcome reinforcement_drop(const DropSurface surface) noexcept {
    switch (surface) {
    case DropSurface::world: return DropOutcome::deploy;
    case DropSurface::pool_control: return DropOutcome::cancel;
    case DropSurface::hud: break;
    }
    return DropOutcome::hold;
}

// WR-96: a right click while the pool drag is still held acts only over the battle; a HUD part keeps it.
[[nodiscard]] constexpr bool right_click_reaches_battle(const DropSurface surface) noexcept {
    return surface == DropSurface::world;
}

// WR-95, WR-96: the world gestures on a unit on the pointer (the default mouse scheme). The right release also acts while
// the pool drag is still held.
enum class HeldGesture : std::uint8_t { left_press, right_release };

[[nodiscard]] constexpr DropOutcome held_gesture(const HeldGesture gesture, const bool placement_accepted) noexcept {
    if (gesture == HeldGesture::left_press) return DropOutcome::cancel;
    return placement_accepted ? DropOutcome::deploy : DropOutcome::hold;
}

} // namespace eawr::presentation::ui
