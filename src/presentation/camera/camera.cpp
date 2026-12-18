#include "eawr/core/from_chars.hpp"
#include "eawr/presentation/camera/camera.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <system_error>
#include <utility>

namespace eawr::presentation::camera {
namespace {

constexpr float degrees_to_radians = 0.017453292519943295F;
// A yaw range spanning at least one full turn is treated as free rotation and
// wraps; a narrower authored range is a real limit and clamps.
constexpr float full_turn_degrees = 360.0F;

[[nodiscard]] core::Diagnostic failure(const std::string_view code, std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(code);
    diagnostic.severity = core::Severity::error;
    diagnostic.message = std::move(message);
    return diagnostic;
}

[[nodiscard]] bool finite(const float value) noexcept { return std::isfinite(value); }

[[nodiscard]] float lerp(const float from, const float to, const float t) noexcept {
    return from + (to - from) * t;
}

[[nodiscard]] bool spline_is_usable(const std::span<const SplinePoint> points) noexcept {
    if (points.size() < 2) return false;
    for (const SplinePoint& point : points) {
        if (!finite(point.fraction) || !finite(point.value)) return false;
    }
    for (std::size_t index = 1; index < points.size(); ++index) {
        if (points[index].fraction < points[index - 1].fraction) return false;
    }
    return true;
}

[[nodiscard]] bool parse_scalar_token(std::string_view token, float& out) noexcept {
    if (!token.empty() && (token.back() == 'f' || token.back() == 'F')) {
        token.remove_suffix(1);
    }
    if (token.empty()) return false;
    // from_chars rejects a leading '+' and accepts hex/inf/nan spellings, so
    // screen the token before converting.
    std::string_view digits = token;
    if (digits.front() == '+' || digits.front() == '-') digits.remove_prefix(1);
    if (digits.empty()) return false;
    for (const char character : digits) {
        const bool allowed = (character >= '0' && character <= '9') || character == '.'
            || character == 'e' || character == 'E' || character == '+' || character == '-';
        if (!allowed) return false;
    }
    if (token.front() == '+') token.remove_prefix(1);
    float parsed{};
    const char* const begin = token.data();
    const char* const end = begin + token.size();
    const std::from_chars_result result = eawr::core::from_chars(begin, end, parsed);
    if (result.ec != std::errc{} || result.ptr != end) return false;
    if (!finite(parsed)) return false;
    out = parsed;
    return true;
}

} // namespace

core::Result<void> validate(const Constants& constants) {
    const std::array<float, 26> scalars{
        constants.distance_min, constants.distance_max, constants.distance_default,
        constants.distance_per_mouse_unit, constants.distance_smooth_time,
        constants.pitch_min, constants.pitch_max, constants.pitch_default,
        constants.pitch_per_mouse_unit, constants.pitch_per_zoom_unit,
        constants.pitch_when_zoomed_in, constants.pitch_zoom_begin_fraction,
        constants.yaw_min, constants.yaw_max, constants.yaw_default,
        constants.yaw_per_mouse_unit,
        constants.fov_min, constants.fov_max, constants.fov_default,
        constants.fov_per_mouse_unit, constants.fov_smooth_time,
        constants.near_clip, constants.far_clip,
        constants.tactical_min_scroll_speed, constants.tactical_max_scroll_speed,
        constants.push_scroll_speed_modifier,
    };
    if (!std::all_of(scalars.begin(), scalars.end(),
            [](const float value) { return finite(value); })) {
        return core::Result<void>::failure(failure(diagnostic_codes::invalid_constants,
            "camera constants contain a non-finite value"));
    }
    if (!finite(constants.tactical_edge_scroll_region)
        || !finite(constants.tactical_offscreen_scroll_region)
        || !finite(constants.scroll_acceleration_factor)
        || !finite(constants.scroll_deceleration_factor)) {
        return core::Result<void>::failure(failure(diagnostic_codes::invalid_constants,
            "tactical scroll constants contain a non-finite value"));
    }
    if (!(constants.distance_max > constants.distance_min)) {
        return core::Result<void>::failure(failure(diagnostic_codes::invalid_constants,
            "Distance_Max must exceed Distance_Min"));
    }
    if (constants.pitch_max < constants.pitch_min) {
        return core::Result<void>::failure(failure(diagnostic_codes::invalid_constants,
            "Pitch_Max must not be below Pitch_Min"));
    }
    if (constants.yaw_max < constants.yaw_min) {
        return core::Result<void>::failure(failure(diagnostic_codes::invalid_constants,
            "Yaw_Max must not be below Yaw_Min"));
    }
    if (constants.fov_max < constants.fov_min) {
        return core::Result<void>::failure(failure(diagnostic_codes::invalid_constants,
            "Fov_Max must not be below Fov_Min"));
    }
    if (!(constants.near_clip > 0.0F) || !(constants.far_clip > constants.near_clip)) {
        return core::Result<void>::failure(failure(diagnostic_codes::invalid_constants,
            "Near_Clip must be positive and below Far_Clip"));
    }
    if (constants.tactical_max_scroll_speed < constants.tactical_min_scroll_speed) {
        return core::Result<void>::failure(failure(diagnostic_codes::invalid_constants,
            "Tactical_Max_Scroll_Speed must not be below Tactical_Min_Scroll_Speed"));
    }
    if (constants.use_splines) {
        if (!spline_is_usable(constants.distance_spline)) {
            return core::Result<void>::failure(failure(diagnostic_codes::invalid_spline,
                "Use_Splines is set but Distance_Spline is not a usable curve"));
        }
        if (!spline_is_usable(constants.pitch_spline)) {
            return core::Result<void>::failure(failure(diagnostic_codes::invalid_spline,
                "Use_Splines is set but Pitch_Spline is not a usable curve"));
        }
    }
    return core::Result<void>::success();
}

core::Result<float> evaluate_spline(
    const std::span<const SplinePoint> points, const float fraction) {
    if (!spline_is_usable(points)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_spline,
            "spline needs at least two finite, non-decreasing control points"));
    }
    if (!finite(fraction)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "spline fraction must be finite"));
    }
    if (fraction <= points.front().fraction) {
        return core::Result<float>::success(points.front().value);
    }
    if (fraction >= points.back().fraction) {
        return core::Result<float>::success(points.back().value);
    }
    for (std::size_t index = 1; index < points.size(); ++index) {
        const SplinePoint& previous = points[index - 1];
        const SplinePoint& current = points[index];
        if (fraction > current.fraction) continue;
        const float span = current.fraction - previous.fraction;
        // Coincident fractions are a step; take the later value rather than
        // dividing by zero.
        if (!(span > 0.0F)) return core::Result<float>::success(current.value);
        const float t = (fraction - previous.fraction) / span;
        return core::Result<float>::success(lerp(previous.value, current.value, t));
    }
    return core::Result<float>::success(points.back().value);
}

core::Result<float> parse_scalar(const std::string_view text) {
    // Petroglyph pads values with surrounding whitespace in places; trim it
    // before the strict whole-token conversion.
    std::size_t begin = 0;
    std::size_t end = text.size();
    const auto space = [](const char character) {
        return character == ' ' || character == '\t' || character == '\r'
            || character == '\n';
    };
    while (begin < end && space(text[begin])) ++begin;
    while (end > begin && space(text[end - 1])) --end;
    float value{};
    if (!parse_scalar_token(text.substr(begin, end - begin), value)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "value is not a finite decimal number"));
    }
    return core::Result<float>::success(value);
}

core::Result<std::vector<SplinePoint>> parse_spline(const std::string_view text) {
    using Points = std::vector<SplinePoint>;
    std::vector<float> values;
    std::size_t index = 0;
    while (index < text.size()) {
        while (index < text.size()
            && (text[index] == ',' || text[index] == ' ' || text[index] == '\t'
                || text[index] == '\r' || text[index] == '\n')) {
            ++index;
        }
        if (index >= text.size()) break;
        const std::size_t start = index;
        while (index < text.size() && text[index] != ',' && text[index] != ' '
            && text[index] != '\t' && text[index] != '\r' && text[index] != '\n') {
            ++index;
        }
        float value{};
        if (!parse_scalar_token(text.substr(start, index - start), value)) {
            return core::Result<Points>::failure(failure(diagnostic_codes::invalid_spline,
                "spline contains a token that is not a finite decimal number"));
        }
        values.push_back(value);
    }
    if (values.size() < 4 || values.size() % 2 != 0) {
        return core::Result<Points>::failure(failure(diagnostic_codes::invalid_spline,
            "spline needs an even token count describing at least two control points"));
    }
    Points points;
    points.reserve(values.size() / 2);
    for (std::size_t pair = 0; pair + 1 < values.size(); pair += 2) {
        points.push_back(SplinePoint{values[pair], values[pair + 1]});
    }
    if (!spline_is_usable(points)) {
        return core::Result<Points>::failure(failure(diagnostic_codes::invalid_spline,
            "spline control-point fractions must not decrease"));
    }
    return core::Result<Points>::success(std::move(points));
}

core::Result<float> clamp_zoom(const float zoom) {
    if (!finite(zoom)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "zoom must be finite"));
    }
    return core::Result<float>::success(std::clamp(zoom, min_zoom, max_zoom));
}

core::Result<State> solve(const Constants& constants, const float zoom) {
    if (auto valid = validate(constants); !valid) {
        return core::Result<State>::failure(valid.error());
    }
    auto clamped = clamp_zoom(zoom);
    if (!clamped) return core::Result<State>::failure(clamped.error());
    const float t = clamped.value();

    State state;
    state.zoom = t;

    if (constants.use_splines) {
        auto distance = evaluate_spline(constants.distance_spline, t);
        if (!distance) return core::Result<State>::failure(distance.error());
        state.distance = distance.value();
    } else {
        state.distance = lerp(constants.distance_min, constants.distance_max, t);
    }
    state.distance = std::clamp(state.distance, constants.distance_min, constants.distance_max);

    if (constants.use_splines) {
        // Deliberately unclamped: see the `solve` contract in the header.
        auto pitch = evaluate_spline(constants.pitch_spline, t);
        if (!pitch) return core::Result<State>::failure(pitch.error());
        state.pitch_degrees = pitch.value();
    } else {
        const float begin = constants.pitch_zoom_begin_fraction;
        float pitch{};
        if (begin > 0.0F && begin <= max_zoom && t < begin) {
            pitch = lerp(constants.pitch_when_zoomed_in, constants.pitch_default, t / begin);
        } else {
            pitch = constants.pitch_default
                + constants.pitch_per_zoom_unit * (t - std::max(begin, 0.0F));
        }
        state.pitch_degrees = std::clamp(pitch, constants.pitch_min, constants.pitch_max);
    }

    state.yaw_degrees = std::clamp(constants.yaw_default, constants.yaw_min, constants.yaw_max);
    state.fov_degrees = std::clamp(constants.fov_default, constants.fov_min, constants.fov_max);

    state.pan_speed = pan_speed_at_distance(constants, state.distance);
    return core::Result<State>::success(state);
}

core::Result<float> apply_zoom_step(
    const Constants& constants, const float zoom, const float detents) {
    if (auto valid = validate(constants); !valid) {
        return core::Result<float>::failure(valid.error());
    }
    if (!finite(detents)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "wheel detents must be finite"));
    }
    auto current = clamp_zoom(zoom);
    if (!current) return current;
    // Distance_Per_Mouse_Unit is world units per detent; the zoom parameter is
    // normalised over the mode's own distance range, so the step converts.
    const float span = constants.distance_max - constants.distance_min;
    const float step = constants.distance_per_mouse_unit / span;
    return clamp_zoom(current.value() + step * detents);
}

core::Result<float> apply_fov_step(
    const Constants& constants, const float fov_degrees, const float detents) {
    if (auto valid = validate(constants); !valid) {
        return core::Result<float>::failure(valid.error());
    }
    const float updated = fov_degrees + constants.fov_per_mouse_unit * detents;
    if (!finite(updated)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "field of view and wheel detents must be finite"));
    }
    return core::Result<float>::success(std::clamp(updated, constants.fov_min, constants.fov_max));
}

core::Result<PanDisplacement> apply_pan(
    const Constants& constants, const State& state, const PanInput& input,
    const float delta_seconds) {
    if (auto valid = validate(constants); !valid) {
        return core::Result<PanDisplacement>::failure(valid.error());
    }
    if (!finite(input.x) || !finite(input.y) || !finite(delta_seconds)
        || !finite(state.pan_speed) || delta_seconds < 0.0F) {
        return core::Result<PanDisplacement>::failure(failure(
            diagnostic_codes::invalid_request,
            "pan input, pan speed and delta seconds must be finite and non-negative"));
    }
    float scale = state.pan_speed * delta_seconds;
    if (input.push_scroll) scale *= constants.push_scroll_speed_modifier;
    // A diagonal input is normalised so pressing two keys does not pan faster
    // than the authored speed along one axis.
    const float length = std::sqrt(input.x * input.x + input.y * input.y);
    if (!(length > 0.0F)) return core::Result<PanDisplacement>::success(PanDisplacement{});
    const float inverse = scale / std::max(length, 1.0F);
    return core::Result<PanDisplacement>::success(
        PanDisplacement{input.x * inverse, input.y * inverse});
}

core::Result<float> vertical_fov_degrees(const float foc_fov_degrees) {
    if (!finite(foc_fov_degrees) || !(foc_fov_degrees > 0.0F) || !(foc_fov_degrees < 180.0F)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "field of view must be in (0, 180) degrees"));
    }
    // The 4:3 screen's vertical half-angle: three quarters of the horizontal one's tangent.
    const float half = std::atan(0.75F * std::tan(foc_fov_degrees * 0.5F * degrees_to_radians));
    return core::Result<float>::success(2.0F * half / degrees_to_radians);
}

core::Result<float> cinematic_vertical_fov_degrees(const float horizontal_degrees, const float aspect) {
    if (!finite(horizontal_degrees) || !(horizontal_degrees > 0.0F) || !(horizontal_degrees < 180.0F)
        || !finite(aspect) || !(aspect > 0.0F)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "a cinematic field of view needs an angle in (0, 180) degrees and a positive aspect"));
    }
    const float half = std::atan(std::tan(horizontal_degrees * 0.5F * degrees_to_radians) / aspect);
    return core::Result<float>::success(2.0F * half / degrees_to_radians);
}

core::Result<PanDisplacement> drag_displacement(
    const State& state, const float screen_x, const float screen_y) {
    if (!finite(screen_x) || !finite(screen_y) || !finite(state.distance)
        || !finite(state.fov_degrees)
        || !(state.fov_degrees > 0.0F) || !(state.fov_degrees < 180.0F)) {
        return core::Result<PanDisplacement>::failure(failure(
            diagnostic_codes::invalid_request,
            "drag, distance and field of view must be finite and in range"));
    }
    auto vertical = vertical_fov_degrees(state.fov_degrees);
    if (!vertical) return core::Result<PanDisplacement>::failure(vertical.error());
    const float half_fov = vertical.value() * 0.5F * degrees_to_radians;
    // A negative camera distance is data (a mod authors one): the same arithmetic then mirrors the drag.
    const float ground_per_screen = 2.0F * state.distance * std::tan(half_fov);
    const PanDisplacement moved{screen_x * ground_per_screen, screen_y * ground_per_screen};
    if (!finite(moved.x) || !finite(moved.y)) {
        return core::Result<PanDisplacement>::failure(failure(
            diagnostic_codes::invalid_request, "drag displacement overflows"));
    }
    return core::Result<PanDisplacement>::success(moved);
}

core::Result<EdgeScroll> edge_scroll(
    const Constants& constants, const float cursor_x, const float cursor_y,
    const float extent_x, const float extent_y) {
    if (auto valid = validate(constants); !valid) {
        return core::Result<EdgeScroll>::failure(valid.error());
    }
    if (!finite(cursor_x) || !finite(cursor_y) || !finite(extent_x) || !finite(extent_y)
        || !(extent_x > 0.0F) || !(extent_y > 0.0F)) {
        return core::Result<EdgeScroll>::failure(failure(diagnostic_codes::invalid_request,
            "edge scroll needs a finite cursor and a positive viewport extent"));
    }
    const float edge = constants.tactical_edge_scroll_region;
    const float offscreen = constants.tactical_offscreen_scroll_region;
    const auto axis = [edge, offscreen](const float cursor, const float extent) {
        if (cursor < -offscreen || cursor > extent + offscreen) return 0;
        if (cursor <= edge) return -1;
        if (cursor >= extent - 1.0F - edge) return 1;
        return 0;
    };
    return core::Result<EdgeScroll>::success(
        EdgeScroll{axis(cursor_x, extent_x), axis(cursor_y, extent_y)});
}

namespace {

// One direction's request as a fraction of the maximum speed, for a penetration in pixels (zero or less: none).
float direction_fraction(const Constants& constants, const float penetration, const bool fullscreen) {
    const float low = constants.tactical_min_scroll_speed;
    const float high = constants.tactical_max_scroll_speed;
    if (!(penetration > 0.0F) || !(high > 0.0F)) return 0.0F;
    const float offscreen = std::max(constants.tactical_offscreen_scroll_region, 1.0e-6F);
    const float speed = fullscreen ? low + (high - low) * 0.5F
                                   : low + (high - low) * std::min(penetration, offscreen) / offscreen;
    return speed / high;
}

} // namespace

float held_key_speed_fraction(const Constants& constants, const bool fullscreen) noexcept {
    return direction_fraction(constants, std::max(constants.tactical_offscreen_scroll_region, 1.0F), fullscreen);
}

core::Result<EdgeScrollSpeed> edge_scroll_speed(
    const Constants& constants, const float cursor_x, const float cursor_y,
    const float extent_x, const float extent_y, const bool fullscreen) {
    if (auto valid = validate(constants); !valid) {
        return core::Result<EdgeScrollSpeed>::failure(valid.error());
    }
    if (!finite(cursor_x) || !finite(cursor_y) || !finite(extent_x) || !finite(extent_y)
        || !(extent_x > 0.0F) || !(extent_y > 0.0F)) {
        return core::Result<EdgeScrollSpeed>::failure(failure(diagnostic_codes::invalid_request,
            "edge scroll needs a finite cursor and a positive viewport extent"));
    }
    const float edge = constants.tactical_edge_scroll_region;
    const float offscreen = constants.tactical_offscreen_scroll_region;
    // A pointer further outside the window than the off-screen region has left it and feeds no scroll on that axis.
    const auto axis = [&](const float cursor, const float extent) {
        if (cursor < -offscreen || cursor > extent + offscreen) return 0.0F;
        const float low = direction_fraction(constants, edge - cursor, fullscreen);
        const float high = direction_fraction(constants, cursor - (extent - 1.0F - edge), fullscreen);
        return high - low;
    };
    return core::Result<EdgeScrollSpeed>::success(
        EdgeScrollSpeed{axis(cursor_x, extent_x), axis(cursor_y, extent_y)});
}

core::Result<float> apply_rotate(
    const Constants& constants, const float yaw_degrees, const float mouse_units) {
    if (auto valid = validate(constants); !valid) {
        return core::Result<float>::failure(valid.error());
    }
    if (!finite(yaw_degrees) || !finite(mouse_units)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "yaw and mouse units must be finite"));
    }
    const float updated = yaw_degrees + constants.yaw_per_mouse_unit * mouse_units;
    const float span = constants.yaw_max - constants.yaw_min;
    if (span >= full_turn_degrees) {
        // PI-9: wrap at a physical turn before applying authored limits,
        // including sentinel ranges such as +/-1000.
        const float wrapped = std::fmod(updated + 180.0F, full_turn_degrees);
        const float canonical = (wrapped < 0.0F ? wrapped + full_turn_degrees : wrapped) - 180.0F;
        return core::Result<float>::success(
            std::clamp(canonical, constants.yaw_min, constants.yaw_max));
    }
    return core::Result<float>::success(
        std::clamp(updated, constants.yaw_min, constants.yaw_max));
}

core::Result<float> apply_pitch(
    const Constants& constants, const float pitch_degrees, const float mouse_units) {
    if (auto valid = validate(constants); !valid) {
        return core::Result<float>::failure(valid.error());
    }
    if (!finite(pitch_degrees) || !finite(mouse_units)) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "pitch and mouse units must be finite"));
    }
    const float updated = pitch_degrees + constants.pitch_per_mouse_unit * mouse_units;
    return core::Result<float>::success(
        std::clamp(updated, constants.pitch_min, constants.pitch_max));
}

core::Result<float> smooth_toward(
    const float current, const float target, const float smooth_time,
    const float delta_seconds) {
    if (!finite(current) || !finite(target) || !finite(smooth_time) || !finite(delta_seconds)
        || delta_seconds < 0.0F) {
        return core::Result<float>::failure(failure(diagnostic_codes::invalid_request,
            "smoothing needs finite values and a non-negative delta"));
    }
    if (!(smooth_time > 0.0F) || !(delta_seconds > 0.0F)) {
        return core::Result<float>::success(smooth_time > 0.0F ? current : target);
    }
    // Exponential approach: the remaining error decays by 1/e per smooth_time,
    // which is frame-rate independent for a fixed delta.
    const float blend = 1.0F - std::exp(-delta_seconds / smooth_time);
    return core::Result<float>::success(lerp(current, target, blend));
}

core::Result<std::array<float, 3>> view_target(
    const std::span<const float, 3> pivot, const std::span<const float, 3> eye, const float distance,
    const float pitch_degrees, const float yaw_degrees) {
    using Position = std::array<float, 3>;
    // Below this the pivot no longer gives a usable direction; the reach only has to be long against float spacing.
    constexpr float nearest_pivot = 1.0F;
    constexpr float reach = 100.0F;
    if (distance >= nearest_pivot) return core::Result<Position>::success(Position{pivot[0], pivot[1], pivot[2]});
    // The unit eye offset is the view direction reversed.
    const std::array<float, 3> origin{};
    auto back = eye_position(origin, 1.0F, pitch_degrees, yaw_degrees);
    if (!back) return core::Result<Position>::failure(back.error());
    return core::Result<Position>::success(Position{eye[0] - back.value()[0] * reach,
        eye[1] - back.value()[1] * reach, eye[2] - back.value()[2] * reach});
}

core::Result<std::array<float, 3>> eye_position(
    const std::span<const float, 3> target, const float distance,
    const float pitch_degrees, const float yaw_degrees) {
    using Position = std::array<float, 3>;
    if (!finite(target[0]) || !finite(target[1]) || !finite(target[2])
        || !finite(distance) || !finite(pitch_degrees) || !finite(yaw_degrees)) {
        return core::Result<Position>::failure(failure(diagnostic_codes::invalid_request,
            "eye position needs a finite target, distance and angles"));
    }
    // CAMIN-NEG-1: distance is a signed decimal in the data and mods author negative ones; the offset keeps the sign,
    // which puts the eye past the target. view_target keeps the view direction there.
    const float pitch = pitch_degrees * degrees_to_radians;
    const float yaw = yaw_degrees * degrees_to_radians;
    const float horizontal = distance * std::cos(pitch);
    return core::Result<Position>::success(Position{
        target[0] + horizontal * std::sin(yaw),
        target[1] + distance * std::sin(pitch),
        target[2] + horizontal * std::cos(yaw),
    });
}

} // namespace eawr::presentation::camera
