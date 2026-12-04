#pragma once

#include <cmath>

namespace eawr::presentation::ui {
// TM-08: the presentation flash fades from full to dark on wall time, even while paused.
inline constexpr double flash_period_seconds = 0.5;
[[nodiscard]] inline double advance_flash(double remaining, double elapsed) noexcept {
    if (!std::isfinite(remaining) || remaining <= 0.0 || remaining > flash_period_seconds)
        remaining = flash_period_seconds;
    if (!std::isfinite(elapsed) || elapsed <= 0.0) return remaining;
    const double phase = std::fmod(elapsed, flash_period_seconds);
    remaining -= phase;
    return remaining <= 0.0 ? remaining + flash_period_seconds : remaining;
}
[[nodiscard]] inline float flash_level(double remaining) noexcept {
    return static_cast<float>(remaining / flash_period_seconds);
}
struct FlashWave final {
    double remaining{};
    void reset() noexcept { remaining = flash_period_seconds; }
    void advance(double elapsed) noexcept { remaining = advance_flash(remaining, elapsed); }
    [[nodiscard]] float level() const noexcept { return flash_level(remaining); }
};
} // namespace eawr::presentation::ui
