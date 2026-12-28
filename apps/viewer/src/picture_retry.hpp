#pragma once
// When to ask the engine again for a view's picture. It makes the picture buffers only when the size changes: a driver
// without memory at the last step of a resize would leave the scene missing until the player resizes again (#12891).
// Main thread only; no engine types, so it is unit tested on the CPU (picture_retry_tests.cpp).

#include <array>
#include <cstddef>
#include <cstdint>

namespace eawr::presentation::godot_backend {

// Whether the player sees a view: its owner is visible and its drawing is on, in a window that is not minimised. A visible
// owner alone says nothing, for it stays visible in a minimised window.
[[nodiscard]] constexpr bool seen(const bool window_minimised, const bool owner_visible, const bool drawing) noexcept {
    return !window_minimised && owner_visible && drawing;
}

class PictureRetry final {
public:
    struct Size final {
        std::uint32_t width{}, height{};
        friend constexpr bool operator==(Size, Size) noexcept = default;
    };
    enum class Step : std::uint8_t {
        none,
        check,   // shown at this size for a moment: look once whether the view's own picture exists
        ask,     // the picture is missing: have the engine make it again
        back,    // it is there again after a request
        gave_up, // still missing after the last request; a new size or a return to the screen starts over
    };

    static constexpr std::uint64_t check_ms = 250;
    static constexpr std::uint64_t quiet_ms = 500;
    static constexpr std::uint64_t verdict_ms = 750; // a kept view shows the result only after its next drawing
    static constexpr std::uint64_t calm_ms = 10'000; // a picture that stayed this long gets all its requests back
    static constexpr std::array<std::uint64_t, 5> pauses_ms{1'000, 2'000, 4'000, 8'000, 8'000}; // after each request

    // Once per frame with a monotonic millisecond clock. A view the player does not see (hidden behind a battle, a
    // minimised window, a zero size) is left alone; it starts over when it is shown again, at whatever size.
    [[nodiscard]] constexpr Step observe(const Size size, const bool shown, const bool missing,
                                         const std::uint64_t now_ms) noexcept {
        if (!shown || size.width == 0 || size.height == 0) {
            *this = PictureRetry{};
            return Step::none;
        }
        if (size != size_) {
            *this = PictureRetry{};
            size_ = size;
            changed_ms_ = now_ms;
            good_ms_ = now_ms;
            return Step::none;
        }
        if (!checked_ && now_ms - changed_ms_ >= check_ms) {
            checked_ = true;
            return Step::check;
        }
        if (requests_ > 0 && now_ms - asked_ms_ < verdict_ms) return Step::none;
        if (!missing) {
            if (waiting_) {
                waiting_ = false;
                good_ms_ = now_ms;
                return Step::back;
            }
            if (now_ms - good_ms_ >= calm_ms) {
                requests_ = 0;
                stopped_ = false;
            }
            return Step::none;
        }
        // The engine never makes a missing picture by itself, so there is nothing more to wait for than a settled size.
        good_ms_ = now_ms;
        const bool due = requests_ == 0 ? now_ms - changed_ms_ >= quiet_ms
                                        : now_ms - asked_ms_ >= pauses_ms[requests_ - 1];
        if (stopped_ || !due) return Step::none;
        if (requests_ == pauses_ms.size()) {
            stopped_ = true;
            waiting_ = false;
            return Step::gave_up;
        }
        ++requests_;
        asked_ms_ = now_ms;
        waiting_ = true;
        return Step::ask;
    }

    [[nodiscard]] constexpr std::size_t requests() const noexcept { return requests_; }

private:
    Size size_{};
    std::uint64_t changed_ms_{}; // the size changed, or the view came back to the screen
    std::uint64_t good_ms_{};    // the picture has been there since
    std::uint64_t asked_ms_{};
    std::size_t requests_{};
    bool checked_{}, waiting_{}, stopped_{};
};

} // namespace eawr::presentation::godot_backend
