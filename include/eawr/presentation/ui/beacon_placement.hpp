#pragma once

#include <algorithm>
#include <cmath>
#include <optional>
#include <limits>
#include "eawr/sim/math/fixed.hpp"

namespace eawr::presentation::ui {

// Project visibility extension; the authored scale remains the input.
inline constexpr std::int64_t beacon_model_scale = 3;
[[nodiscard]] inline std::optional<std::int64_t> beacon_cooldown_label(double remaining) noexcept {
    if (!std::isfinite(remaining) || remaining <= 0.0) return std::nullopt;
    const double rounded = std::ceil(remaining);
    if (rounded >= static_cast<double>(std::numeric_limits<std::int64_t>::max()))
        return std::numeric_limits<std::int64_t>::max();
    return static_cast<std::int64_t>(rounded);
}
[[nodiscard]] inline std::optional<sim::math::Fixed> beacon_display_scale(sim::math::Fixed authored, bool beacon) noexcept {
    if (!beacon) return authored;
    sim::math::Fixed result;
    if (!sim::math::try_multiply(authored, sim::math::Fixed::from_raw(beacon_model_scale * sim::math::Fixed::scale), result))
        return std::nullopt;
    return result;
}

// HCB-12a/12f: presentation-clock placement gate. Placement keeps the elapsed
// gate; cancelling an armed placement clears it. No simulation state is changed.
struct BeaconPlacementGate {
    std::optional<double> delay;
    double remaining{};
    bool armed{};

    [[nodiscard]] bool enabled(bool available) const noexcept {
        return delay && std::isfinite(*delay) && *delay >= 0.0 && available && (armed || remaining <= 0.0);
    }
    [[nodiscard]] bool activate(bool available) noexcept {
        if (armed) { cancel(); return true; }
        if (!enabled(available)) return false;
        armed = true;
        remaining = *delay;
        return true;
    }
    void cancel() noexcept {
        if (armed) { armed = false; remaining = 0.0; }
    }
    void placed() noexcept { armed = false; }
    void advance(double elapsed) noexcept {
        if (std::isfinite(elapsed) && elapsed > 0.0) remaining = std::max(0.0, remaining - elapsed);
    }
};

} // namespace eawr::presentation::ui
