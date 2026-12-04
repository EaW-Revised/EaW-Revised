#pragma once

#include <cmath>
#include <cstddef>

namespace eawr::presentation::ui {

// The beacon ring canvas is above the minimap's ordinary content and order-event canvas.
inline constexpr int minimap_event_layer_z = 0;
inline constexpr int minimap_beacon_layer_z = 1;

// Order clicks may replace only ordinary markers. A live beacon remains in its
// slot until replaced by its owner or its authored event duration elapses.
template <class Range>
[[nodiscard]] auto radar_event_slot(Range& markers, const std::size_t art, const bool double_click,
                                    const bool singleton) -> typename Range::value_type* {
    using Marker = typename Range::value_type;
    Marker* slot = nullptr;
    if (double_click) for (auto& marker : markers) {
        if (marker.active && !marker.beacon_player && marker.art == 0U && (!slot || marker.born >= slot->born)) slot = &marker;
    }
    if (singleton) for (auto& marker : markers) {
        if (marker.active && !marker.beacon_player && marker.art == art) { slot = &marker; break; }
    }
    if (!slot) for (auto& marker : markers) if (!marker.active) { slot = &marker; break; }
    if (!slot) for (auto& marker : markers) {
        if (!marker.beacon_player && (!slot || marker.born < slot->born)) slot = &marker;
    }
    return slot;
}

[[nodiscard]] inline bool radar_event_alive(double age, double duration) noexcept {
    return std::isfinite(age) && std::isfinite(duration) && duration > 0.0 && age >= 0.0 && age < duration;
}

} // namespace eawr::presentation::ui
