#pragma once

#include <algorithm>
#include <cmath>

// The galaxy map's edge and key scrolling as the original's strategic scroll service computes it (WGUI-140, WGUI-141):
// a speed from the four Strategic_* GameConstants, weighted by how far the pointer is beyond the edge region, scaled by the
// profile's scroll-speed setting, then smoothed by the acceleration / deceleration constants. Engine-free, presentation only.
namespace eawr::presentation::camera {

// Strategic_Min_Scroll_Speed, Strategic_Max_Scroll_Speed, Strategic_Edge_Scroll_Region, Strategic_Offscreen_Scroll_Region
// (all four authored) and Scroll_Acceleration_Factor / Scroll_Deceleration_Factor (the shared smoothing constants).
struct StrategicScrollConstants final {
    float min_speed{};
    float max_speed{};
    float edge_region{};
    float offscreen_region{};
    float acceleration{};
    float deceleration{};
};

struct StrategicScrollInput final {
    float cursor_x{}, cursor_y{};       // pointer, pixels from the window's top left
    float width{}, height{};            // window extent in pixels
    bool pointer_scroll{true};          // edge scrolling allowed this frame (no drag, a pointer that feeds the map)
    bool fullscreen{};                  // fullscreen uses the constant mid speed instead of the penetration weighting
    int key_right{}, key_forward{};     // held scroll keys, -1 / 0 / +1; forward is up the screen
    double profile_scale{1.0};          // the profile's scroll-speed setting
    double delta_seconds{};             // time since the previous call
};

// The retained vector (WGUI-141): world units of pan per call, already scaled by the call's elapsed time. One state per camera.
struct StrategicScrollState final {
    double x{}, y{};
    double clock_seconds{};  // the call clock: the sum of the deltas seen, read in whole milliseconds like the original timer
    long long last_clock_ms{};
    bool has_clock{};
};

struct StrategicScrollStep final {
    double right{}, forward{}; // world units to pan this frame; forward is up the screen
};

inline constexpr double strategic_scroll_max_delta = 1.0; // WGUI-140: elapsed time is capped at one second
inline constexpr double strategic_scroll_y_factor = 1.2;  // WGUI-140: source Y is multiplied by this code constant
inline constexpr double strategic_scroll_stop = 0.1;      // WGUI-141: both retained axes below this clear

// One direction's speed for a penetration (pixels beyond the edge region, 0 = not scrolling that way).
[[nodiscard]] inline double strategic_direction_speed(const StrategicScrollConstants& constants, const double penetration,
                                                      const bool fullscreen) noexcept {
    if (!(penetration > 0.0)) return 0.0;
    const double low = constants.min_speed, high = constants.max_speed;
    if (fullscreen) return low + (high - low) / 2.0;
    const double offscreen = std::max(1.0e-6, static_cast<double>(constants.offscreen_region));
    return low + (high - low) * std::min(penetration, offscreen) / offscreen;
}

// The requested speed vector before time scaling (world units per second at profile scale 1: the vector is added to the camera as it is, WGUI-58): right and forward are signed,
// opposing directions subtract (WGUI-140). A held key counts as the full off-screen penetration.
[[nodiscard]] inline StrategicScrollStep strategic_requested_speed(const StrategicScrollConstants& constants,
                                                                    const StrategicScrollInput& input) noexcept {
    const double edge = constants.edge_region, offscreen = constants.offscreen_region;
    // A pointer more than the off-screen region outside the window on an axis feeds no edge scroll on that axis: the rule of the
    // tactical `edge_scroll` (a windowed cursor on another monitor must not pan the map at the top speed for as long as it stays
    // there). WGUI-140 clamps the penetration; it does not say a far pointer still scrolls. A confined (fullscreen) pointer is
    // never outside.
    const auto within = [&](const double cursor, const double extent) {
        return std::isfinite(cursor) && cursor >= -offscreen && cursor <= extent + offscreen;
    };
    const bool x_feeds = input.pointer_scroll && within(input.cursor_x, input.width);
    const bool y_feeds = input.pointer_scroll && within(input.cursor_y, input.height);
    const auto penetration = [&](const bool key, const double beyond, const bool feeds) {
        return key ? offscreen : (feeds ? std::min(std::max(beyond, 0.0), offscreen) : 0.0);
    };
    const auto speed = [&](const bool key, const double beyond, const bool feeds) {
        return strategic_direction_speed(constants, penetration(key, beyond, feeds), input.fullscreen);
    };
    const double left = speed(input.key_right < 0, edge - input.cursor_x, x_feeds);
    const double right = speed(input.key_right > 0, input.cursor_x - (input.width - 1.0 - edge), x_feeds);
    const double up = speed(input.key_forward > 0, edge - input.cursor_y, y_feeds);
    const double down = speed(input.key_forward < 0, input.cursor_y - (input.height - 1.0 - edge), y_feeds);
    return {right - left, (up - down) * strategic_scroll_y_factor};
}

// One call (WGUI-141): the original steps this per invocation, once per rendered frame, not per elapsed time and not at the logical
// rate (CAMIN-REL-1; the retail galaxy pan measured at about 300 frames per second reaches full speed and stops within 1-3 frames
// of a 30 fps recording, which only the per-frame reading explains: a 30 Hz tick would ramp over about 13 ticks). The requested vector
// already carries the call's elapsed seconds (capped at one second) and the profile scale. No request divides the retained vector by
// the deceleration factor and clears both axes once both are below the stop; a request adds itself times the acceleration factor and
// clamps each axis to its signed requested endpoint. The retained vector is the pan for this call. The ramp and the coast therefore
// last as many frames as the factors give, so they get shorter in seconds as the frame rate rises, as in the original.
[[nodiscard]] inline StrategicScrollStep strategic_scroll_step(const StrategicScrollConstants& constants,
                                                                const StrategicScrollInput& input,
                                                                StrategicScrollState& state) noexcept {
    // WGUI-141 (#9386): the original reads an integer-millisecond clock once per service call and takes the difference to the
    // previous call as the elapsed time, so the elapsed of each call is a whole number of milliseconds.
    const double raw_delta = std::isfinite(input.delta_seconds) ? std::max(input.delta_seconds, 0.0) : 0.0;
    double elapsed = raw_delta;
    state.clock_seconds += raw_delta;
    const auto clock_ms = static_cast<long long>(std::floor(state.clock_seconds * 1000.0 + 1.0e-9));
    if (state.has_clock) elapsed = static_cast<double>(clock_ms - state.last_clock_ms) / 1000.0;
    state.last_clock_ms = clock_ms;
    state.has_clock = true;
    const double delta = std::clamp(elapsed, 0.0, strategic_scroll_max_delta);
    const double scale = std::max(input.profile_scale, 0.1); // WGUI-140: the profile scroll-speed scale, floored at 0.1
    const auto speed = strategic_requested_speed(constants, input);
    const double want_x = speed.right * delta * scale, want_y = speed.forward * delta * scale;
    if (want_x == 0.0 && want_y == 0.0) {
        state.x /= std::max(1.0, static_cast<double>(constants.deceleration));
        state.y /= std::max(1.0, static_cast<double>(constants.deceleration));
        if (std::abs(state.x) < strategic_scroll_stop && std::abs(state.y) < strategic_scroll_stop) state.x = state.y = 0.0;
    } else {
        state.x += want_x * constants.acceleration;
        state.y += want_y * constants.acceleration;
        state.x = std::clamp(state.x, std::min(0.0, want_x), std::max(0.0, want_x));
        state.y = std::clamp(state.y, std::min(0.0, want_y), std::max(0.0, want_y));
    }
    return {state.x, state.y};
}

} // namespace eawr::presentation::camera
