#pragma once

#include "../camera_input.hpp"

#include <cmath>

// #9286: when a galaxy right press is a fleet order. Header only and engine-free so a test reads the same rule the input handler
// applies.
//
// WGUI-139: the default mapping uses right-drag scroll only when the saved right-button scroll setting is on. The alternate
// mapping admits right-drag scrolling independently of that switch. Other galaxy mouse-switch behavior remains unverified.
namespace eawr::viewer::galactic {

[[nodiscard]] constexpr bool right_drag_scrolls(bool pressed, bool overview, bool alternate_mouse,
                                                bool right_button_scroll) noexcept {
    return pressed && overview && (alternate_mouse || right_button_scroll);
}

// A right click orders a fleet at the RELEASE: the press arms it, a travel past the click threshold (the one the middle-click reset
// reads) or any other button disarms it, so a right drag or a chord never orders. Engine-free for the tests.
class RightClick final {
public:
    void press(const bool order_possible) noexcept {
        armed_ = order_possible;
        x_ = y_ = 0.0F;
    }
    // The pointer's travel since the last call, in viewport fractions.
    void moved(const float fx, const float fy) noexcept {
        if (!armed_) return;
        x_ += fx;
        y_ += fy;
        if (std::hypot(x_, y_) > camera_input::click_travel_screen_fraction) armed_ = false;
    }
    void cancel() noexcept { armed_ = false; }
    // The release: true when it is a click that orders.
    [[nodiscard]] bool release() noexcept {
        const bool order = armed_;
        armed_ = false;
        return order;
    }
    [[nodiscard]] bool armed() const noexcept { return armed_; }

private:
    bool armed_{};
    float x_{}, y_{};
};

} // namespace eawr::viewer::galactic
