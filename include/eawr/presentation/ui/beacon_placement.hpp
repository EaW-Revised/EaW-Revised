#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <limits>
#include <vector>
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/tactical/types.hpp"

namespace eawr::presentation::ui {

// Project visibility extension; the authored scale remains the input. Owner choice: 3 reads too big in
// a land battle, which takes 40% of it (1.2).
inline constexpr sim::math::Fixed beacon_space_model_scale = sim::math::Fixed::from_raw(3 * sim::math::Fixed::scale);
inline constexpr sim::math::Fixed beacon_land_model_scale = sim::math::Fixed::from_raw(12 * sim::math::Fixed::scale / 10);
[[nodiscard]] inline std::optional<std::int64_t> beacon_cooldown_label(double remaining) noexcept {
    if (!std::isfinite(remaining) || remaining <= 0.0) return std::nullopt;
    const double rounded = std::ceil(remaining);
    if (rounded >= static_cast<double>(std::numeric_limits<std::int64_t>::max()))
        return std::numeric_limits<std::int64_t>::max();
    return static_cast<std::int64_t>(rounded);
}
[[nodiscard]] inline std::optional<sim::math::Fixed> beacon_display_scale(sim::math::Fixed authored, bool beacon,
                                                                         sim::tactical::BattleDomain domain) noexcept {
    if (!beacon) return authored;
    const auto factor = domain == sim::tactical::BattleDomain::land ? beacon_land_model_scale : beacon_space_model_scale;
    sim::math::Fixed result;
    if (!sim::math::try_multiply(authored, factor, result)) return std::nullopt;
    return result;
}

// #9426 / owner rule 12-08: presentation data degrades like retail, never refuses. A beacon rule whose object type the
// presentation catalog does not hold gets no model slot (the placement still happens in the sim; only the model is
// missing) and is reported once; the battle runs. `has_type(rule)` says whether the catalog holds the rule's type.
struct BeaconModelPlan {
    std::vector<std::size_t> drawn;   // indices into the rules that get a model slot
    std::vector<std::size_t> missing; // indices into the rules whose type is absent
};
template <class Rules, class HasType>
[[nodiscard]] BeaconModelPlan plan_beacon_models(const Rules& rules, HasType&& has_type) {
    BeaconModelPlan plan;
    std::size_t index = 0;
    for (const auto& rule : rules) {
        (has_type(rule) ? plan.drawn : plan.missing).push_back(index);
        ++index;
    }
    return plan;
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
