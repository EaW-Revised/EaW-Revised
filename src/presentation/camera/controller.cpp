#include "eawr/presentation/camera/controller.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <string_view>

namespace eawr::presentation::camera {
namespace {

[[nodiscard]] core::Diagnostic failure(std::string_view code, std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(code);
    diagnostic.message = std::move(message);
    return diagnostic;
}

[[nodiscard]] bool finite_frame(const TacticalFrame& frame) {
    if (frame.width == 0 || frame.height == 0
        || !std::isfinite(frame.vertical_fov_degrees)
        || !std::isfinite(frame.near_plane) || !std::isfinite(frame.far_plane)
        || !(frame.vertical_fov_degrees > 0.0F)
        || !(frame.vertical_fov_degrees < 180.0F)
        || !(frame.near_plane > 0.0F) || !(frame.far_plane > frame.near_plane)) {
        return false;
    }
    for (const float value : frame.eye) if (!std::isfinite(value)) return false;
    for (const float value : frame.target) if (!std::isfinite(value)) return false;
    for (const float value : frame.up) if (!std::isfinite(value)) return false;
    return true;
}

// Invert the authored distance curve so pitch can be evaluated at the live
// distance. If an override has repeated/non-monotone distances, stay on the
// branch nearest the previous zoom instead of jumping across the curve.
[[nodiscard]] core::Result<float> zoom_at_distance(
    const Constants& constants, const float distance, const float previous_zoom) {
    if (!constants.use_splines) {
        return core::Result<float>::success(std::clamp(
            (distance - constants.distance_min) /
                (constants.distance_max - constants.distance_min), 0.0F, 1.0F));
    }
    float best_zoom = previous_zoom;
    float best_error = std::numeric_limits<float>::infinity();
    float best_travel = std::numeric_limits<float>::infinity();
    const auto consider = [&](const float zoom) {
        const auto evaluated = evaluate_spline(constants.distance_spline, zoom);
        if (!evaluated) return;
        const float value = std::clamp(evaluated.value(),
            constants.distance_min, constants.distance_max);
        const float error = std::abs(value - distance);
        const float travel = std::abs(zoom - previous_zoom);
        if (error < best_error || (error == best_error && travel < best_travel)) {
            best_zoom = zoom;
            best_error = error;
            best_travel = travel;
        }
    };
    float left_zoom = 0.0F;
    auto left = evaluate_spline(constants.distance_spline, left_zoom);
    if (!left) return core::Result<float>::failure(left.error());
    // An entire flat segment can map to this distance. Its interior is the
    // closest inverse when the previous zoom already lies on that segment.
    consider(previous_zoom);
    consider(left_zoom);
    for (std::size_t index = 0; index <= constants.distance_spline.size(); ++index) {
        const float right_zoom = index == constants.distance_spline.size() ? 1.0F
            : std::clamp(constants.distance_spline[index].fraction, 0.0F, 1.0F);
        if (right_zoom < left_zoom) continue;
        auto right = evaluate_spline(constants.distance_spline, right_zoom);
        if (!right) return core::Result<float>::failure(right.error());
        const float a = std::clamp(left.value(), constants.distance_min, constants.distance_max);
        const float b = std::clamp(right.value(), constants.distance_min, constants.distance_max);
        if (a != b && distance >= std::min(a, b) && distance <= std::max(a, b)) {
            consider(left_zoom + (right_zoom - left_zoom) * (distance - a) / (b - a));
        }
        consider(right_zoom);
        left_zoom = right_zoom;
        left = right;
    }
    return core::Result<float>::success(best_zoom);
}

// CAMIN-REL-1. The original steps the scroll speed once per rendered frame
// (debug build): while a key or the screen edge is held it adds the wanted
// speed times the acceleration factor, never past the wanted speed; after the
// release it divides by the deceleration factor and stops under 0.1. The
// remake runs in seconds, so each factor becomes the time constant whose
// travel lag (ramp) or total coast (release) equals that per-frame sum at the
// reference frame time. The original has no fixed display rate; 60 Hz is a
// project choice (unverified, fidelity list), so the remake stays
// frame-rate independent.
constexpr double scroll_reference_frame_seconds = 1.0 / 60.0;

// Ramp: frame k reaches min(k * factor, 1) of the wanted speed, so the lag
// behind the wanted speed is the sum of 1 - k * factor over the frames with
// k * factor < 1. A factor of 1 or more reaches it in one frame, 0 or less is
// instant here (the original would never start).
[[nodiscard]] float ramp_time_seconds(const float acceleration_factor) {
    if (!(acceleration_factor > 0.0F) || acceleration_factor >= 1.0F) return 0.0F;
    const double frames = std::floor(1.0 / static_cast<double>(acceleration_factor));
    const double lag = frames - static_cast<double>(acceleration_factor) * frames * (frames + 1.0) / 2.0;
    return static_cast<float>(scroll_reference_frame_seconds * std::max(lag, 0.0));
}

// Release: the coast is 1 / (factor - 1) frames of the speed at the release.
// A factor of 1 or less has no braking, so there is no coast here.
[[nodiscard]] float release_time_seconds(const float deceleration_factor) {
    return deceleration_factor > 1.0F
        ? static_cast<float>(scroll_reference_frame_seconds
            / (static_cast<double>(deceleration_factor) - 1.0)) : 0.0F;
}

// Integrate a pan velocity approaching a target whose speed follows the
// exponential zoom distance. Both the final velocity and travel are exact for
// constant input over this step, including the equal-time-constant limit.
[[nodiscard]] bool integrate_pan(const float current, const float start_target,
    const float goal_target, const float pan_time, const float zoom_time,
    const float seconds, float& next, float& travel) {
    const double t = seconds;
    const double start = start_target;
    const double goal = goal_target;
    const double initial = current;
    double end{};
    double area{};
    if (!(zoom_time > 0.0F) || start == goal) {
        if (!(pan_time > 0.0F)) {
            end = goal;
            area = goal * t;
        } else {
            const double blend = -std::expm1(-t / pan_time);
            end = initial + (goal - initial) * blend;
            area = goal * t + (initial - goal) * pan_time * blend;
        }
    } else if (!(pan_time > 0.0F)) {
        const double zoom_blend = -std::expm1(-t / zoom_time);
        end = goal + (start - goal) * (1.0 - zoom_blend);
        area = goal * t + (start - goal) * zoom_time * zoom_blend;
    } else {
        const double p = pan_time;
        const double z = zoom_time;
        const double pan_decay = std::exp(-t / p);
        const double zoom_decay = std::exp(-t / z);
        const double pan_area = p * -std::expm1(-t / p);
        const double zoom_area = z * -std::expm1(-t / z);
        const double changing = start - goal;
        if (std::abs(z - p) <= 1e-5 * std::max(z, p)) {
            const double ratio = t / p;
            end = goal + (initial - goal) * pan_decay
                + changing * ratio * pan_decay;
            area = goal * t + (initial - goal) * pan_area
                + changing * p * (1.0 - (1.0 + ratio) * pan_decay);
        } else {
            const double coefficient = changing * z / (z - p);
            end = goal + (initial - goal) * pan_decay
                + coefficient * (zoom_decay - pan_decay);
            area = goal * t + (initial - goal) * pan_area
                + coefficient * (zoom_area - pan_area);
        }
    }
    next = static_cast<float>(end);
    travel = static_cast<float>(area);
    return std::isfinite(next) && std::isfinite(travel);
}

[[nodiscard]] core::Result<TacticalFrame> make_frame(
    const Constants& constants, const State& state, float yaw_degrees,
    const std::array<float, 3>& pivot, std::uint32_t width, std::uint32_t height) {
    if (!std::isfinite(state.zoom) || !std::isfinite(state.distance)
        || !std::isfinite(state.pitch_degrees) || !std::isfinite(state.yaw_degrees)
        || !std::isfinite(state.fov_degrees) || !std::isfinite(state.pan_speed)) {
        return core::Result<TacticalFrame>::failure(failure(
            diagnostic_codes::invalid_controller_request, "solved camera state is not finite"));
    }
    auto eye = eye_position(pivot, state.distance, state.pitch_degrees, yaw_degrees);
    if (!eye) return core::Result<TacticalFrame>::failure(eye.error());
    auto target = view_target(pivot, eye.value(), state.distance, state.pitch_degrees, yaw_degrees);
    if (!target) return core::Result<TacticalFrame>::failure(target.error());
    // #515: the XML angle is FoC's (horizontal on 4:3); the frame carries the vertical one.
    // An angle outside (0, 180) has none and goes on as it is, for the frame check to refuse.
    const auto vertical = vertical_fov_degrees(state.fov_degrees);
    TacticalFrame frame{width, height, vertical ? vertical.value() : state.fov_degrees, constants.near_clip,
                        constants.far_clip, eye.value(), target.value()};
    if (!finite_frame(frame)) {
        return core::Result<TacticalFrame>::failure(failure(
            diagnostic_codes::invalid_controller_request, "camera frame is not finite and valid"));
    }
    return core::Result<TacticalFrame>::success(frame);
}

} // namespace

OrbitPitchRange space_orbit_pitch_range(const Constants& constants) noexcept {
    return {std::max(constants.pitch_min, -89.0F), std::min(constants.pitch_max, 89.0F)};
}

core::Result<BoundedTacticalController> BoundedTacticalController::create(
    Constants constants, SourceTargetBounds source_bounds,
    std::array<float, 3> render_target, float zoom, float yaw_degrees,
    std::uint32_t width, std::uint32_t height) {
    using Result = core::Result<BoundedTacticalController>;
    if (auto valid = validate(constants); !valid) return Result::failure(valid.error());
    if (source_bounds.logical_path.empty() || source_bounds.source_id.empty()
        || source_bounds.authority.empty()
        || !std::isfinite(source_bounds.min_x) || !std::isfinite(source_bounds.max_x)
        || !std::isfinite(source_bounds.min_y) || !std::isfinite(source_bounds.max_y)
        || !(source_bounds.min_x < source_bounds.max_x)
        || !(source_bounds.min_y < source_bounds.max_y)) {
        return Result::failure(failure(diagnostic_codes::invalid_target_bounds,
            "explicit source target bounds need finite, ordered limits and provenance"));
    }
    RenderTargetBounds bounds{source_bounds.min_x, source_bounds.max_x,
                              -source_bounds.max_y, -source_bounds.min_y};
    if (!std::isfinite(bounds.min_z) || !std::isfinite(bounds.max_z)) {
        return Result::failure(failure(diagnostic_codes::invalid_target_bounds,
            "source target bounds cannot be converted to render coordinates"));
    }
    if (!std::isfinite(render_target[0]) || !std::isfinite(render_target[1])
        || !std::isfinite(render_target[2]) || !std::isfinite(yaw_degrees)
        || width == 0 || height == 0) {
        return Result::failure(failure(diagnostic_codes::invalid_controller_request,
            "initial camera target, yaw and viewport must be valid"));
    }
    auto state = solve(constants, zoom);
    if (!state) return Result::failure(state.error());
    if (yaw_degrees < constants.yaw_min || yaw_degrees > constants.yaw_max) {
        return Result::failure(failure(diagnostic_codes::invalid_controller_request,
            "initial yaw is outside the supplied camera range"));
    }
    state.value().yaw_degrees = yaw_degrees;
    render_target[0] = std::clamp(render_target[0], bounds.min_x, bounds.max_x);
    render_target[2] = std::clamp(render_target[2], bounds.min_z, bounds.max_z);
    auto frame = make_frame(constants, state.value(), yaw_degrees, render_target, width, height);
    if (!frame) return Result::failure(frame.error());
    return Result::success(BoundedTacticalController(std::move(constants),
        std::move(source_bounds), bounds, state.value(), yaw_degrees, frame.value(), render_target));
}

core::Result<void> BoundedTacticalController::advance(const TacticalStep& step) {
    if (capture_locked_) return core::Result<void>::success();
    const auto invalid = [] {
        return core::Result<void>::failure(failure(
            diagnostic_codes::invalid_controller_request, "camera step is invalid or overflows"));
    };
    if (!std::isfinite(step.wheel_detents) || !std::isfinite(step.yaw_mouse_units)
        || !std::isfinite(step.delta_seconds) || step.delta_seconds < 0.0F
        || !std::isfinite(step.pan.x) || !std::isfinite(step.pan.y)
        || std::abs(step.pan.x) > 1.0F || std::abs(step.pan.y) > 1.0F
        || !std::isfinite(step.drag.x) || !std::isfinite(step.drag.y)
        || !std::isfinite(step.orbit_pitch_units) || !std::isfinite(step.pitch_adjust_degrees)
        || !std::isfinite(step.translate_units.x) || !std::isfinite(step.translate_units.y)
        || !std::isfinite(step.pan_speed_scale) || !(step.pan_speed_scale > 0.0F)
        || !(step.orbit_pitch_range.min_degrees >= -89.0F)
        || !(step.orbit_pitch_range.min_degrees < step.orbit_pitch_range.max_degrees)
        || !(step.orbit_pitch_range.max_degrees <= 89.0F)
        || (step.view_yaw_degrees && !std::isfinite(*step.view_yaw_degrees))) {
        return invalid();
    }
    const float yaw_delta = constants_.yaw_per_mouse_unit * step.yaw_mouse_units;
    if (!std::isfinite(yaw_delta) || !std::isfinite(yaw_degrees_ + yaw_delta)) return invalid();
    auto zoom = apply_zoom_step(constants_, target_zoom_, step.wheel_detents);
    if (!zoom) return core::Result<void>::failure(zoom.error());
    auto goal = solve(constants_, zoom.value());
    if (!goal) return core::Result<void>::failure(goal.error());
    auto distance = smooth_toward(state_.distance, goal.value().distance,
        constants_.distance_smooth_time, step.delta_seconds);
    if (!distance) return core::Result<void>::failure(distance.error());
    distance.value() = std::clamp(distance.value(), constants_.distance_min,
        constants_.distance_max);
    auto live_zoom = zoom_at_distance(constants_, distance.value(), state_.zoom);
    if (!live_zoom) return core::Result<void>::failure(live_zoom.error());
    auto state = solve(constants_, live_zoom.value());
    if (!state) return core::Result<void>::failure(state.error());
    state.value().distance = distance.value();
    state.value().pan_speed = pan_speed_at_distance(constants_, distance.value());
    // CAMIN-FOV-1: the wheel narrows the view beside the dolly; each eases on its own.
    auto fov_goal = apply_fov_step(constants_, target_fov_, step.wheel_detents);
    if (!fov_goal) return core::Result<void>::failure(fov_goal.error());
    auto fov = smooth_toward(state_.fov_degrees, fov_goal.value(), constants_.fov_smooth_time, step.delta_seconds);
    if (!fov) return core::Result<void>::failure(fov.error());
    state.value().fov_degrees = std::clamp(fov.value(), constants_.fov_min, constants_.fov_max);
    auto yaw = apply_rotate(constants_, yaw_degrees_, step.yaw_mouse_units);
    if (!yaw || !std::isfinite(yaw.value())) return invalid();
    state.value().yaw_degrees = yaw.value();
    // Orbit: offset the zoom-linked pitch at this step's live distance.
    const auto orbit_clamp = [&step](const float pitch) {
        return std::clamp(pitch, step.orbit_pitch_range.min_degrees,
                          step.orbit_pitch_range.max_degrees);
    };
    const float zoom_pitch = state.value().pitch_degrees;
    float orbit_offset = orbit_pitch_offset_;
    // FoC tilts by Pitch_Per_Mouse_Unit per mouse unit; zero (FoC land) never tilts.
    const float tilt = constants_.pitch_per_mouse_unit * step.orbit_pitch_units
        + step.pitch_adjust_degrees;
    if (!std::isfinite(tilt)) return invalid();
    if (tilt != 0.0F) {
        const float from = orbit_offset != 0.0F ? orbit_clamp(zoom_pitch + orbit_offset) : zoom_pitch;
        if (!std::isfinite(from + tilt)) return invalid();
        orbit_offset = orbit_clamp(from + tilt) - zoom_pitch;
    }
    if (orbit_offset != 0.0F) state.value().pitch_degrees = orbit_clamp(zoom_pitch + orbit_offset);
    const float length = std::hypot(step.pan.x, step.pan.y);
    const float modifier = step.pan_speed_scale
        * (step.pan.push_scroll ? constants_.push_scroll_speed_modifier : 1.0F);
    const float start_scale = state_.pan_speed * modifier;
    const float goal_speed = pan_speed_at_distance(constants_, goal.value().distance);
    const float goal_scale = goal_speed * modifier;
    if (!std::isfinite(start_scale) || !std::isfinite(goal_scale)) return invalid();
    // A request is a fraction of the maximum speed (a penetration-weighted edge): it keeps its size up to one, and only a
    // diagonal beyond one is brought back to one so two keys never pan faster than one along an axis.
    const float unit = std::max(length, 1.0F);
    const PanDisplacement desired_start = length > 0.0F
        ? PanDisplacement{step.pan.x * start_scale / unit, step.pan.y * start_scale / unit}
        : PanDisplacement{};
    const PanDisplacement desired_goal = length > 0.0F
        ? PanDisplacement{step.pan.x * goal_scale / unit, step.pan.y * goal_scale / unit}
        : PanDisplacement{};
    // CAMIN-REL-1: the deceleration factor is a per-frame divisor, not seconds
    // of coast; the release time comes from it at the reference frame time.
    const float smooth_time = length > 0.0F
        ? ramp_time_seconds(constants_.scroll_acceleration_factor)
        : release_time_seconds(constants_.scroll_deceleration_factor);
    PanDisplacement velocity{};
    PanDisplacement displacement{};
    if (!integrate_pan(pan_velocity_.x, desired_start.x, desired_goal.x, smooth_time,
            constants_.distance_smooth_time, step.delta_seconds, velocity.x, displacement.x)
        || !integrate_pan(pan_velocity_.y, desired_start.y, desired_goal.y, smooth_time,
            constants_.distance_smooth_time, step.delta_seconds, velocity.y, displacement.y)) {
        return invalid();
    }
    // A drag is added once at this step's live distance; it never feeds the
    // velocity, so a release after a drag does not coast.
    auto dragged = drag_displacement(state.value(), step.drag.x, step.drag.y);
    if (!dragged) return invalid();
    displacement.x += dragged.value().x;
    displacement.y += dragged.value().y;
    // FoC translate: a mouse unit moves 1/100 of the live (smoothed) distance.
    const float translate_scale = state.value().distance * 0.01F;
    const PanDisplacement translate{step.translate_units.x * translate_scale,
                                    step.translate_units.y * translate_scale};
    if (!std::isfinite(displacement.x) || !std::isfinite(displacement.y)) return invalid();

    constexpr float to_radians = std::numbers::pi_v<float> / 180.0F;
    const float radians = step.view_yaw_degrees.value_or(yaw.value()) * to_radians;
    const float cosine = std::cos(radians);
    const float sine = std::sin(radians);
    // Translate units are in the yaw the step starts at (#5789): a grab turned
    // and dragged inside one long frame moves like the same events over many
    // short frames. Pan and drag keep reading the yaw the step ends at.
    const float start_radians = step.view_yaw_degrees.value_or(yaw_degrees_) * to_radians;
    const float start_cosine = std::cos(start_radians);
    const float start_sine = std::sin(start_radians);
    auto target = pivot_;
    const float x = target[0] + cosine * displacement.x - sine * displacement.y
        + start_cosine * translate.x - start_sine * translate.y;
    const float z = target[2] - sine * displacement.x - cosine * displacement.y
        - start_sine * translate.x - start_cosine * translate.y;
    if (!std::isfinite(x) || !std::isfinite(z)) return invalid();
    target[0] = std::clamp(x, bounds_.min_x, bounds_.max_x);
    target[2] = std::clamp(z, bounds_.min_z, bounds_.max_z);
    if (target[0] != x || target[2] != z) {
        float world_x = cosine * velocity.x - sine * velocity.y;
        float world_z = -sine * velocity.x - cosine * velocity.y;
        if (target[0] != x) world_x = 0.0F;
        if (target[2] != z) world_z = 0.0F;
        velocity = {cosine * world_x - sine * world_z,
                    -sine * world_x - cosine * world_z};
    }
    auto frame = make_frame(constants_, state.value(), yaw.value(), target,
                            tactical_frame_.width, tactical_frame_.height);
    if (!frame) return core::Result<void>::failure(frame.error());
    state_ = state.value();
    target_zoom_ = zoom.value();
    target_fov_ = fov_goal.value();
    pan_velocity_ = velocity;
    yaw_degrees_ = yaw.value();
    orbit_pitch_offset_ = orbit_offset;
    tactical_frame_ = frame.value();
    pivot_ = target;
    return core::Result<void>::success();
}

core::Result<void> BoundedTacticalController::set_viewport(
    const std::uint32_t width, const std::uint32_t height) {
    if (capture_locked_) return core::Result<void>::success();
    if (width == 0 || height == 0) {
        return core::Result<void>::failure(failure(
            diagnostic_codes::invalid_controller_request, "camera viewport must be nonempty"));
    }
    auto next = make_frame(constants_, state_, yaw_degrees_, pivot_, width, height);
    if (!next) return core::Result<void>::failure(next.error());
    tactical_frame_ = next.value();
    return core::Result<void>::success();
}

core::Result<void> BoundedTacticalController::set_target_height(const float height) {
    if (capture_locked_) return core::Result<void>::success();
    if (!std::isfinite(height)) {
        return core::Result<void>::failure(failure(
            diagnostic_codes::invalid_controller_request, "camera target height must be finite"));
    }
    auto target = pivot_;
    target[1] = height;
    auto next = make_frame(constants_, state_, yaw_degrees_, target,
                           tactical_frame_.width, tactical_frame_.height);
    if (!next) return core::Result<void>::failure(next.error());
    tactical_frame_ = next.value();
    pivot_ = target;
    return core::Result<void>::success();
}

core::Result<void> BoundedTacticalController::set_target(const float x, const float z) {
    if (capture_locked_) return core::Result<void>::success();
    if (!std::isfinite(x) || !std::isfinite(z)) {
        return core::Result<void>::failure(failure(
            diagnostic_codes::invalid_controller_request, "camera target must be finite"));
    }
    auto target = pivot_;
    target[0] = std::clamp(x, bounds_.min_x, bounds_.max_x);
    target[2] = std::clamp(z, bounds_.min_z, bounds_.max_z);
    auto next = make_frame(constants_, state_, yaw_degrees_, target,
                           tactical_frame_.width, tactical_frame_.height);
    if (!next) return core::Result<void>::failure(next.error());
    tactical_frame_ = next.value();
    pivot_ = target;
    pan_velocity_ = {};
    return core::Result<void>::success();
}

core::Result<void> BoundedTacticalController::set_zoom(const float zoom) {
    if (capture_locked_) return core::Result<void>::success();
    auto clamped = clamp_zoom(zoom);
    if (!clamped) return core::Result<void>::failure(clamped.error());
    auto state = solve(constants_, clamped.value());
    if (!state) return core::Result<void>::failure(state.error());
    state.value().yaw_degrees = yaw_degrees_;
    state.value().fov_degrees = state_.fov_degrees;
    auto next = make_frame(constants_, state.value(), yaw_degrees_, pivot_,
                           tactical_frame_.width, tactical_frame_.height);
    if (!next) return core::Result<void>::failure(next.error());
    state_ = state.value();
    target_zoom_ = clamped.value();
    orbit_pitch_offset_ = 0.0F;
    pan_velocity_ = {};
    tactical_frame_ = next.value();
    return core::Result<void>::success();
}

core::Result<void> BoundedTacticalController::set_field_of_view(const float degrees) {
    if (capture_locked_) return core::Result<void>::success();
    auto clamped = apply_fov_step(constants_, degrees, 0.0F);
    if (!clamped) return core::Result<void>::failure(clamped.error());
    State state = state_;
    state.fov_degrees = clamped.value();
    auto next = make_frame(constants_, state, yaw_degrees_, pivot_, tactical_frame_.width, tactical_frame_.height);
    if (!next) return core::Result<void>::failure(next.error());
    state_ = state;
    target_fov_ = clamped.value();
    tactical_frame_ = next.value();
    return core::Result<void>::success();
}

core::Result<void> BoundedTacticalController::lock_capture(const TacticalFrame& fixed_frame) {
    if (capture_locked_) {
        if (fixed_frame == fixed_frame_) return core::Result<void>::success();
        return core::Result<void>::failure(failure(
            diagnostic_codes::invalid_controller_request,
            "an active fixed capture cannot be replaced"));
    }
    if (!finite_frame(fixed_frame)) {
        return core::Result<void>::failure(failure(
            diagnostic_codes::invalid_controller_request, "fixed capture frame is invalid"));
    }
    fixed_frame_ = fixed_frame;
    capture_locked_ = true;
    return core::Result<void>::success();
}

core::Result<TacticalFrame> movie_frame(const TacticalFrame& tactical,
    const std::array<float, 3>& subject, const double elapsed_seconds) {
    if (!finite_frame(tactical) || !std::isfinite(elapsed_seconds) || elapsed_seconds < 0.0
        || !std::all_of(subject.begin(), subject.end(), [](const float v) { return std::isfinite(v); })) {
        return core::Result<TacticalFrame>::failure(failure(
            diagnostic_codes::invalid_controller_request, "movie camera needs a valid frame, subject and elapsed time"));
    }
    // HCB-11d: this gentle orbit is project policy, not retail shot selection.
    const double x = static_cast<double>(tactical.eye[0]) - tactical.target[0];
    const double z = static_cast<double>(tactical.eye[2]) - tactical.target[2];
    const double radius = std::max(std::hypot(x, z) * 0.5, static_cast<double>(tactical.near_plane) * 4.0);
    const double yaw = std::atan2(x, z) + std::remainder(elapsed_seconds * 0.1, 2.0 * std::numbers::pi);
    TacticalFrame result = tactical;
    result.target = subject;
    result.up = {0.0F, 1.0F, 0.0F};
    result.eye = {static_cast<float>(subject[0] + radius * std::sin(yaw)),
        static_cast<float>(subject[1] + radius * 0.2), static_cast<float>(subject[2] + radius * std::cos(yaw))};
    if (!finite_frame(result)) return core::Result<TacticalFrame>::failure(failure(
        diagnostic_codes::invalid_controller_request, "movie camera position exceeds the presentation range"));
    return core::Result<TacticalFrame>::success(result);
}

} // namespace eawr::presentation::camera
