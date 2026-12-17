#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace eawr::presentation::godot_backend {

// Says once when a window that left full screen has come to rest. macOS plays a transition and moves the window itself at its end, so a
// place computed before that is lost.
class WindowSettle {
public:
    void start(const std::int64_t now_ms) noexcept { since_ = now_ms; left_at_ = now_ms; last_.reset(); }
    void cancel() noexcept { left_at_.reset(); }
    [[nodiscard]] bool waiting() const noexcept { return left_at_.has_value(); }

    // x, y, width, height of the window in this frame.
    [[nodiscard]] bool settled(const std::int64_t now_ms, const std::array<int, 4>& window) noexcept {
        if (!left_at_) return false;
        if (last_ != window) { last_ = window; since_ = now_ms; return false; }
        if (now_ms - since_ < still_ms || now_ms - *left_at_ < transition_ms) return false;
        left_at_.reset();
        return true;
    }

private:
    static constexpr std::int64_t still_ms = 300;
    static constexpr std::int64_t transition_ms = 1000;
    std::optional<std::int64_t> left_at_;
    std::int64_t since_{};
    std::optional<std::array<int, 4>> last_;
};

} // namespace eawr::presentation::godot_backend
