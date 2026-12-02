#pragma once

#include <cstdint>

// #9053: dragging the window edge resizes it on every frame. Each new root viewport size re-queried the VRAM budget,
// re-applied the render profile, resized the galaxy's SubViewport layers and rebuilt the loading and options screens;
// at 60+ sizes a second that stalled the GPU driver and hung the game. This decides when that work waits: a single
// resize or a resize and back (a maximise, a fullscreen switch, a test's set_size) applies at once; the third size
// change in a row, each inside the quiet interval of the one before, starts settling, and settling ends once the
// window has kept one size for the quiet interval. Our per-resize work then runs at most three times per drag
// instead of once per frame of it (root_resize_settle.hpp).
// Main thread only; no engine types, so it is unit tested on the CPU (render_profile_tests.cpp).
namespace eawr::presentation::godot_backend {

class ResizeSettle final {
public:
    struct Size final {
        std::uint32_t width{}, height{};
        friend constexpr bool operator==(Size, Size) noexcept = default;
    };
    enum class Step : std::uint8_t {
        none,     // nothing to do
        settling, // a resize burst started: per-resize work waits from now
        settled,  // the window kept one size for the quiet interval: per-resize work runs once, at this size
    };

    static constexpr std::uint64_t quiet_ms = 200;
    static constexpr std::uint32_t burst_changes = 3;

    // The window's current size and a monotonic millisecond clock, once per frame. A zero extent (minimised)
    // is ignored: it is no size the viewport could take.
    [[nodiscard]] constexpr Step observe(const Size window, const std::uint64_t now_ms) noexcept {
        if (window.width == 0 || window.height == 0) return Step::none;
        if (!seen_) {
            seen_ = true;
            last_ = window;
            return Step::none;
        }
        if (window != last_) {
            ++changes_;
            run_ = recent_ && now_ms - last_change_ms_ < quiet_ms ? run_ + 1 : 1;
            last_ = window;
            last_change_ms_ = now_ms;
            recent_ = true;
            if (!holding_ && run_ >= burst_changes) {
                holding_ = true;
                ++holds_;
                return Step::settling;
            }
            return Step::none;
        }
        if (recent_ && now_ms - last_change_ms_ >= quiet_ms) {
            recent_ = false;
            run_ = 0;
            if (holding_) {
                holding_ = false;
                ++releases_;
                return Step::settled;
            }
        }
        return Step::none;
    }

    // Forget a burst without a settle (tests; a caller that no longer waits).
    constexpr void drop_hold() noexcept { holding_ = false; }

    [[nodiscard]] constexpr bool holding() const noexcept { return holding_; }
    [[nodiscard]] constexpr Size window() const noexcept { return last_; }
    [[nodiscard]] constexpr std::uint64_t changes() const noexcept { return changes_; }
    [[nodiscard]] constexpr std::uint64_t holds() const noexcept { return holds_; }
    [[nodiscard]] constexpr std::uint64_t releases() const noexcept { return releases_; }

private:
    Size last_{};
    std::uint64_t last_change_ms_{};
    std::uint64_t changes_{}, holds_{}, releases_{};
    std::uint32_t run_{}; // size changes in a row, each inside the quiet interval of the one before
    bool seen_{}, recent_{}, holding_{};
};

// #9087: a letterboxed canvas whose text is rasterised at its drawn scale (oversampling_with_scale) would rasterise
// every glyph again, into new atlas textures, at every new window scale of a drag: one new glyph set per frame.
// During a drag the canvas keeps following the window but its text is held at the viewport's level (stretched);
// when the drag settles it is rasterised once at the final scale. `held` is whether this canvas's text is held now.
enum class TextHoldStep : std::uint8_t {
    none,    // nothing to switch
    hold,    // a drag started: stop rasterising at the drawn scale
    release, // the drag settled: rasterise once at the drawn scale again
};
[[nodiscard]] constexpr TextHoldStep text_hold_step(const bool settling, const bool held) noexcept {
    if (settling && !held) return TextHoldStep::hold;
    if (!settling && held) return TextHoldStep::release;
    return TextHoldStep::none;
}

// #9087: the attract battle behind the main menu is held (not run, not drawn; its clock paused) while a screen
// covers it (MAT-22) and while the window is being dragged: on the GTX 970 with vsync off the menu lost the Vulkan
// device under a drag only with the attract battle drawing behind it. It resumes where it stopped once the drag
// settles. Our presentation choice, no retail counterpart (retail has no live window resize).
[[nodiscard]] constexpr bool attract_held(const bool covered, const bool settling) noexcept {
    return covered || settling;
}

} // namespace eawr::presentation::godot_backend
