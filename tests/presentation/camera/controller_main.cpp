#include "../../support/check.hpp"
#include "eawr/presentation/camera/controller.hpp"
#include "eawr/presentation/ui/movie_letterbox.hpp"
#include "../../../apps/viewer/src/battlecam_chase.hpp"
#include "../../../apps/viewer/src/battlecam_auto_fov.hpp"
#include "../../../apps/viewer/src/battlecam_lag.hpp"
#include "../../../apps/viewer/src/battlecam_overshoot.hpp"
#include "../../../apps/viewer/src/battlecam_pose_guard.hpp"
#include "../../../apps/viewer/src/battlecam_preview_input.hpp"
#include "../../../apps/viewer/src/battlecam_selection.hpp"
#include "../../../apps/viewer/src/battlecam_shots.hpp"
#include "../../../apps/viewer/src/battlecam_spiral.hpp"
#include "../../../apps/viewer/src/battlecam_subject.hpp"
#include "../../../apps/viewer/src/battlecam_tec.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace camera = eawr::presentation::camera;
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(bool condition, std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAILED: ");
}
void close(float actual, float expected, std::string_view message, float tolerance = 1e-3F) {
    expect(std::abs(actual - expected) <= tolerance, message);
}

camera::Constants constants() {
    camera::Constants c;
    c.distance_min = 100.0F;
    c.distance_max = 200.0F;
    c.distance_default = 100.0F;
    c.distance_per_mouse_unit = 50.0F;
    c.pitch_min = 45.0F;
    c.pitch_max = 45.0F;
    c.pitch_default = 45.0F;
    c.pitch_when_zoomed_in = 45.0F;
    c.yaw_min = -180.0F;
    c.yaw_max = 180.0F;
    c.yaw_per_mouse_unit = 90.0F;
    // Negative like FoC's space -1.5: a positive (screen-up) unit tilts toward the horizon.
    c.pitch_per_mouse_unit = -90.0F;
    c.fov_min = 55.0F;
    c.fov_max = 55.0F;
    c.fov_default = 55.0F;
    c.near_clip = 1.0F;
    c.far_clip = 1000.0F;
    c.tactical_min_scroll_speed = 10.0F;
    // The held-key rate is maximum x 0.03 x distance / 100: 10 at distance 100 and 20 at 200 (the rates the tests expect).
    c.tactical_max_scroll_speed = 1000.0F / 3.0F;
    c.push_scroll_speed_modifier = 2.0F;
    return c;
}
camera::SourceTargetBounds bounds() {
    return {-30.0F, 70.0F, -80.0F, 20.0F,
            "maps/explicit-camera-bounds.json", "synthetic-map", "authored target rectangle"};
}
camera::BoundedTacticalController make(std::array<float, 3> target = {0.0F, 5.0F, 0.0F},
                                       float yaw = 0.0F) {
    auto result = camera::BoundedTacticalController::create(
        constants(), bounds(), target, 0.0F, yaw, 1280, 720);
    expect(result.has_value(), "valid bounded controller creates");
    return result.value();
}

void test_bounds_and_basis() {
    auto initially_rotated = make({0.0F, 5.0F, 0.0F}, 45.0F);
    close(initially_rotated.state().yaw_degrees, 45.0F,
          "solved state exposes the requested initial yaw");
    auto c = make();
    expect(c.render_bounds() == camera::RenderTargetBounds{-30.0F, 70.0F, -20.0F, 80.0F},
           "asymmetric source Y is inverted exactly once");
    expect(c.source_bounds().source_id == "synthetic-map", "provenance retained");
    expect(c.advance({{1.0F, 0.0F, false}, 0.0F, 0.0F, 1.0F}).has_value(),
           "yaw zero right pan accepted");
    close(c.frame().target[0], 10.0F, "yaw zero right is +X");
    close(c.frame().target[2], 0.0F, "yaw zero right leaves Z");
    expect(c.advance({{0.0F, 1.0F, false}, 0.0F, 0.0F, 1.0F}).has_value(),
           "yaw zero up pan accepted");
    close(c.frame().target[2], -10.0F, "yaw zero up is -Z");
    expect(c.advance({{1.0F, 0.0F, false}, 0.0F, 1.0F, 1.0F}).has_value(),
           "rotation and pan accepted in same step");
    close(c.yaw_degrees(), 90.0F, "yaw updated first");
    close(c.state().yaw_degrees, 90.0F, "solved state exposes the updated yaw");
    close(c.frame().target[0], 10.0F, "yaw 90 right leaves X");
    close(c.frame().target[2], -20.0F, "yaw 90 right is -Z");
    expect(c.advance({{0.0F, 1.0F, false}, 0.0F, 0.0F, 1.0F}).has_value(),
           "yaw 90 up pan accepted");
    close(c.frame().target[0], 0.0F, "yaw 90 up is -X");
    close(c.frame().target[1], 5.0F, "target elevation preserved");
}

void test_corners_and_cancellation() {
    auto c = make({69.0F, 2.0F, -19.0F});
    expect(c.advance({{1.0F, 1.0F, false}, 0.0F, 0.0F, 100.0F}).has_value(),
           "diagonal reaches corner");
    close(c.frame().target[0], 70.0F, "right edge clamps");
    close(c.frame().target[2], -20.0F, "near edge clamps");
    const auto at_corner = c.frame();
    expect(c.advance({{1.0F, 1.0F, false}, 0.0F, 0.0F, 100.0F}).has_value(),
           "outward pan accepted");
    expect(c.frame() == at_corner, "outward motion has no stored velocity");
    expect(c.advance({{-1.0F, 0.0F, false}, 0.0F, 0.0F, 1.0F}).has_value(),
           "inward pan accepted immediately");
    close(c.frame().target[0], 60.0F, "outward motion does not delay inward motion");
    auto far = make({-100.0F, 0.0F, 1000.0F});
    close(far.frame().target[0], -30.0F, "initial X clamps");
    close(far.frame().target[2], 80.0F, "initial Z clamps once");
    const std::array<std::array<float, 3>, 4> corners{{
        {-30.0F, 0.0F, -20.0F}, {-30.0F, 0.0F, 80.0F},
        {70.0F, 0.0F, -20.0F}, {70.0F, 0.0F, 80.0F},
    }};
    for (const auto& corner : corners) {
        auto at = make(corner);
        const float x_out = corner[0] < 0.0F ? -1.0F : 1.0F;
        const float y_out = corner[2] < 0.0F ? 1.0F : -1.0F;
        expect(at.advance({{x_out, y_out, false}, 0.0F, 0.0F, 1.0F}).has_value(),
               "outward pan at every corner accepted");
        expect(at.frame().target == corner, "all four corners remain clamped");
    }
}

void test_zoom_and_push() {
    auto c = make();
    expect(c.advance({{1.0F, 0.0F, true}, 1.0F, 0.0F, 1.0F}).has_value(),
           "wheel and push pan accepted together");
    close(c.state().zoom, 0.5F, "wheel applies before pan");
    close(c.state().pan_speed, 15.0F, "pan speed uses new zoom");
    close(c.frame().target[0], 30.0F, "push modifier applies to new pan speed");
    const auto before = c.frame();
    expect(c.advance({}).has_value(), "zero input accepted");
    expect(c.frame() == before, "zero input does not drift");
}

void test_atomic_rejections() {
    constexpr float inf = std::numeric_limits<float>::infinity();
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    auto b = bounds();
    b.min_x = b.max_x;
    expect(!camera::BoundedTacticalController::create(constants(), b, {0,0,0}, 0, 0, 1, 1),
           "degenerate bounds rejected");
    b = bounds(); b.min_y = 30.0F;
    expect(!camera::BoundedTacticalController::create(constants(), b, {0,0,0}, 0, 0, 1, 1),
           "inverted bounds rejected");
    b = bounds(); b.max_y = inf;
    expect(!camera::BoundedTacticalController::create(constants(), b, {0,0,0}, 0, 0, 1, 1),
           "nonfinite bounds rejected");
    b = bounds(); b.authority.clear();
    expect(!camera::BoundedTacticalController::create(constants(), b, {0,0,0}, 0, 0, 1, 1),
           "unproven bounds rejected");
    expect(!camera::BoundedTacticalController::create(constants(), bounds(), {nan,0,0}, 0, 0, 1, 1),
           "nonfinite initial target rejected");
    auto c = make();
    const auto original_frame = c.frame();
    const auto original_state = c.state();
    const float original_yaw = c.yaw_degrees();
    const camera::TacticalStep bad_steps[]{
        {{1,0,false}, nan, 1, 1}, {{1,0,false}, 0, inf, 1},
        {{1,0,false}, 0, 0, -1}, {{inf,0,false}, 0, 0, 1},
        {{2,0,false}, 0, 0, 1}, {{1,0,false}, 0, 0, inf},
        {{1,0,false}, 0, 0, std::numeric_limits<float>::max()},
    };
    for (const auto& step : bad_steps) {
        expect(!c.advance(step), "invalid or overflowing step rejected");
        expect(c.frame() == original_frame && c.state() == original_state
                   && c.yaw_degrees() == original_yaw,
               "rejected step keeps full controller state");
    }
}

void test_fixed_capture() {
    auto c = make();
    auto fixed = c.frame();
    fixed.width = 640; fixed.height = 480;
    fixed.target = {31.0F, 7.0F, -19.0F};
    fixed.eye = {17.0F, 250.0F, 333.0F};
    fixed.up = {0.0F, 0.5F, 0.5F};
    fixed.vertical_fov_degrees = 37.0F;
    fixed.near_plane = 3.0F; fixed.far_plane = 900.0F;
    auto invalid = fixed; invalid.eye[0] = std::numeric_limits<float>::infinity();
    expect(!c.lock_capture(invalid) && !c.capture_locked(), "bad capture rejected atomically");
    const auto tactical_before = c.tactical_frame();
    expect(c.lock_capture(fixed).has_value(), "fixed capture locks");
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    expect(c.advance({{nan, nan, true}, nan, nan, nan}).has_value(),
           "locked interaction ignored before validation");
    expect(c.frame() == fixed, "fixed frame preserved exactly");
    expect(c.tactical_frame() == tactical_before, "tactical frame paused during capture");
    expect(c.set_viewport(1920, 1080).has_value(), "locked resize is ignored");
    expect(c.frame() == fixed && c.tactical_frame() == tactical_before,
           "locked resize preserves the submitted frame and tactical state exactly");
    auto replacement = fixed; replacement.width = 1920;
    expect(!c.lock_capture(replacement), "active capture cannot be replaced");
    expect(c.frame() == fixed, "rejected replacement preserves fixed frame");
    expect(c.lock_capture(fixed).has_value(), "same fixed capture is idempotent");
    c.unlock_capture();
    expect(c.frame() == tactical_before, "unlock restores tactical frame exactly");
}

void test_viewport_transaction() {
    auto c = make();
    const auto before = c.frame();
    expect(!c.set_viewport(0, 1080), "empty viewport rejected");
    expect(c.frame() == before, "rejected viewport preserves complete frame");
    expect(c.set_viewport(1920, 1080).has_value(), "valid viewport accepted");
    expect(c.frame().width == 1920 && c.frame().height == 1080,
           "new viewport published together");
    expect(c.frame().target == before.target && c.frame().eye == before.eye,
           "resize preserves pose");
}
// #195: a window resize widens or narrows the view and never squashes it.
// The renderer sets a vertical-FOV perspective and Godot takes the aspect from
// the viewport every frame, so a resize must publish only the new size: the
// vertical FOV, clip planes and pose stay, and the horizontal extent follows
// the aspect (ultrawide sees more at the sides, 5:4 less).
void test_viewport_aspect() {
    auto c = make();
    const auto before = c.frame();
    constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 7> sizes{{
        {1920, 1080}, {2560, 1080}, {3440, 1440}, {5120, 1440}, {1280, 1024}, {1000, 800}, {1280, 720}}};
    for (const auto& [width, height] : sizes) {
        expect(c.set_viewport(width, height).has_value(), "aspect resize accepted");
        const auto& frame = c.frame();
        expect(frame.width == width && frame.height == height, "aspect resize publishes the new size");
        expect(frame.vertical_fov_degrees == before.vertical_fov_degrees && frame.near_plane == before.near_plane &&
                   frame.far_plane == before.far_plane,
               "aspect resize keeps the vertical FOV and clip planes");
        expect(frame.eye == before.eye && frame.target == before.target && frame.up == before.up,
               "aspect resize keeps the pose");
    }
    expect(c.frame() == before, "back at 1280x720 the frame is the original");
}
void test_target_height() {
    auto c = make();
    const auto before = c.frame();
    expect(!c.set_target_height(std::numeric_limits<float>::infinity()), "non-finite height rejected");
    expect(c.frame() == before, "rejected height preserves the frame");
    expect(c.set_target_height(42.0F).has_value(), "finite height accepted");
    close(c.frame().target[1], 42.0F, "target moves to the requested height");
    close(c.frame().eye[1] - c.frame().target[1], before.eye[1] - before.target[1],
          "eye keeps its offset above the target");
    expect(c.frame().target[0] == before.target[0] && c.frame().target[2] == before.target[2]
           && c.frame().eye[0] == before.eye[0] && c.frame().eye[2] == before.eye[2]
           && c.state() == make().state(), "height leaves X/Z, zoom, pitch and yaw unchanged");
    const auto raised = c.frame();
    expect(c.lock_capture(before).has_value() && c.set_target_height(-7.0F).has_value()
           && c.tactical_frame() == raised, "locked capture ignores height changes");
}

// TSC-04: a story cinematic hands back to the player's camera at its farthest zoom, set at once.
void test_set_zoom() {
    auto c = make();
    const auto before = c.frame();
    expect(!c.set_zoom(std::numeric_limits<float>::quiet_NaN()), "non-finite zoom rejected");
    expect(c.frame() == before, "rejected zoom preserves the frame");
    expect(c.set_zoom(camera::max_zoom).has_value(), "farthest zoom accepted");
    const auto direct = camera::BoundedTacticalController::create(
        constants(), bounds(), {0.0F, 5.0F, 0.0F}, camera::max_zoom, 0.0F, 1280, 720);
    expect(direct.has_value() && c.frame() == direct.value().frame() && c.state() == direct.value().state()
           && c.target_zoom() == camera::max_zoom,
           "set_zoom gives at once the frame of a controller created at that zoom");
    const auto zoomed = c.frame();
    expect(c.lock_capture(before).has_value() && c.set_zoom(camera::min_zoom).has_value()
           && c.tactical_frame() == zoomed, "locked capture ignores zoom changes");
}

void test_zoom_inertia_and_pitch() {
    auto values = constants();
    values.distance_smooth_time = 0.2F;
    values.pitch_min = 20.0F;
    values.pitch_max = 60.0F;
    values.pitch_default = 60.0F;
    values.pitch_when_zoomed_in = 20.0F;
    values.pitch_zoom_begin_fraction = 1.0F;
    const auto create = [&] {
        return camera::BoundedTacticalController::create(values, bounds(),
            {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
    };
    auto once = create();
    expect(once.advance({{}, 1.0F, 0.0F, 0.2F}).has_value(), "eased wheel step accepted");
    const float fraction = 1.0F - std::exp(-1.0F);
    close(once.target_zoom(), 0.5F, "wheel updates target zoom immediately");
    close(once.state().distance, 100.0F + 50.0F * fraction,
          "one smooth time travels 63 percent of the distance step");
    close(once.state().pitch_degrees, 20.0F + 40.0F * once.state().zoom,
          "pitch follows the eased zoom distance");
    for (const int fps : {30, 144}) {
        auto stepped = create();
        expect(stepped.advance({{}, 1.0F, 0.0F, 0.0F}).has_value(),
               "wheel updates target without moving on zero duration");
        for (int frame = 0; frame < fps; ++frame) {
            expect(stepped.advance({{}, 0.0F, 0.0F, 0.2F / fps}).has_value(),
                   "easing frame accepted");
        }
        expect(std::abs(stepped.state().distance - once.state().distance) < 0.01F,
               "30 and 144 fps agree with a single smooth-time step");
    }
    expect(once.advance({{}, 1000.0F, 0.0F, 100.0F}).has_value(),
           "far limit accepted");
    expect(once.target_zoom() == 1.0F && once.state().distance <= values.distance_max,
           "zoom does not overshoot the far limit");
    expect(once.advance({{}, -1000.0F, 0.0F, 100.0F}).has_value(),
           "near limit accepted");
    expect(once.target_zoom() == 0.0F && once.state().distance >= values.distance_min,
           "zoom does not overshoot the near limit");

    values.use_splines = true;
    values.distance_spline = {{0.0F, 100.0F}, {0.25F, 110.0F}, {1.0F, 200.0F}};
    values.pitch_spline = {{0.0F, 20.0F}, {0.25F, 50.0F}, {1.0F, 60.0F}};
    auto spline = create();
    expect(spline.advance({{}, 2.0F, 0.0F, 0.2F}).has_value(),
           "spline zoom step accepted");
    close(spline.state().distance, 100.0F + 100.0F * fraction,
          "spline target distance eases by the same fraction");
    close(spline.state().pitch_degrees,
          camera::evaluate_spline(values.pitch_spline, spline.state().zoom).value(),
          "pitch spline follows the live distance's inverse spline fraction");
}

void test_scroll_ramp() {
    auto values = constants();
    values.scroll_acceleration_factor = 0.2F;
    values.scroll_deceleration_factor = 2.0F;
    auto c = camera::BoundedTacticalController::create(values, bounds(),
        {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
    expect(c.advance({{1.0F, 0.0F, false}, 0.0F, 0.0F, 0.2F}).has_value(),
           "scroll acceleration step accepted");
    const float speed = 10.0F;
    // CAMIN-REL-1 at the 60 Hz reference: factor 0.2 reaches full speed in five
    // frames, so the lag is 4 + 3 + 2 + 1 = 10 fifths = 2 frames; factor 2 brakes
    // for 1 / (2 - 1) = 1 frame of the release speed.
    const float ramp_time = 2.0F / 60.0F;
    const float brake_time = 1.0F / 60.0F;
    const float rise = 1.0F - std::exp(-0.2F / ramp_time);
    const float first = speed * (0.2F - ramp_time * rise);
    close(c.frame().target[0], first, "scroll accelerates at the per-frame factor");
    expect(c.advance({{}, 0.0F, 0.0F, 0.4F}).has_value(),
           "scroll release step accepted");
    close(c.frame().target[0], first + speed * (1.0F - std::exp(-0.2F / ramp_time)) * brake_time
          * (1.0F - std::exp(-0.4F / brake_time)),
          "scroll release coasts the per-frame braking time");
    expect(c.frame().target[0] > first, "release does not stop immediately");
    for (const int fps : {30, 144}) {
        auto stepped = camera::BoundedTacticalController::create(values, bounds(),
            {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
        for (int frame = 0; frame < fps; ++frame) {
            expect(stepped.advance({{1.0F, 0.0F, false}, 0.0F, 0.0F, 0.2F / fps}).has_value(),
                   "scroll acceleration substep accepted");
        }
        for (int frame = 0; frame < fps; ++frame) {
            expect(stepped.advance({{}, 0.0F, 0.0F, 0.4F / fps}).has_value(),
                   "scroll deceleration substep accepted");
        }
        expect(std::abs(stepped.frame().target[0] - c.frame().target[0]) < 0.01F,
               "scroll travel agrees at 30 and 144 fps");
    }
    values.scroll_acceleration_factor = 0.08F;
    values.scroll_deceleration_factor = 1.5F;
    auto foc = camera::BoundedTacticalController::create(values, bounds(),
        {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
    expect(foc.advance({{1.0F, 0.0F, false}, 0.0F, 0.0F, 0.2F}).has_value(),
           "FoC pan start accepted");
    const float at_release = foc.frame().target[0];
    expect(foc.advance({{}, 0.0F, 0.0F, 0.2F}).has_value(),
           "FoC pan release accepted");
    const float first_coast = foc.frame().target[0] - at_release;
    expect(first_coast > 0.0F && first_coast < 0.55F,
           "FoC release loses nearly all speed within 0.2 seconds");
    const float after_release = foc.frame().target[0];
    expect(foc.advance({{}, 0.0F, 0.0F, 0.2F}).has_value(),
           "FoC pan later idle step accepted");
    expect(foc.frame().target[0] - after_release < 0.02F,
           "FoC release does not coast for seconds");
}

// CAMIN-REL-1: the original steps ramp and release once per rendered frame;
// the remake matches its travel at a 60 Hz reference and stays frame-rate
// independent. Stock FoC (0.08 / 1.5) ramps with a 0.096 s lag and coasts
// 0.033 s; Remake 5.0 (0.65 / 1.15) ramps with a 0.006 s lag and coasts 0.111 s.
void test_scroll_release_law() {
    const camera::SourceTargetBounds wide{-1000.0F, 1000.0F, -1000.0F, 1000.0F,
        "maps/wide-camera-bounds.json", "synthetic-map", "authored target rectangle"};
    constexpr double speed = 10.0;
    struct Data { float acceleration; float deceleration; };
    for (const Data data : {Data{0.08F, 1.5F}, Data{0.65F, 1.15F}}) {
        // Per-frame law at 60 Hz: speed in units per frame is speed / 60.
        double lag_frames = 0.0;
        for (int k = 1; k * data.acceleration < 1.0F; ++k) lag_frames += 1.0 - k * data.acceleration;
        double coast_frames = 0.0;
        for (double v = 1.0, i = 0; i < 4000; ++i) { v /= data.deceleration; coast_frames += v; }
        auto values = constants();
        values.scroll_acceleration_factor = data.acceleration;
        values.scroll_deceleration_factor = data.deceleration;
        for (const int fps : {30, 60, 144}) {
            auto c = camera::BoundedTacticalController::create(values, wide,
                {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
            const float seconds = 1.0F / static_cast<float>(fps);
            for (int frame = 0; frame < fps * 2; ++frame) {
                expect(c.advance({{1.0F, 0.0F, false}, 0.0F, 0.0F, seconds}).has_value(),
                       "scroll hold frame accepted");
            }
            const float held = c.frame().target[0];
            close(held, static_cast<float>(speed * (2.0 - lag_frames / 60.0)), "ramp lag matches the per-frame law",
                  0.02F);
            for (int frame = 0; frame < fps * 2; ++frame) {
                expect(c.advance({{}, 0.0F, 0.0F, seconds}).has_value(),
                       "scroll release frame accepted");
            }
            close(c.frame().target[0] - held, static_cast<float>(speed * coast_frames / 60.0),
                  "release coast matches the per-frame law at 30, 60 and 144 fps", 0.02F);
        }
    }
    auto instant = constants();
    instant.scroll_acceleration_factor = 1.0F;
    instant.scroll_deceleration_factor = 1.0F;
    auto c = camera::BoundedTacticalController::create(instant, bounds(),
        {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
    expect(c.advance({{1.0F, 0.0F, false}, 0.0F, 0.0F, 0.1F}).has_value(), "instant hold accepted");
    const float held = c.frame().target[0];
    expect(c.advance({{}, 0.0F, 0.0F, 1.0F}).has_value() && c.frame().target[0] == held,
           "a factor of 1 or less brakes at once");
}

void test_boundary_diagonal_frame_rate() {
    auto values = constants();
    values.scroll_acceleration_factor = 0.2F;
    const auto travel = [&](int fps) {
        auto c = camera::BoundedTacticalController::create(values, bounds(),
            {70.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
        for (int frame = 0; frame < fps; ++frame) {
            expect(c.advance({{1.0F, -1.0F, false}, 0.0F, 0.0F, 1.0F / fps}).has_value(),
                   "diagonal pan at right boundary accepted");
        }
        close(c.frame().target[0], 70.0F, "blocked X stays on the right boundary");
        return c.frame().target[2];
    };
    const float at_30 = travel(30);
    const float at_60 = travel(60);
    const float at_144 = travel(144);
    expect(std::abs(at_30 - at_60) < 0.02F && std::abs(at_60 - at_144) < 0.02F,
           "unblocked diagonal travel agrees at 30, 60 and 144 fps");
    expect(at_144 > 5.0F, "unblocked diagonal keeps accelerating along Z");
}

void test_concurrent_zoom_pan_frame_rate() {
    auto values = constants();
    values.distance_smooth_time = 0.21F;
    values.scroll_acceleration_factor = 0.08F;
    values.tactical_max_scroll_speed = 100.0F;
    const camera::SourceTargetBounds wide{-1000.0F, 1000.0F, -1000.0F, 1000.0F,
        "maps/wide-camera-bounds.json", "synthetic-map", "authored target rectangle"};
    const auto travel = [&](int fps) {
        auto c = camera::BoundedTacticalController::create(values, wide,
            {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
        expect(c.advance({{}, 2.0F, 0.0F, 0.0F}).has_value(),
               "zoom request starts without elapsed time");
        for (int frame = 0; frame < fps; ++frame) {
            expect(c.advance({{1.0F, 0.0F, false}, 0.0F, 0.0F, 0.2F / fps}).has_value(),
                   "concurrent zoom and pan accepted");
        }
        return c.frame().target[0];
    };
    const float at_30 = travel(30);
    const float at_60 = travel(60);
    const float at_144 = travel(144);
    expect(std::abs(at_30 - at_60) < 0.02F && std::abs(at_60 - at_144) < 0.02F,
           "concurrent zoom and pan travel agrees at 30, 60 and 144 fps");
    expect(std::abs(at_30 - travel(1)) < 0.02F,
           "one long concurrent step agrees with frame steps");
}

void test_flat_distance_spline_idle_pitch() {
    auto values = constants();
    values.use_splines = true;
    values.distance_spline = {{0.0F, 100.0F}, {0.3F, 150.0F},
                              {0.7F, 150.0F}, {1.0F, 200.0F}};
    values.pitch_min = 20.0F;
    values.pitch_max = 60.0F;
    values.pitch_spline = {{0.0F, 20.0F}, {1.0F, 60.0F}};
    auto c = camera::BoundedTacticalController::create(values, bounds(),
        {0.0F, 0.0F, 0.0F}, 0.5F, 0.0F, 1280, 720).value();
    const auto initial = c.state();
    close(initial.distance, 150.0F, "flat spline starts at its plateau distance");
    close(initial.pitch_degrees, 40.0F, "flat spline starts at the requested pitch");
    expect(c.advance({{}, 0.0F, 0.0F, 1.0F / 60.0F}).has_value(),
           "idle flat-spline frame accepted");
    close(c.state().zoom, initial.zoom, "idle flat spline keeps its zoom fraction");
    close(c.state().pitch_degrees, initial.pitch_degrees, "idle flat spline keeps its pitch");
}
} // namespace

// A pointer drag is a displacement in viewport heights: one physical drag
// travels the same at any frame rate, clamps to the bounds and never coasts.
void test_drag_displacement_frame_rate() {
    // #515: Fov_Default 55 is FoC's horizontal angle on 4:3; the frame draws that screen's vertical
    // angle, whose half-angle tangent is 3/4 of tan(27.5 degrees).
    const float screen = 2.0F * 100.0F * 0.75F * std::tan(27.5F * std::numbers::pi_v<float> / 180.0F);
    const float expected = 400.0F / 720.0F * screen;
    for (const int rate : {30, 60, 144}) {
        auto c = make();
        const float seconds = 1.0F / static_cast<float>(rate);
        bool ok = true;
        for (int frame = 0; frame < rate; ++frame) {
            camera::TacticalStep step{};
            step.delta_seconds = seconds;
            step.drag = {400.0F * seconds / 720.0F, 0.0F};
            ok = c.advance(step).has_value() && ok;
        }
        expect(ok, "drag steps accepted");
        expect(std::abs(c.frame().target[0] - expected) <= 1e-2F,
               "same physical drag travels the same at 30, 60 and 144 fps");
        close(c.frame().target[2], 0.0F, "horizontal drag leaves Z");
        const auto released = c.frame();
        expect(c.advance({{}, 0.0F, 0.0F, 1.0F}).has_value() && c.frame() == released,
               "a drag leaves no velocity to coast");
    }
    auto turned = make({0.0F, 5.0F, 0.0F}, 90.0F);
    expect(turned.advance({{}, 0.0F, 0.0F, 0.0F, {0.0F, 0.25F}}).has_value(),
           "zero-duration drag still applies");
    close(turned.frame().target[0], -0.25F * screen, "yaw 90 drag up is -X");
    auto edge = make();
    expect(edge.advance({{}, 0.0F, 0.0F, 0.0F, {10.0F, 0.0F}}).has_value(), "long drag accepted");
    close(edge.frame().target[0], 70.0F, "drag clamps to the target bounds");
    const auto before = edge.frame();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    expect(!edge.advance({{}, 0.0F, 0.0F, 0.0F, {nan, 0.0F}}) && edge.frame() == before,
           "non-finite drag rejected atomically");
}

// The project pan speed scale multiplies the eased pan (held, edge and push)
// but not the drag, and it halves travel at any frame rate.
void test_pan_speed_scale() {
    auto c = make();
    camera::TacticalStep half{{1.0F, 0.0F, false}, 0.0F, 0.0F, 1.0F};
    half.pan_speed_scale = 0.5F;
    expect(c.advance(half).has_value(), "half-speed pan accepted");
    close(c.frame().target[0], 5.0F, "a 0.5 scale halves the XML pan speed");
    close(c.state().pan_speed, 10.0F, "the solved state keeps the XML pan speed");
    half.pan.push_scroll = true;
    expect(c.advance(half).has_value(), "half-speed push pan accepted");
    close(c.frame().target[0], 15.0F, "the scale also applies under the push modifier");
    auto dragged = make();
    camera::TacticalStep drag{};
    drag.drag = {0.25F, 0.0F};
    drag.pan_speed_scale = 0.5F;
    expect(dragged.advance(drag).has_value(), "scaled drag accepted");
    // #515: Fov_Default 55 is FoC's horizontal angle on 4:3; the frame draws that screen's vertical
    // angle, whose half-angle tangent is 3/4 of tan(27.5 degrees).
    const float screen = 2.0F * 100.0F * 0.75F * std::tan(27.5F * std::numbers::pi_v<float> / 180.0F);
    close(dragged.frame().target[0], 0.25F * screen, "a drag keeps its screen-matched scale");

    auto values = constants();
    values.scroll_acceleration_factor = 0.08F;
    values.scroll_deceleration_factor = 1.5F;
    const camera::SourceTargetBounds wide{-1000.0F, 1000.0F, -1000.0F, 1000.0F,
        "maps/wide-camera-bounds.json", "synthetic-map", "authored target rectangle"};
    const auto travel = [&](const int fps, const float scale) {
        auto eased = camera::BoundedTacticalController::create(values, wide,
            {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
        for (int frame = 0; frame < fps; ++frame) {
            camera::TacticalStep step{{1.0F, 0.0F, false}, 0.0F, 0.0F, 0.5F / fps};
            step.pan_speed_scale = scale;
            expect(eased.advance(step).has_value(), "eased scaled pan frame accepted");
        }
        for (int frame = 0; frame < fps; ++frame) {
            camera::TacticalStep step{{}, 0.0F, 0.0F, 0.5F / fps};
            step.pan_speed_scale = scale;
            expect(eased.advance(step).has_value(), "eased scaled release frame accepted");
        }
        return eased.frame().target[0];
    };
    const float full = travel(60, 1.0F);
    for (const int fps : {30, 60, 144}) {
        close(travel(fps, 0.5F), 0.5F * full,
              "a 0.5 scale halves eased pan and coast at 30, 60 and 144 fps", 0.02F);
    }

    const auto before = c.frame();
    for (const float bad : {0.0F, -0.5F, std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity()}) {
        camera::TacticalStep step{{1.0F, 0.0F, false}, 0.0F, 0.0F, 1.0F};
        step.pan_speed_scale = bad;
        expect(!c.advance(step) && c.frame() == before,
               "a nonpositive or non-finite pan scale is rejected atomically");
    }
}


// #9386: the real controller driven for three seconds with a held key (60 fps), stock and AAW-like rows (the authored maximum 4000
// and 17250, minimum 1000), space (200..1900 / 200..2100) at the opening distance and zoomed out, and land (170..460, no
// table scale). The distance per second is the original's rate: maximum x 0.03 x distance / 100 (the ramp costs about 0.1 s of
// the three). The rows are printed for the PR table.
void test_three_second_held_key_rates() {
    struct Row { const char* name; float maximum; float dmin; float dmax; float distance; };
    const std::array<Row, 8> rows{{
        {"stock space opening", 4000.0F, 200.0F, 1900.0F, 1200.0F}, {"stock space zoomed out", 4000.0F, 200.0F, 1900.0F, 1900.0F},
        {"aaw space opening", 17250.0F, 200.0F, 2100.0F, 1320.0F}, {"aaw space zoomed out", 17250.0F, 200.0F, 2100.0F, 2100.0F},
        {"stock land opening", 4000.0F, 170.0F, 460.0F, 460.0F}, {"stock land zoomed in", 4000.0F, 170.0F, 460.0F, 170.0F},
        {"aaw land opening", 17250.0F, 170.0F, 460.0F, 460.0F}, {"aaw land zoomed in", 17250.0F, 170.0F, 460.0F, 170.0F}}};
    const camera::SourceTargetBounds huge{-1.0e6F, 1.0e6F, -1.0e6F, 1.0e6F,
        "maps/huge-camera-bounds.json", "synthetic-map", "authored target rectangle"};
    for (const Row& row : rows) {
        auto values = constants();
        values.tactical_min_scroll_speed = 1000.0F;
        values.tactical_max_scroll_speed = row.maximum;
        values.distance_min = row.dmin;
        values.distance_max = row.dmax;
        values.distance_default = row.distance;
        values.distance_smooth_time = 0.0F;
        values.scroll_acceleration_factor = 0.08F;
        values.scroll_deceleration_factor = 1.5F;
        const float zoom = (row.distance - row.dmin) / (row.dmax - row.dmin);
        auto c = camera::BoundedTacticalController::create(values, huge, {0.0F, 0.0F, 0.0F}, zoom, 0.0F, 1280, 720).value();
        for (int frame = 0; frame < 180; ++frame) {
            expect(c.advance({{1.0F, 0.0F, false}, 0.0F, 0.0F, 1.0F / 60.0F}).has_value(), "held key frame accepted");
        }
        const float rate = row.maximum * 0.03F * row.distance * 0.01F;
        const float per_second = c.frame().target[0] / 3.0F;
        std::cout << "PAN3S " << row.name << " distance " << row.distance << " units_per_second " << per_second
                  << " rate " << rate << '\n';
        expect(per_second > 0.95F * rate && per_second <= rate * 1.0001F, "three seconds of a held key travel the original's rate");
    }
}

camera::TacticalStep orbit(const float pitch_units, const float yaw_units = 0.0F,
                           const camera::OrbitPitchRange range = camera::land_orbit_pitch_range) {
    camera::TacticalStep step{{}, 0.0F, yaw_units, 0.0F};
    step.orbit_pitch_units = pitch_units;
    step.orbit_pitch_range = range;
    return step;
}

// Orbit pitch: Pitch_Per_Mouse_Unit degrees per unit (FoC), clamped to the
// mode's range, kept after the drag, and cleared only by a new controller.
void test_orbit_pitch_limits_and_persistence() {
    auto c = make();
    close(c.state().pitch_degrees, 45.0F, "the fixture's zoom-linked pitch is 45");
    expect(c.advance(orbit(-0.1F)).has_value(), "orbit pitch accepted");
    close(c.state().pitch_degrees, 54.0F, "one unit tilts Pitch_Per_Mouse_Unit degrees");
    close(c.orbit_pitch_offset(), 9.0F, "the orbit is held as an offset");
    close(c.frame().eye[1] - c.frame().target[1],
          100.0F * std::sin(54.0F * std::numbers::pi_v<float> / 180.0F),
          "the eye follows the orbited pitch");
    expect(c.advance({{}, 0.0F, 0.0F, 1.0F}).has_value(), "idle step after the drag");
    close(c.state().pitch_degrees, 54.0F, "the orbited pitch is kept after release");
    expect(c.advance(orbit(-1.0F)).has_value(), "orbit past overhead accepted");
    close(c.state().pitch_degrees, camera::land_orbit_pitch_range.max_degrees,
          "land orbit stops near overhead");
    expect(c.advance(orbit(0.05F)).has_value(), "orbit back from the limit accepted");
    close(c.state().pitch_degrees, 80.5F, "motion back from the limit responds at once");
    expect(c.advance(orbit(2.0F)).has_value(), "orbit past the horizon accepted");
    close(c.state().pitch_degrees, camera::land_orbit_pitch_range.min_degrees,
          "land orbit stops near horizontal");
    expect(c.frame().eye[1] > c.frame().target[1], "a land orbit never looks up from below");

    // Space: FoC's Space_Mode range, -10..85 with a 45-degree start here.
    auto space_values = constants();
    space_values.pitch_min = -10.0F;
    space_values.pitch_max = 85.0F;
    const auto space_range = camera::space_orbit_pitch_range(space_values);
    expect(space_range == camera::OrbitPitchRange{-10.0F, 85.0F}, "space range is Pitch_Min..Pitch_Max");
    auto space = camera::BoundedTacticalController::create(space_values, bounds(),
        {0.0F, 5.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
    expect(space.advance(orbit(0.6F, 0.0F, space_range)).has_value(),
           "space orbit below the plane accepted");
    close(space.state().pitch_degrees, -9.0F, "space orbit passes under the plane");
    expect(space.frame().eye[1] < space.frame().target[1], "the eye is below the target plane");
    expect(space.advance(orbit(1.0F, 0.0F, space_range)).has_value(),
           "space orbit toward straight up accepted");
    close(space.state().pitch_degrees, -10.0F, "space orbit stops at Pitch_Min");
    expect(space.advance(orbit(-3.0F, 0.0F, space_range)).has_value(),
           "space orbit toward straight down accepted");
    close(space.state().pitch_degrees, 85.0F, "space orbit stops at Pitch_Max");
    auto wide = space_values;
    wide.pitch_min = -90.0F;
    wide.pitch_max = 90.0F;
    expect(camera::space_orbit_pitch_range(wide) == camera::OrbitPitchRange{-89.0F, 89.0F},
           "a wider XML range stops 1 degree short of vertical");

    // FoC Land_Mode: Pitch_Per_Mouse_Unit 0, so the controller itself never tilts
    // (the land map bridge adds the #348 project rate as a host tilt).
    auto flat_values = constants();
    flat_values.pitch_per_mouse_unit = 0.0F;
    auto flat = camera::BoundedTacticalController::create(flat_values, bounds(),
        {0.0F, 5.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
    expect(flat.advance(orbit(-40.0F, 0.0F)).has_value(), "a land vertical drag is accepted");
    close(flat.state().pitch_degrees, 45.0F, "zero Pitch_Per_Mouse_Unit keeps the pitch");
    close(flat.orbit_pitch_offset(), 0.0F, "and holds no orbit");
    auto clearance = flat_values;
    auto lifted = camera::BoundedTacticalController::create(clearance, bounds(),
        {0.0F, 5.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
    auto adjust = orbit(0.0F);
    adjust.pitch_adjust_degrees = 10.0F;
    expect(lifted.advance(adjust).has_value(), "a host pitch adjustment is accepted");
    close(lifted.state().pitch_degrees, 55.0F, "the host adjustment tilts in degrees");

    auto yawed = make();
    expect(yawed.advance(orbit(0.0F, 0.5F)).has_value(), "rotate without orbit accepted");
    close(yawed.state().pitch_degrees, 45.0F, "a plain rotate leaves the pitch");
    close(yawed.orbit_pitch_offset(), 0.0F, "a plain rotate holds no orbit");

    const auto before = c.frame();
    const float offset = c.orbit_pitch_offset();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    for (const auto& step : {orbit(nan), orbit(0.1F, 0.0F, {10.0F, 10.0F}),
                             orbit(0.1F, 0.0F, {-90.0F, 40.0F}), orbit(0.1F, 0.0F, {0.0F, 90.0F}),
                             orbit(0.1F, 0.0F, {nan, 40.0F}),
                             orbit(std::numeric_limits<float>::max())}) {
        expect(!c.advance(step) && c.frame() == before && c.orbit_pitch_offset() == offset,
               "an invalid orbit step or range is rejected atomically");
    }
}

// A zoom after an orbit changes the pitch by the zoom curve's own change,
// starting from the orbited pitch, so there is no jump back to the curve.
void test_orbit_zoom_resumes_smoothly() {
    auto values = constants();
    values.distance_smooth_time = 0.2F;
    values.pitch_min = 20.0F;
    values.pitch_max = 70.0F;
    values.pitch_default = 30.0F;
    values.pitch_per_zoom_unit = 20.0F;
    values.pitch_zoom_begin_fraction = 0.0F;
    auto c = camera::BoundedTacticalController::create(values, bounds(),
        {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
    close(c.state().pitch_degrees, 30.0F, "zoom-linked pitch at zoom 0");
    expect(c.advance(orbit(-0.1F)).has_value(), "orbit up nine degrees");
    close(c.state().pitch_degrees, 39.0F, "orbited pitch");
    expect(c.advance({{}, 1.0F, 0.0F, 1.0F / 60.0F}).has_value(), "wheel detent starts easing");
    const float first = c.state().pitch_degrees;
    // Eased distance after one frame: zoom 0.04, so the curve adds 0.8 degrees.
    close(first, 39.0F + 20.0F * c.state().zoom, "the first eased frame moves on from the orbited pitch");
    expect(first < 40.0F, "a zoom does not jump back to the zoom-linked pitch");
    for (int frame = 0; frame < 120; ++frame) {
        expect(c.advance({{}, 0.0F, 0.0F, 1.0F / 60.0F}).has_value(), "easing frame accepted");
    }
    close(c.state().pitch_degrees, 30.0F + 20.0F * c.state().zoom + 9.0F,
          "the zoom curve's change is added to the orbited pitch", 1e-2F);
}

// The same physical Ctrl drag, with a concurrent zoom, reaches the same yaw
// and pitch at 30, 60 and 144 fps.
void test_orbit_frame_rate_independence() {
    auto values = constants();
    values.distance_smooth_time = 0.2F;
    values.pitch_min = 20.0F;
    values.pitch_max = 70.0F;
    values.pitch_default = 30.0F;
    values.pitch_per_zoom_unit = 20.0F;
    values.pitch_zoom_begin_fraction = 0.0F;
    values.yaw_per_mouse_unit = 1.5F;
    values.pitch_per_mouse_unit = -1.5F;
    const auto run = [&](const int fps) {
        auto c = camera::BoundedTacticalController::create(values, bounds(),
            {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1280, 720).value();
        expect(c.advance({{}, 1.0F, 0.0F, 0.0F}).has_value(), "zoom starts with the drag");
        const float seconds = 1.0F / static_cast<float>(fps);
        for (int frame = 0; frame < fps; ++frame) {
            // 128 px/s right and 72 px/s down on 1280 x 720 with the committed
            // Ctrl scales of -1: -10 and -10 mouse units per second.
            auto step = orbit(-10.0F * seconds, -10.0F * seconds);
            step.delta_seconds = seconds;
            expect(c.advance(step).has_value(), "orbit frame accepted");
        }
        return std::pair{c.yaw_degrees(), c.state().pitch_degrees};
    };
    const auto at_30 = run(30);
    for (const int fps : {60, 144}) {
        const auto at = run(fps);
        close(at.first, at_30.first, "orbit yaw agrees at 30, 60 and 144 fps");
        close(at.second, at_30.second, "orbit pitch agrees at 30, 60 and 144 fps", 2e-3F);
    }
    close(at_30.first, -15.0F, "10 mouse units at Yaw_Per_Mouse_Unit 1.5");
    close(at_30.second, 30.0F + 10.0F * (1.0F - std::exp(-5.0F)) + 15.0F,
          "-10 units at Pitch_Per_Mouse_Unit -1.5 on top of the eased zoom pitch", 1e-2F);
}

// RO-7 and the FoC debug build: 100 mouse units (a full screen width) turn
// Yaw_Per_Mouse_Unit x 100 degrees; a translate unit moves 1/100 of the live
// distance, the same share at every zoom.
void test_foc_mouse_unit_law() {
    auto values = constants();
    values.yaw_min = -1000.0F;
    values.yaw_max = 1000.0F;
    values.yaw_per_mouse_unit = 1.5F;
    auto c = camera::BoundedTacticalController::create(values, bounds(),
        {0.0F, 0.0F, 0.0F}, 0.0F, 0.0F, 1920, 1080).value();
    expect(c.advance({{}, 0.0F, 100.0F, 0.0F}).has_value(), "a full-width rotate is accepted");
    close(c.yaw_degrees(), 150.0F, "a full-width drag turns 150 degrees");
    expect(c.advance({{}, 0.0F, -50.0F, 0.0F}).has_value(), "a half-width rotate back is accepted");
    close(c.yaw_degrees(), 75.0F, "a half-width drag turns 75 degrees");

    auto moved = make();
    camera::TacticalStep translate{};
    translate.translate_units = {20.0F, -10.0F};
    expect(moved.advance(translate).has_value(), "a translate is accepted");
    close(moved.frame().target[0], 20.0F, "20 units right move 20% of the distance (100)");
    close(moved.frame().target[2], 10.0F, "10 units down the screen move back (+Z at yaw 0)");
    translate.translate_units = {std::numeric_limits<float>::infinity(), 0.0F};
    const auto before = moved.frame();
    expect(!moved.advance(translate) && moved.frame() == before, "a non-finite translate is rejected");
}

// #82 FoC's map overview draws yaw 0 while the tactical yaw is kept for its
// return: pan, drag and translate read their view axes at the drawn yaw, and
// the controller's own yaw does not change.
void test_view_yaw_pan() {
    auto turned = make({0.0F, 5.0F, 0.0F}, 90.0F);
    camera::TacticalStep step{};
    step.view_yaw_degrees = 0.0F;
    step.translate_units = {20.0F, 0.0F};
    expect(turned.advance(step).has_value(), "a translate at view yaw 0 is accepted");
    close(turned.frame().target[0], 20.0F, "view yaw 0: right is +X on a yaw 90 camera");
    close(turned.frame().target[2], 0.0F, "view yaw 0: right leaves Z on a yaw 90 camera");
    step.translate_units = {0.0F, 10.0F};
    expect(turned.advance(step).has_value(), "an upward translate at view yaw 0 is accepted");
    close(turned.frame().target[0], 20.0F, "view yaw 0: up leaves X");
    close(turned.frame().target[2], -10.0F, "view yaw 0: up is -Z");
    close(turned.yaw_degrees(), 90.0F, "the controller keeps its own yaw");

    auto keyed = make({0.0F, 5.0F, 0.0F}, 90.0F);
    camera::TacticalStep key{};
    key.pan = {1.0F, 0.0F, false};
    key.delta_seconds = 1.0F;
    key.view_yaw_degrees = 0.0F;
    expect(keyed.advance(key).has_value(), "a held-key pan at view yaw 0 is accepted");
    close(keyed.frame().target[0], 10.0F, "a held right key pans +X at view yaw 0");
    close(keyed.frame().target[2], 0.0F, "and leaves Z");

    auto level = make();
    step.view_yaw_degrees = 90.0F;
    step.translate_units = {10.0F, 0.0F};
    expect(level.advance(step).has_value(), "a translate at view yaw 90 is accepted");
    close(level.frame().target[0], 0.0F, "view yaw 90: right leaves X on a yaw 0 camera");
    close(level.frame().target[2], -10.0F, "view yaw 90: right is -Z on a yaw 0 camera");

    step.view_yaw_degrees = std::numeric_limits<float>::quiet_NaN();
    const auto before = level.frame();
    expect(!level.advance(step) && level.frame() == before, "a non-finite view yaw is rejected");
}

// K1204b: the cinematic battle camera must never hand the space view a pose its camera-centred sky cannot follow.
void test_battlecam_pose_guard() {
    using namespace eawr::presentation::godot_backend;
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float inf = std::numeric_limits<float>::infinity();
    const BattlecamPose good{{100.0F, 50.0F, -300.0F}, {100.0F, 50.0F, 700.0F}};
    expect(battlecam_pose_ok(good), "pose guard: an ordinary pose is accepted");
    // The crash frame of kit K1204b: an eye ~100000 units from the map with the 1000-unit far aim.
    const BattlecamPose crash{{-19828.1F, 47788.0F, -101851.0F}, {-19779.0F, 48023.2F, -102822.0F}};
    expect(!battlecam_pose_ok(crash), "pose guard: the K1204b Tatooine crash pose (eye ~100000 units out) is refused");
    expect(!battlecam_pose_ok({{nan, 0, 0}, {0, 0, 1}}) && !battlecam_pose_ok({{0, 0, 0}, {0, inf, 1}}), "pose guard: non-finite refused");
    expect(!battlecam_pose_ok({{5, 5, 5}, {5, 5, 5}}), "pose guard: target == eye refused");
    expect(!battlecam_pose_ok({{1.0e30F, 0, 0}, {0, 0, 1}}), "pose guard: huge refused");
    BattlecamPoseGuard guard;
    bool rejected = true;
    expect(!guard.accept(crash, rejected) && rejected, "pose guard: a bad first pose gives nothing to draw");
    const auto first = guard.accept(good, rejected);
    expect(first && !rejected && first->eye == good.eye, "pose guard: a good pose passes");
    const auto held = guard.accept(crash, rejected);
    expect(held && rejected && held->eye == good.eye && held->aim == good.aim, "pose guard: a bad pose keeps the last good pose");
    guard.reset();
    expect(!guard.accept(crash, rejected), "pose guard: a re-entered shot forgets the previous shot's pose");
    expect(!battlecam_fov_ok(nan) && !battlecam_fov_ok(0.0F) && !battlecam_fov_ok(179.9F) && battlecam_fov_ok(40.0F),
        "pose guard: field of view range");
    expect(!battlecam_roll_ok(inf) && battlecam_roll_ok(0.5F) && !battlecam_roll_ok(std::nullopt), "pose guard: roll finite");

    // Fuzz: the shot pipeline (shot offset, lag, overshoot, shake, spiral) over random shots, extents, categories and very long holds,
    // restarted the way a re-entered cinematic camera restarts it. Every pose that the guard passes is finite and in range.
    BattlecamRandom random{12345U};
    BattlecamLag lag;
    BattlecamOvershoot overshoot;
    BattlecamPoseGuard fuzz_guard;
    std::size_t refused = 0;
    for (std::size_t round = 0; round < 3000; ++round) {
        const float scale = round % 7 == 0 ? 0.0F : round % 11 == 0 ? 1.0e6F : random.between(0.5F, 900.0F);
        const std::array<float, 3> extents{scale, scale * 0.5F, scale * 0.25F};
        BattlecamCategory category;
        category.fighter = round % 5 == 0; category.bomber = round % 5 == 1; category.corvette = round % 5 == 2; category.frigate = round % 5 == 3;
        const std::array<float, 3> frigate_extents{scale, scale, scale};
        BattlecamShot shot = make_battlecam_shot(extents, category, random, frigate_extents);
        lag.reset(); overshoot.reset(); fuzz_guard.reset();
        const std::array<float, 3> subject{random.between(-3000.0F, 3000.0F), random.between(-3000.0F, 3000.0F), random.between(-300.0F, 300.0F)};
        const double hold = round % 13 == 0 ? 1.0e5 : 20.0;
        for (double elapsed = 0.0; elapsed <= hold; elapsed += hold / 200.0) {
            const auto offset = shot.at(static_cast<float>(elapsed));
            std::array<float, 3> source{subject[0] + offset[0], subject[1] + offset[1], subject[2] + offset[2]};
            std::array<float, 3> aim = round % 17 == 0 ? source : std::array<float, 3>{subject[0] + shot.target[0], subject[1] + shot.target[1], subject[2] + shot.target[2]};
            source = lag.step(source, shot.lag(), elapsed);
            if (const auto o = shot.overshoot()) aim = overshoot.step(aim, *o, elapsed);
            if (const auto spiral = shot.spiral()) spiral->apply(source, aim, shot.subject_radius);
            if (const auto shake = shot.shake()) BattlecamShake::apply(source, aim, shake->offset(7U, static_cast<float>(elapsed), shot.duration));
            bool bad = false;
            const auto out = fuzz_guard.accept({source, aim}, bad);
            if (bad) ++refused;
            if (out) expect(battlecam_pose_ok(*out), "pose guard fuzz: the pose handed on is finite and in range");
        }
    }
    expect(refused < 3000U * 201U, "pose guard fuzz: the guard is not refusing everything");
    const BattlecamMapBounds map{-5000.0, 5000.0, -4000.0, 4000.0};
    expect(battlecam_subject_ok(100.0, -100.0, false, map), "subject rule: a unit on the map is a subject");
    expect(!battlecam_subject_ok(-19779.0, -102822.0, false, map), "subject rule: a unit far outside the map bounds is never a subject");
    expect(!battlecam_subject_ok(100.0, 100.0, true, map), "subject rule: a unit hidden in its arrival is never a subject");
    expect(!battlecam_subject_ok(std::numeric_limits<double>::quiet_NaN(), 0.0, false, map), "subject rule: a non-finite position is refused");
    expect(battlecam_subject_ok(1.0e7, 0.0, false, std::nullopt), "subject rule: no bounds data, no map test");
    {   // ON -> OFF -> ON picks only valid subjects
        struct Unit { double x, y; bool hidden; };
        const std::vector<Unit> fleet{{9000.0, 0.0, false}, {10.0, 10.0, true}, {-200.0, 300.0, false}, {-110000.0, 0.0, false}};
        for (int toggle = 0; toggle < 3; ++toggle) {
            std::size_t chosen = 0;
            for (const auto& unit : fleet) if (battlecam_subject_ok(unit.x, unit.y, unit.hidden, map)) ++chosen;
            expect(chosen == 1U, "re-entry: only the unit on the map is a valid subject, every time");
        }
    }
    // Re-entry: ON, OFF, ON with a stale far pose in between never leaks the old pose into the new shot.
    BattlecamPoseGuard reentry;
    expect(reentry.accept(good, rejected) && !rejected, "re-entry: first shot good");
    reentry.reset(); // the shot restart (begin_movie_shot) resets the guard
    expect(!reentry.accept(crash, rejected) && rejected, "re-entry: a far subject on re-entry yields no stale pose");
}

int main() {
    {
        using namespace eawr::presentation::godot_backend;
        struct PreviewUnit { std::uint64_t entity; bool own; };
        const std::vector<PreviewUnit> units{{1, true}, {2, false}};
        const std::vector<std::uint64_t> alive{1, 2}, seen{1, 2}, fogged{1}, dead{1}, unseen{};
        expect(find_preview_subject(units, alive, seen, 2U, false) != units.end(), "visible enemy can be previewed");
        expect(find_preview_subject(units, alive, fogged, 2U, false) == units.end(), "fogged enemy cannot be previewed");
        expect(find_preview_subject(units, alive, unseen, 1U, false) != units.end(), "own unit bypasses sensor visibility");
        expect(find_preview_subject(units, alive, fogged, 2U, true) != units.end(), "reveal allows displayed enemy");
        {   // #9895: C with a selected squadron and no hover. Entity 2 is the squadron's own (undrawn) record and comes first.
            struct Candidate { std::uint64_t entity; std::uint64_t team; bool drawn; };
            const std::vector<Candidate> candidates{{2, 0, false}, {5, 0, true}, {55, 2, true}, {56, 2, true}};
            const auto pick = [&](const std::optional<std::uint64_t>& hover, const std::uint64_t selection) {
                const auto found = find_preview_candidate(candidates, hover,
                    [&](const auto& unit) { return (unit.team != 0 ? unit.team : unit.entity) == selection; },
                    [](const auto& unit) { return unit.drawn; });
                return found == candidates.end() ? std::uint64_t{0} : found->entity;
            };
            expect(pick(std::nullopt, 2U) == 55U, "a selected squadron previews its first drawn craft, not its undrawn record");
            expect(pick(std::nullopt, 5U) == 5U, "a selected single hull previews itself");
            expect(pick(std::nullopt, 9U) == 0U, "nothing selected: no preview");
            expect(pick(56U, 2U) == 56U, "a hovered craft wins over the selection");
            expect(pick(56U, 5U) == 56U, "a hovered craft wins over another selection");
        }
        expect(!preview_subject_lost(units, alive, seen, 2U, false), "visible enemy preview continues");
        expect(preview_subject_lost(units, alive, fogged, 2U, false), "preview exits when enemy leaves vision");
        expect(preview_subject_lost(units, dead, seen, 2U, false), "preview exits when subject dies");
        expect(!preview_subject_lost(units, alive, fogged, 2U, true), "revealed enemy preview continues");
        expect(preview_subject_lost(units, dead, seen, 2U, true), "reveal cannot preserve a dead subject");
        expect(battlecam_advance(false, false, false, false) == BattlecamAdvance::exit,
            "battle end exits the movie view");
        expect(battlecam_advance(true, true, true, false) == BattlecamAdvance::hold,
            "pause freezes even an expired movie shot");
        expect(battlecam_advance(true, false, true, true) == BattlecamAdvance::update,
            "a held movie key delays the next shot");
        expect(battlecam_advance(true, false, true, false) == BattlecamAdvance::next,
            "an expired unheld shot advances while playing");
        bool camera_movie = true, fog_hidden = true, hud_hidden = true;
        bool key = true, tab = true;
        std::uint64_t subject = 42;
        restore_battlecam([&] { camera_movie = false; }, [&] { fog_hidden = false; },
            [&] { hud_hidden = false; }, subject, key, tab);
        expect(!camera_movie && !fog_hidden && !hud_hidden && subject == 0 && !key && !tab,
            "movie exit restores the camera, fog and HUD and clears held state");
        using Bytes = std::vector<std::byte>;
        const auto word = [](Bytes& out, std::uint32_t v) {
            for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>((v >> (8U*i)) & 255U));
        };
        const auto chunk = [&](std::uint32_t id, bool group, const Bytes& body) {
            Bytes out; word(out, id); word(out, static_cast<std::uint32_t>(body.size()) | (group ? 0x80000000U : 0U));
            out.insert(out.end(), body.begin(), body.end()); return out;
        };
        const auto position = [&](std::uint32_t frame, float x, std::uint32_t transition) {
            Bytes fields{std::byte{0}, std::byte{4}}; word(fields, frame);
            fields.insert(fields.end(), {std::byte{3}, std::byte{4}}); word(fields, transition);
            fields.insert(fields.end(), {std::byte{10}, std::byte{12}});
            word(fields, std::bit_cast<std::uint32_t>(x)); word(fields, 0); word(fields, 0);
            return chunk(4, false, fields);
        };
        const auto scalar = [&](std::uint32_t frame, float value) {
            Bytes fields{std::byte{0}, std::byte{4}}; word(fields, frame);
            fields.insert(fields.end(), {std::byte{9}, std::byte{4}}); word(fields, std::bit_cast<std::uint32_t>(value));
            return chunk(5, false, fields);
        };
        const auto join = [](Bytes& into, const Bytes& more) { into.insert(into.end(), more.begin(), more.end()); };
        Bytes camera_keys; join(camera_keys, position(0, 0, 1)); join(camera_keys, position(30, 10, 2));
        Bytes target_keys; join(target_keys, position(0, 2, 2)); join(target_keys, position(30, 4, 1));
        Bytes fov_keys; join(fov_keys, scalar(0, 40)); join(fov_keys, scalar(30, 60));
        Bytes file; join(file, chunk(0, true, camera_keys)); join(file, chunk(1, true, target_keys)); join(file, chunk(2, true, fov_keys));
        const auto parsed = parse_battlecam_tec(file);
        expect(parsed && parsed->duration == 30, "TEC key sections and duration decode");
        if (parsed) {
            close(tec_position(parsed->camera, 15)[0], 5, "TEC linear camera key interpolates");
            close(tec_position(parsed->target, 15)[0], 2, "TEC cut holds its first target key");
            expect(tec_fov(parsed->fov, 15).has_value(), "TEC FOV is available between keys");
            if (const auto fov = tec_fov(parsed->fov, 15)) close(*fov, 50, "TEC FOV interpolates");
        }
        // BCAM-29: roll (group 3, value keys) and shake (group 6, chunk 7) keys.
        {
            Bytes roll_keys; join(roll_keys, scalar(0, 0)); join(roll_keys, scalar(30, 10));
            const auto shake_key = [&](std::uint32_t frame, std::uint32_t duration, float frequency, float up_down, float left_right) {
                Bytes fields{std::byte{0}, std::byte{4}}; word(fields, frame);
                fields.insert(fields.end(), {std::byte{0x0d}, std::byte{4}}); word(fields, duration);
                fields.insert(fields.end(), {std::byte{0x0e}, std::byte{4}}); word(fields, std::bit_cast<std::uint32_t>(frequency));
                fields.insert(fields.end(), {std::byte{0x12}, std::byte{4}}); word(fields, std::bit_cast<std::uint32_t>(up_down));
                fields.insert(fields.end(), {std::byte{0x13}, std::byte{4}}); word(fields, std::bit_cast<std::uint32_t>(left_right));
                return chunk(7, false, fields);
            };
            Bytes shake_keys; join(shake_keys, shake_key(10, 20, 10.0F, 4.0F, 6.0F));
            Bytes extended = file;
            join(extended, chunk(3, true, roll_keys)); join(extended, chunk(6, true, shake_keys));
            const auto with = parse_battlecam_tec(extended);
            expect(with && with->roll.size() == 2 && with->shake.size() == 1, "TEC roll and shake groups decode");
            if (with) {
                close(tec_roll(with->roll, 15) * 180.0F / 3.14159265F, 5.0F, "TEC roll interpolates in degrees");
                close(tec_roll(with->roll, 99) * 180.0F / 3.14159265F, 10.0F, "TEC roll holds its last key");
                expect(with->shake[0].frame == 10 && with->shake[0].duration == 20 && with->shake[0].frequency == 10.0F
                    && with->shake[0].up_down == 4.0F && with->shake[0].left_right == 6.0F, "TEC shake key fields decode");
                const auto before = tec_shake_offset(with->shake, 7U, 5.0F), after = tec_shake_offset(with->shake, 7U, 40.0F);
                expect(before[0] == 0.0F && before[1] == 0.0F && after[0] == 0.0F && after[1] == 0.0F, "TEC shake is only active during its key");
                bool bounded = true, moves = false;
                for (float frame = 10.0F; frame < 30.0F; frame += 0.5F) {
                    const auto offset = tec_shake_offset(with->shake, 7U, frame);
                    bounded = bounded && std::abs(offset[0]) <= 6.0F && std::abs(offset[1]) <= 4.0F;
                    moves = moves || offset[0] != 0.0F;
                    expect(offset == tec_shake_offset(with->shake, 7U, frame), "TEC shake is deterministic for a seed");
                }
                expect(bounded && moves, "TEC shake stays inside its amplitudes and moves");
            }
            Bytes broken = file;
            join(broken, chunk(3, true, Bytes{std::byte{1}}));
            const auto tolerant = parse_battlecam_tec(broken);
            expect(tolerant && tolerant->roll.empty(), "a malformed roll group is dropped, the sequence still plays");
        }
        file.pop_back();
        expect(!parse_battlecam_tec(file), "truncated TEC is refused");
        close(tec_detail::ease(0.5F, 0.25F, 0.25F), 0.5F, "symmetric TEC easing reaches its midpoint");
        close(tec_detail::ease(0.125F, 0.25F, 0.25F), 1.0F / 24.0F, "TEC easing integrates the initial acceleration");
    }
    {
        using namespace eawr::presentation::godot_backend;
        bool circle = false, flyby = false, belly = false, floating = false, bomber_chase = false, frigate = false;
        for (std::uint32_t seed = 1; seed < 1024; ++seed) {
            BattlecamRandom fighter_random{seed}, generic_random{seed}, bomber_random{seed};
            const std::array<float, 3> extents{20, 30, 10};
            expect(make_battlecam_shot(extents, {.fighter = true}, fighter_random).kind == BattlecamShotKind::chase,
                "fighter dispatch chooses chase");
            const auto shot = make_battlecam_shot(extents, {}, generic_random);
            expect(shot.duration > 0.0F && std::isfinite(shot.at(shot.duration * 0.5F)[0]), "shot has a finite path");
            circle = circle || shot.kind == BattlecamShotKind::circle;
            flyby = flyby || shot.kind == BattlecamShotKind::flyby;
            belly = belly || shot.kind == BattlecamShotKind::belly;
            floating = floating || shot.kind == BattlecamShotKind::floating;
            bomber_chase = bomber_chase || make_battlecam_shot(extents, {.bomber = true}, bomber_random).kind == BattlecamShotKind::chase;
            BattlecamRandom frigate_random{seed};
            const auto transfer = make_battlecam_shot(extents, {.frigate = true}, frigate_random, std::array<float, 3>{5, 10, 5});
            if (transfer.kind == BattlecamShotKind::frigate) {
                frigate = true;
                expect(transfer.duration >= 6.0F && transfer.duration <= 8.0F, "frigate transfer lasts 180..240 frames");
                close(transfer.end[1], -15.0F, "frigate endpoint scales to the target bounds");
            }
        }
        expect(circle && flyby && belly && floating && bomber_chase, "category dispatch reaches its supported paths");
        // #9831 BCAM-11: two stock hulls never get the belly variant (the retail flyby initializer compares the type name); every other
        // hull still does.
        expect(battlecam_belly_excluded("Nebulon_B_Frigate") && battlecam_belly_excluded("alliance_assault_frigate")
                && !battlecam_belly_excluded("Calamari_Cruiser") && !battlecam_belly_excluded("Nebulon_B_Frigate_Mk2") && !battlecam_belly_excluded(""),
            "the belly exclusion names the two stock hulls, case-insensitively, and only those");
        bool excluded_flyby = false, excluded_belly = false;
        for (std::uint32_t seed = 1; seed < 1024; ++seed) {
            BattlecamRandom random{seed};
            const auto shot = make_battlecam_shot({20, 30, 10}, {.no_belly = true}, random);
            excluded_flyby = excluded_flyby || shot.kind == BattlecamShotKind::flyby;
            excluded_belly = excluded_belly || shot.kind == BattlecamShotKind::belly;
        }
        expect(excluded_flyby && !excluded_belly, "an excluded hull gets the regular flyby where another hull would get the belly shot");
        expect(frigate, "frigate dispatch reaches target transfer");
        expect(frigate_target_eligible(0, 180, 10, 0), "opposing target ahead admits frigate transfer");
        expect(!frigate_target_eligible(0, 0, 10, 0) && !frigate_target_eligible(0, 180, 0, 10),
            "frigate transfer rejects parallel headings and targets off its forward cone");
        for (const float radius : {10.0F, 100.0F}) {
            close(preview_distance_clamp(0.0F, radius), 1.5F * radius, "preview permits closer zoom");
            close(preview_distance_clamp(20.0F * radius, radius), 10.0F * radius, "preview clamps to 10R");
            close(preview_start_distance(radius), 5.0F * radius, "preview starts farther out for each size");
            expect(preview_distance_clamp(preview_start_distance(radius), radius) == preview_start_distance(radius),
                "preview start is within zoom limits");
        }
        // #6569: the zoom range grows linearly up to a frigate-sized ship and with the square root beyond.
        // Radii are model-bounds half diagonals of stock and mod ships (reference game data).
        struct PreviewSize { const char* name; float radius; };
        const PreviewSize classes[] = {{"fighter", 39.3F}, {"corvette", 94.8F}, {"frigate", 187.5F}, {"cruiser", 348.4F},
                                        {"star destroyer", 492.8F}, {"super (Executor)", 2671.1F}, {"Pride of the Core", 4378.5F}};
        float previous_start = 0.0F;
        float previous_ratio = 1.0e9F;
        for (const PreviewSize& ship : classes) {
            const PreviewZoom zoom = preview_zoom(ship.radius);
            const std::string label = std::string(" (") + ship.name + ")";
            if (ship.radius <= preview_knee_radius) {
                close(zoom.start, 5.0F * ship.radius, "ships up to a frigate keep the 5R start" + label);
                close(zoom.min, 1.5F * ship.radius, "ships up to a frigate keep the 1.5R zoom-in limit" + label);
                close(zoom.max, 10.0F * ship.radius, "ships up to a frigate keep the 10R zoom-out limit" + label);
            } else {
                expect(zoom.start < 5.0F * ship.radius && zoom.min < 1.5F * ship.radius && zoom.max < 10.0F * ship.radius,
                    "a larger ship starts nearer and zooms in closer than the linear range" + label);
            }
            expect(zoom.min <= zoom.start && zoom.start <= zoom.max, "start sits inside the zoom range" + label);
            expect(zoom.start >= previous_start, "a larger ship never starts nearer than a smaller one" + label);
            expect(zoom.start / ship.radius <= previous_ratio + 1.0e-4F, "the start per radius never grows with size" + label);
            previous_start = zoom.start;
            previous_ratio = zoom.start / ship.radius;
            close(preview_distance_clamp(zoom.start, ship.radius), zoom.start, "the start is within the zoom limits" + label, 1.0e-2F);
        }
        // The two large cases the owner reported: no longer starts at 21893 (Pride) / 13355 (Executor) units out.
        close(preview_start_distance(4378.5F), 4679.0F, "Pride of the Core starts ~4.7 thousand units out", 5.0F);
        expect(preview_zoom(4378.5F).min < 1500.0F, "Pride of the Core zooms in to under 1.5 thousand units");
        close(preview_start_distance(2671.1F), 3655.0F, "Executor starts ~3.7 thousand units out", 5.0F);
        // A map-extent cap: the start and the zoom-out limit never show the whole map, and the range stays ordered.
        const PreviewZoom capped = preview_zoom(4378.5F, 12000.0F);
        close(capped.start, 2400.0F, "start capped to 0.2 of the smaller map dimension");
        close(capped.max, 4800.0F, "zoom-out limit capped to 0.4 of the smaller map dimension");
        expect(capped.min <= capped.start, "the map cap never pushes the start inside the zoom-in limit");
        // A map smaller than the ship's own zoom-in limit: the start rests on that limit.
        const PreviewZoom small_map = preview_zoom(4378.5F, 6000.0F);
        close(small_map.start, small_map.min, "a small map leaves the start on the zoom-in limit");
        const PreviewZoom tiny = preview_zoom(4378.5F, 100.0F);
        expect(tiny.min <= tiny.start && tiny.start <= tiny.max, "a tiny map still leaves an ordered zoom range");
        close(preview_start_distance(39.3F, 6000.0F), 5.0F * 39.3F, "a fighter is not capped by a normal map");
        // The wheel: a fixed 25 units for every ship up to a frigate at any distance (unchanged from before the
        // change), proportional beyond.
        for (const PreviewSize& ship : classes) {
            const PreviewZoom zoom = preview_zoom(ship.radius);
            const std::string label = std::string(" (") + ship.name + ")";
            for (const float fraction : {0.0F, 0.25F, 0.5F, 0.75F, 1.0F}) {
                const float distance = zoom.min + (zoom.max - zoom.min) * fraction;
                const float step = preview_wheel_step(distance, ship.radius);
                if (ship.radius <= preview_knee_radius) close(step, 25.0F, "up to a frigate every notch stays 25 units" + label);
                else expect(step >= 25.0F && std::abs(step - std::max(25.0F, 0.05F * distance)) < 1.0e-3F,
                    "a larger ship's notch is 5% of the distance (at least 25)" + label);
            }
            // The zoom limits hold for every class: no distance goes inside the zoom-in limit or beyond the zoom-out limit.
            close(preview_distance_clamp(0.0F, ship.radius), zoom.min, "zooming in stops at the zoom-in limit" + label);
            close(preview_distance_clamp(1.0e9F, ship.radius), zoom.max, "zooming out stops at the zoom-out limit" + label);
            // One notch from the start moves it by the step and stays inside the limits.
            const float notch_in = preview_distance_clamp(zoom.start - preview_wheel_step(zoom.start, ship.radius), ship.radius);
            expect(notch_in >= zoom.min && notch_in <= zoom.start, "a notch in from the start stays inside the range" + label);
        }
        // Notches from the start to the zoom-in limit, before (fixed 25 units) and after this change.
        {
            const float old_start = 5.0F * 4378.5F;
            const float old_min = 1.5F * 4378.5F;
            const int before = static_cast<int>(std::ceil((old_start - old_min) / 25.0F));
            expect(before > 600 && before < 620, "before, the Pride of the Core needed about 613 notches");
            float distance = preview_start_distance(4378.5F);
            int notches = 0;
            while (distance > preview_zoom(4378.5F).min + 1.0e-3F && notches < 1000) {
                distance = preview_distance_clamp(distance - preview_wheel_step(distance, 4378.5F), 4378.5F);
                ++notches;
            }
            expect(notches <= 40, "Pride of the Core reaches its closest zoom in a few dozen wheel notches");
        }
        // A frigate-class ship still needs the same notch count as before from its start to its zoom-in limit.
        {
            float distance = preview_start_distance(187.5F);
            int notches = 0;
            while (distance > preview_zoom(187.5F).min + 1.0e-3F && notches < 1000) {
                distance = preview_distance_clamp(distance - preview_wheel_step(distance, 187.5F), 187.5F);
                ++notches;
            }
            expect(notches == static_cast<int>(std::ceil((5.0F * 187.5F - 1.5F * 187.5F) / 25.0F)),
                "a frigate keeps its 25-unit notch count from start to the zoom-in limit");
        }
        const auto first = preview_offset(30.0F, 0.0F, 30.0F);
        const auto next = preview_offset(30.0F, 45.0F, 30.0F);
        close(first[2], 15.0F, "preview starts at 30 degrees elevation");
        expect(first[0] != next[0] && first[1] != next[1], "preview advances its azimuth");
        {
            // #9895: the preview's pointer input moves the eye by what the player sees, whatever the subject's attitude.
            const auto matrix = [](const float yaw, const float pitch, const float roll) {
                // Source space, z up, the subject's forward is +y (preview_offset starts behind it, at -y): yaw about z, pitch about x
                // (nose up positive), roll about y; applied roll first, then pitch, then yaw.
                constexpr float rad = std::numbers::pi_v<float> / 180.0F;
                const float cy = std::cos(yaw * rad), sy = std::sin(yaw * rad);
                const float cp = std::cos(pitch * rad), sp = std::sin(pitch * rad);
                const float cr = std::cos(roll * rad), sr = std::sin(roll * rad);
                const std::array<std::array<float, 3>, 3> yaw_m{{{cy, -sy, 0}, {sy, cy, 0}, {0, 0, 1}}};
                const std::array<std::array<float, 3>, 3> pitch_m{{{1, 0, 0}, {0, cp, -sp}, {0, sp, cp}}};
                const std::array<std::array<float, 3>, 3> roll_m{{{cr, 0, sr}, {0, 1, 0}, {-sr, 0, cr}}};
                const auto mul = [](const auto& a, const auto& b) {
                    std::array<std::array<float, 3>, 3> out{};
                    for (std::size_t r = 0; r < 3; ++r)
                        for (std::size_t c = 0; c < 3; ++c)
                            for (std::size_t k = 0; k < 3; ++k) out[r][c] += a[r][k] * b[k][c];
                    return out;
                };
                return mul(yaw_m, mul(pitch_m, roll_m));
            };
            const auto eye_of = [](const eawr::presentation::godot_backend::PreviewRotation& rotation, const float azimuth,
                                    const float elevation) {
                const auto offset = preview_offset(1.0F, azimuth, elevation);
                std::array<double, 3> eye{};
                for (std::size_t row = 0; row < 3; ++row)
                    for (std::size_t col = 0; col < 3; ++col) eye[row] += static_cast<double>(rotation[row][col]) * offset[col];
                return eye;
            };
            const auto cross = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
                return std::array<double, 3>{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
            };
            const auto dot = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
                return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
            };
            const auto unit = [&dot](std::array<double, 3> a) {
                const double length = std::sqrt(dot(a, a));
                for (double& v : a) v /= length;
                return a;
            };
            struct Attitude { float yaw, pitch, roll; const char* name; };
            const std::array<Attitude, 9> attitudes{{{0, 0, 0, "level"}, {35, 0, 0, "yawed"}, {0, 0, 180, "upside down"},
                {0, 0, 90, "on its side (right wing down)"}, {0, 0, -90, "on its side (left wing down)"}, {0, 60, 0, "nose up 60"},
                {0, 120, 0, "over the top (nose past vertical)"}, {70, 30, 160, "yawed, pitched and rolled past 90"},
                {-120, -40, 135, "nose down, rolled over"}}};
            const std::array<std::array<float, 2>, 5> orbits{{{0.0F, 30.0F}, {45.0F, 30.0F}, {200.0F, -20.0F}, {90.0F, 60.0F}, {315.0F, 10.0F}}};
            for (const auto& attitude : attitudes) {
                const auto rotation = matrix(attitude.yaw, attitude.pitch, attitude.roll);
                for (const auto& orbit : orbits) {
                    const auto before = eye_of(rotation, orbit[0], orbit[1]);
                    // The view looks from the eye to the subject (the origin); the world's up is +z (source space).
                    const auto view = unit({-before[0], -before[1], -before[2]});
                    const std::array<double, 3> world_up{0.0, 0.0, 1.0};
                    const auto right_raw = cross(view, world_up);
                    if (std::sqrt(dot(right_raw, right_raw)) < 0.05) continue; // looking straight along the world's vertical: no screen right
                    const auto right = unit(right_raw);
                    const auto up = cross(right, view);
                    const std::string where = std::string(attitude.name) + ", azimuth " + std::to_string(orbit[0]) + ", elevation "
                        + std::to_string(orbit[1]);
                    // Pointer motion to the right (+dx) then up (-dy), 4 px each: the eye moves right, then up, on the screen.
                    const auto step_right = preview_pointer_step(rotation, orbit[0], orbit[1], 4.0F, 0.0F);
                    const auto after_right = eye_of(rotation, orbit[0] + step_right.azimuth, orbit[1] + step_right.elevation);
                    const std::array<double, 3> move_right{after_right[0] - before[0], after_right[1] - before[1], after_right[2] - before[2]};
                    const double right_length = std::sqrt(dot(move_right, move_right));
                    expect(right_length > 1.0e-6 && dot(move_right, right) / right_length > 0.9,
                        "preview pointer right moves the eye to the view's right: " + where);
                    const auto step_up = preview_pointer_step(rotation, orbit[0], orbit[1], 0.0F, -4.0F);
                    const auto after_up = eye_of(rotation, orbit[0] + step_up.azimuth, orbit[1] + step_up.elevation);
                    const std::array<double, 3> move_up{after_up[0] - before[0], after_up[1] - before[1], after_up[2] - before[2]};
                    const double up_length = std::sqrt(dot(move_up, move_up));
                    expect(up_length > 1.0e-6 && dot(move_up, up) / up_length > 0.9,
                        "preview pointer up moves the eye up on the screen: " + where);
                    // One axis per event (BCAM-33): a diagonal event is exactly the step of its larger screen axis alone, for every attitude
                    // (6 px right with 3 px up = 6 px right; 3 px right with 6 px up = 6 px up; the screen mapping above then turns that
                    // one axis into azimuth and elevation).
                    const auto wide = preview_pointer_step(rotation, orbit[0], orbit[1], 6.0F, -3.0F);
                    const auto wide_alone = preview_pointer_step(rotation, orbit[0], orbit[1], 6.0F, 0.0F);
                    expect(wide.azimuth == wide_alone.azimuth && wide.elevation == wide_alone.elevation,
                        "a mostly horizontal pointer event is its horizontal axis alone: " + where);
                    const auto tall = preview_pointer_step(rotation, orbit[0], orbit[1], 3.0F, -6.0F);
                    const auto tall_alone = preview_pointer_step(rotation, orbit[0], orbit[1], 0.0F, -6.0F);
                    expect(tall.azimuth == tall_alone.azimuth && tall.elevation == tall_alone.elevation,
                        "a mostly vertical pointer event is its vertical axis alone: " + where);
                }
            }
            // #10044: a pointer step is always a number, whatever the rotation or the pointer (a NaN in the preview's angles would stay).
            {
                const float nan = std::numeric_limits<float>::quiet_NaN();
                const auto level = matrix(0, 0, 0);
                const auto finite_step = [](const eawr::presentation::godot_backend::PreviewPointerStep& step) { return std::isfinite(step.azimuth) && std::isfinite(step.elevation); };
                expect(finite_step(preview_pointer_step(level, 0.0F, 30.0F, nan, 3.0F)), "a NaN pointer move gives a finite step");
                expect(preview_pointer_step(level, 0.0F, 30.0F, 3.0F, nan).azimuth == 0.0F, "a NaN pointer move turns nothing");
                expect(finite_step(preview_pointer_step(level, nan, 30.0F, 3.0F, 3.0F)), "a NaN orbit gives a finite step");
                eawr::presentation::godot_backend::PreviewRotation zero{};
                expect(finite_step(preview_pointer_step(zero, 20.0F, 30.0F, 5.0F, -2.0F)),
                    "a zero rotation (zero-length vectors to normalise) gives a finite step");
                eawr::presentation::godot_backend::PreviewRotation broken = level;
                broken[0][0] = nan;
                broken[2][1] = std::numeric_limits<float>::infinity();
                expect(finite_step(preview_pointer_step(broken, 20.0F, 30.0F, 5.0F, -2.0F)), "a rotation that is not a number gives a finite step");
                // A rolled fighter (180 degrees) at the elevation limit keeps moving finite steps in both directions.
                const auto rolled = matrix(0, 0, 180);
                for (const float elevation : {-80.0F, 0.0F, 80.0F})
                    expect(finite_step(preview_pointer_step(rolled, 10.0F, elevation, 4.0F, 0.0F))
                        && finite_step(preview_pointer_step(rolled, 10.0F, elevation, 0.0F, 4.0F)),
                        "a rolled fighter gives finite steps at the elevation limit");
            }
            // Near the world's vertical the plain mapping is used, and held until the view is clear of the cone (hysteresis): a rolled
            // subject hovering at the gate's edge does not flip the step's sign between two events. An upside-down subject: the screen
            // mapping turns the azimuth the other way from the plain one. cos(elevation) is the sine of the view's angle to the vertical.
            {
                const auto upside_down = matrix(0, 0, 180);
                bool held = false;
                const auto step_at = [&](const float elevation) { return preview_pointer_step(upside_down, 0.0F, elevation, 8.0F, 0.0F, held); };
                expect(step_at(80.0F).azimuth < 0.0F && !held, "upside down, clear of the vertical: the screen mapping (azimuth turns against the pointer)");
                expect(step_at(86.0F).azimuth < 0.0F && !held, "upside down, in the band (cos 0.07), coming from clear: still the screen mapping");
                expect(step_at(88.5F).azimuth > 0.0F && held, "upside down, inside the cone (cos 0.026): the plain mapping, held");
                expect(step_at(86.0F).azimuth > 0.0F && held, "upside down, back in the band: the plain mapping is held, no flip");
                expect(step_at(85.7F).azimuth > 0.0F && held, "upside down, still in the band (cos 0.075, the exit is above 0.08): held");
                expect(step_at(84.0F).azimuth < 0.0F && !held, "upside down, clear of the band: the screen mapping again");
                expect(step_at(86.0F).azimuth < 0.0F && !held, "upside down, in the band again from clear: the screen mapping, no flip");
                // The stateless overload starts with a fresh gate.
                expect(preview_pointer_step(upside_down, 0.0F, 86.0F, 8.0F, 0.0F).azimuth < 0.0F, "the stateless step starts clear of the cone");
            }
            // A level subject keeps the plain mapping (pointer right = azimuth up, pointer up = elevation up, 0.25 degrees a pixel).
            const auto level = preview_pointer_step(matrix(0, 0, 0), 45.0F, 30.0F, 8.0F, -4.0F);
            close(level.azimuth, 2.0F, "a level subject: 8 px right turns the azimuth by 2 degrees");
            close(level.elevation, 0.0F, "a level subject: the smaller vertical axis of that event (4 px up) is dropped (BCAM-33 one axis per event)");
            const auto tall_level = preview_pointer_step(matrix(0, 0, 0), 45.0F, 30.0F, 4.0F, -8.0F);
            close(tall_level.azimuth, 0.0F, "a level subject: 4 px right is dropped when the vertical axis is larger");
            close(tall_level.elevation, 2.0F, "a level subject: 8 px up raises the elevation by 2 degrees");
            const auto tie = preview_pointer_step(matrix(0, 0, 0), 45.0F, 30.0F, 5.0F, -5.0F);
            close(tie.azimuth, 1.25F, "a tie between the axes goes to the azimuth");
            close(tie.elevation, 0.0F, "a tie between the axes drops the elevation");
            const auto still = preview_pointer_step(matrix(0, 0, 0), 45.0F, 30.0F, 0.0F, 0.0F);
            close(still.azimuth, 0.0F, "no pointer motion, no azimuth step");
            close(still.elevation, 0.0F, "no pointer motion, no elevation step");
            // The elevation is limited to -80..80 degrees (retail BCAM-33), not the free camera's 89.
            close(preview_clamp_elevation(85.0F), 80.0F, "the preview elevation stops at 80 degrees");
            close(preview_clamp_elevation(-89.0F), -80.0F, "the preview elevation stops at -80 degrees");
            close(preview_clamp_elevation(45.0F), 45.0F, "the preview elevation is untouched inside the limit");
            {
                // Driving the step the way the viewer does: a long upward drag walks the elevation up and stops at 80.
                float elevation = 30.0F;
                for (int event = 0; event < 400; ++event)
                    elevation = preview_clamp_elevation(elevation + preview_pointer_step(matrix(0, 0, 0), 0.0F, elevation, 1.0F, -8.0F).elevation);
                close(elevation, 80.0F, "a long upward drag ends at the 80 degree limit");
                for (int event = 0; event < 800; ++event)
                    elevation = preview_clamp_elevation(elevation + preview_pointer_step(matrix(0, 0, 0), 0.0F, elevation, 1.0F, 8.0F).elevation);
                close(elevation, -80.0F, "a long downward drag ends at the -80 degree limit");
            }
            // The rotation the viewer passes carries the subject's placement scale (0.5 for a corvette, 0.7 for a Y-Wing): the step is the same.
            for (const float scale : {0.5F, 0.7F, 3.0F}) {
                auto scaled = matrix(35, 0, 0);
                for (auto& row : scaled)
                    for (float& value : row) value *= scale;
                const auto unscaled_step = preview_pointer_step(matrix(35, 0, 0), 45.0F, 30.0F, 8.0F, -4.0F);
                const auto scaled_step = preview_pointer_step(scaled, 45.0F, 30.0F, 8.0F, -4.0F);
                close(scaled_step.azimuth, unscaled_step.azimuth, "a scaled rotation gives the same azimuth step");
                close(scaled_step.elevation, unscaled_step.elevation, "a scaled rotation gives the same elevation step");
                close(scaled_step.azimuth, 2.0F, "a level, yawed subject of any scale: 8 px right turns the azimuth by 2 degrees");
            }
        }
        const auto hardpoint = hardpoint_camera_offset({1, 0, 0});
        expect(hardpoint.has_value(), "horizontal hardpoint has a weapon frame");
        if (hardpoint) close((*hardpoint)[2], 200.0F, "hardpoint camera sits 200 units along frame up");
        expect(!hardpoint_camera_offset({0, 0, 1}), "vertical hardpoint without a defined zero-roll frame falls through");
    }
    {
        using namespace eawr::presentation::godot_backend;
        const std::array<float, 7> size_weight{1, 0, 0, 0, 0, 0, 0};
        std::vector<BattlecamCandidate> candidates{
            {1, 10, 2, {1, 0, 0, 0, 5, 0, 0}, false, 0},
            {2, 20, 0, {4, 0, 0, 0, 5, 0, 0}, true, 0},
            {3, 30, 0, {9, 0, 0, 0, 5, 0, 0}, false, 0}};
        rank_battlecam_candidates(candidates, size_weight);
        expect(candidates.front().entity == 3 && candidates.back().entity == 1, "saliency weights rank size");
        BattlecamRandom opening{5};
        expect(choose_battlecam_subject(candidates, size_weight, 0, true, opening) == 2, "opening prefers the selected subject");
        BattlecamRandom repeat{5};
        const auto picked = choose_battlecam_subject(candidates, size_weight, 3, false, repeat);
        expect(picked != 3, "selection avoids the prior subject when another type is available");
        const std::vector<BattlecamCandidate> shortcut_candidates{
            {1, 10, 2, {}, false, 0}, {2, 10, 0, {}, false, 0}, {3, 30, 0, {}, false, 0}};
        bool followed_target = false;
        for (std::uint32_t seed = 0; seed < 32; ++seed) {
            BattlecamRandom shortcut{seed};
            followed_target = followed_target || choose_battlecam_subject(shortcut_candidates, size_weight, 1, false, shortcut) == 2;
        }
        expect(followed_target, "attack target shortcut can select a target of the same type");
        BattlecamRandom empty{5};
        expect(choose_battlecam_subject({}, size_weight, 0, true, empty) == 0, "empty selection refuses startup");
    }
    {
        using namespace eawr::presentation::godot_backend;
        using Mode = ScriptCinematicMode;
        using Owner = CinematicOwner;
        expect(script_cinematic_mode(true, Owner::none) == Mode::start, "TSC-16: a start with no cinematic starts the battle camera");
        expect(script_cinematic_mode(true, Owner::movie) == Mode::end && script_cinematic_mode(true, Owner::story) == Mode::end,
            "TSC-16: a start ends the battle camera or the story camera and starts nothing");
        expect(script_cinematic_mode(true, Owner::in_game) == Mode::start, "TSC-16: a start over an in-game shot tries the battle camera");
        expect(script_cinematic_mode(true, Owner::demo_retry) == Mode::keep, "TSC-16: a start keeps a demo camera only our later try started");
        for (const auto owner : {Owner::none, Owner::in_game, Owner::movie, Owner::story, Owner::demo_retry})
            expect(script_cinematic_mode(false, owner) == Mode::end, "TSC-16: an end always ends, a special shot too");
        // With a special shot active: arrival and retreat are in-game shots, the superweapon's is a movie.
        expect(cinematic_owner(false, true, false, true, false) == Owner::in_game, "TSC-16: an arrival or retreat shot is an in-game cinematic");
        expect(cinematic_owner(false, false, true, true, false) == Owner::movie, "TSC-16: the superweapon's shot is a movie");
        expect(cinematic_owner(true, true, true, true, true) == Owner::story, "TSC-16: the story camera comes before every other shot");
        expect(cinematic_owner(false, false, false, false, true) == Owner::none, "TSC-16: no camera, no cinematic");

        // The dispatch, with a script's letterbox up before the call: over an arrival or retreat shot and with no camera at all, with
        // and without something to watch. The end comes first, so a start that finds nothing leaves neither the shot nor the bands.
        for (const bool shot_runs : {true, false}) for (const bool subject : {false, true}) {
            eawr::presentation::ui::CinematicBands bands;
            bands.request_script(true, 0.0);
            bool shot = shot_runs, movie = false, shot_at_search = true;
            if (shot) bands.set_movie(true);
            run_script_cinematic_mode(script_cinematic_mode(true, cinematic_owner(false, shot, false, shot, false)),
                [&] { shot = false; bands.set_movie(false); bands.release(eawr::presentation::ui::movie_letterbox_slide_seconds); },
                [&] { shot_at_search = shot; movie = subject; bands.set_movie(movie); });
            expect(!shot && !shot_at_search, "TSC-16: a start ends the running shot before it looks for a subject");
            expect(movie == subject && bands.wanted() == subject && !bands.script(), "TSC-16: only a battle camera that started keeps the bands");
            bands.set_movie(false); // the battle camera's own exit
            expect(!bands.wanted(), "TSC-16: no script letterbox is left behind the battle camera");
            for (int frame = 0; frame < 32; ++frame) bands.advance(1.0 / 60.0);
            expect(!bands.visible(), "TSC-16: the bands are gone after half a second");
        }
        int ends = 0, starts = 0;
        const auto run = [&](const Mode mode) { run_script_cinematic_mode(mode, [&] { ++ends; }, [&] { ++starts; }); };
        run(Mode::keep);
        expect(ends == 0 && starts == 0, "TSC-16: a kept demo camera is left alone");
        run(Mode::end);
        expect(ends == 1 && starts == 0, "TSC-16: an end starts nothing");

        // The demo battle: the first try finds nothing, a later one starts the camera, then a script takes over.
        DemoCameraTries tries;
        tries.tried(false);
        expect(!tries.retry(), "TSC-16: a failed first try leaves no camera of ours");
        tries.tried(false);
        expect(!tries.retry(), "TSC-16: nor does a failed later try");
        tries.tried(true);
        expect(tries.retry() && cinematic_owner(false, false, false, true, tries.retry()) == Owner::demo_retry, "TSC-16: the later try's camera is ours");
        tries.story_started();
        const auto story = script_cinematic_mode(true, cinematic_owner(true, false, false, true, tries.retry()));
        expect(!tries.retry() && story == Mode::end, "TSC-16: Start_Cinematic_Camera, then Start_Cinematic_Mode ends the story");
        tries.scripted(story);
        expect(tries.held(), "TSC-16: an end holds our tries back");
        tries.scripted(Mode::start);
        expect(!tries.held() && !tries.retry(), "TSC-16: a script's start lets them go on");
        DemoCameraTries first;
        first.tried(true);
        expect(!first.retry(), "TSC-16: the first try is the original's own request");
    }
    {
        // BCAM-27: target overshoot (look-ahead of the aim point) for flyby, belly and frigate.
        using namespace eawr::presentation::godot_backend;
        expect(battlecam_shot_overshoot(BattlecamShotKind::flyby) && battlecam_shot_overshoot(BattlecamShotKind::belly)
            && battlecam_shot_overshoot(BattlecamShotKind::frigate), "flyby/belly/frigate look ahead");
        expect(!battlecam_shot_overshoot(BattlecamShotKind::chase) && !battlecam_shot_overshoot(BattlecamShotKind::circle)
            && !battlecam_shot_overshoot(BattlecamShotKind::floating), "chase/circle/floating aim at the exact target");
        const BattlecamOvershootSettings defaults{};
        expect(defaults.reaction == 0.7F && defaults.inertia == 0.5F, "reaction 0.7 s, inertia 0.5 s");
        // A still target stays exactly where it is.
        {
            BattlecamOvershoot filter;
            bool still = true;
            for (int frame = 0; frame <= 90; ++frame) {
                const auto aim = filter.step({10, 20, 30}, defaults, frame / 30.0);
                still = still && std::abs(aim[0] - 10.0F) < 1.0e-3F && std::abs(aim[1] - 20.0F) < 1.0e-3F && std::abs(aim[2] - 30.0F) < 1.0e-3F;
            }
            expect(still, "a still target is not moved");
        }
        // A constant-speed target (1 unit per frame along x), history full: the smoothed copy (mean of 15 samples) trails by 7
        // frames, the aim reads it 21 frames back (x - 28) and adds the velocity over (0.7 + 0.25) s x 30 = 28.5 frames: x + 0.5.
        {
            BattlecamOvershoot filter;
            std::array<float, 3> aim{};
            for (int frame = 0; frame <= 120; ++frame) aim = filter.step({static_cast<float>(frame), 0, 0}, defaults, frame / 30.0);
            expect(std::abs(aim[0] - 120.5F) < 0.01F, "a steady target is led by the velocity extrapolation");
            expect(aim[1] == 0.0F && aim[2] == 0.0F, "no sideways drift");
        }
        // The first frame, and a repeated frame, return the same aim; the render rate does not change the result.
        {
            BattlecamOvershoot at30, at90;
            std::array<float, 3> a{}, b{};
            for (int frame = 0; frame <= 60; ++frame) {
                const float x = static_cast<float>(frame) * 0.5F;
                a = at30.step({x, 0, 0}, defaults, frame / 30.0);
                for (int sub = 0; sub < 3; ++sub) b = at90.step({x, 0, 0}, defaults, (frame * 3 + sub) / 90.0);
            }
            expect(std::abs(a[0] - b[0]) < 0.01F, "any render rate gives the same look-ahead");
        }
        // Reset starts a new shot at its first target; the output is deterministic.
        {
            BattlecamOvershoot filter;
            static_cast<void>(filter.step({100, 0, 0}, defaults, 5.0));
            filter.reset();
            const auto first = filter.step({5, 6, 7}, defaults, 0.0);
            expect(first[0] == 5.0F && first[1] == 6.0F && first[2] == 7.0F, "a new shot starts at its first target");
        }
    }
    {
        // BCAM-30: hardpoint auto field of view.
        using namespace eawr::presentation::godot_backend;
        std::array<bool, 3> seen{};
        for (std::uint32_t draw = 0; draw < 12; ++draw) seen[BattlecamAutoFov::make(draw, 150.0F).mode] = true;
        expect(seen[0] && seen[1] && seen[2], "all three auto field-of-view modes are reachable");
        expect(BattlecamAutoFov::make(1U, 150.0F).trigger_frame == 75.0F && BattlecamAutoFov::make(2U, 150.0F).trigger_frame == 70.0F,
            "mode 1 triggers at half the shot, mode 2 five frames earlier");
        expect(std::abs(BattlecamAutoFov::measured_degrees(100.0F, 100.0F) - 90.0F) < 0.01F, "the measured angle is 2 x atan(R / D)");
        // Mode 0 never changes the field of view.
        {
            auto fov = BattlecamAutoFov::make(0U, 150.0F);
            bool none = true;
            for (float frame = 0.0F; frame < 150.0F; frame += 1.0F) none = none && !fov.evaluate(frame, 150.0F, 55.0F, 500.0F, 100.0F);
            expect(none, "mode 0 leaves the field of view alone");
        }
        // Mode 1: a big target close up (measured 90, clamped to 55 = no change) / a small far one (measured ~11, clamped to 25).
        {
            auto fov = BattlecamAutoFov::make(1U, 150.0F);
            std::optional<float> last;
            for (float frame = 0.0F; frame < 150.0F; frame += 1.0F) last = fov.evaluate(frame, 150.0F, 55.0F, 10.0F, 100.0F);
            expect(last && std::abs(*last - 25.0F) < 0.01F, "mode 1 zooms in to the measured angle, clamped to 25");
            auto big = BattlecamAutoFov::make(1U, 150.0F);
            bool changed = false;
            for (float frame = 0.0F; frame < 150.0F; frame += 1.0F) changed = changed || big.evaluate(frame, 150.0F, 55.0F, 50.0F, 100.0F).has_value();
            expect(!changed, "a measured angle within 10 degrees of the current one adds no keys");
        }
        // Mode 2 goes three quarters of the way, then the rest; the keys only appear when more than 35 frames remain.
        {
            auto fov = BattlecamAutoFov::make(2U, 150.0F);
            std::optional<float> early, late;
            for (float frame = 0.0F; frame < 150.0F; frame += 1.0F) {
                const auto value = fov.evaluate(frame, 150.0F, 55.0F, 10.0F, 100.0F);
                if (frame == 78.0F) early = value;
                if (frame == 149.0F) late = value;
            }
            expect(early && *early < 55.0F && *early > 25.0F, "mode 2 is part-way after its first keys");
            expect(late && std::abs(*late - 25.0F) < 0.01F, "mode 2 ends on the measured angle");
            auto short_shot = BattlecamAutoFov::make(2U, 150.0F);
            bool fired = false;
            for (float frame = 0.0F; frame < 150.0F; frame += 1.0F) fired = fired || short_shot.evaluate(frame, 76.0F, 55.0F, 10.0F, 100.0F).has_value();
            expect(!fired, "with 35 frames or fewer remaining nothing is added");
        }
        close(BattlecamAutoFov::game_degrees_from_vertical(0.0F), 55.0F, "an unreadable camera uses 55 degrees");
    }
    {
        // BCAM-24: camera lag per shot; the position lags, the aim point is the key's own.
        using namespace eawr::presentation::godot_backend;
        expect(battlecam_shot_lag(BattlecamShotKind::chase) == 0.99F, "chase lag is 0.99");
        for (const auto kind : {BattlecamShotKind::circle, BattlecamShotKind::flyby, BattlecamShotKind::belly, BattlecamShotKind::frigate})
            expect(battlecam_shot_lag(kind) == 0.9F, "circle/flyby/belly/frigate lag is 0.9");
        expect(battlecam_shot_lag(BattlecamShotKind::floating) == 0.0F && battlecam_hardpoint_lag == 0.9F, "floating 0, hardpoint 0.9");
        // BCAM-24 step response: the camera sits on the subject, the subject is displaced by 1; after n logical frames the camera
        // has covered 1 - lag^n of that displacement (26/45/60 percent at 1/2/3 s for the chase's 0.99).
        for (const auto& [seconds, share] : {std::pair{1, 0.26F}, std::pair{2, 0.45F}, std::pair{3, 0.60F}}) {
            BattlecamLag filter;
            static_cast<void>(filter.step({0, 0, 0}, 0.99F, 0.0));
            std::array<float, 3> position{};
            for (int frame = 1; frame <= seconds * 30; ++frame) position = filter.step({1, 0, 0}, 0.99F, frame / 30.0);
            expect(std::abs(position[0] - share) < 0.01F, "chase lag covers about 26/45/60 percent at 1/2/3 s");
        }
        {
            BattlecamLag none;
            std::array<float, 3> position{};
            for (int frame = 0; frame <= 90; ++frame) position = none.step({static_cast<float>(frame), 0, 0}, 0.0F, frame / 30.0);
            expect(position[0] == 90.0F, "lag 0 follows the key exactly (the old behaviour)");
        }
        BattlecamLag filter;
        static_cast<void>(filter.step({5, 6, 7}, 0.9F, 1.0));
        const auto held = filter.step({50, 60, 70}, 0.9F, 1.0);
        expect(held == std::array<float, 3>{5, 6, 7}, "an unchanged shot clock keeps the camera");
        filter.reset();
        expect(filter.step({1, 2, 3}, 0.9F, 5.0) == std::array<float, 3>{1, 2, 3}, "a new shot starts at its key position");
        // One 1/10 s step equals three 1/30 s steps (render-rate independent).
        BattlecamLag fine, coarse;
        static_cast<void>(fine.step({0, 0, 0}, 0.99F, 0.0));
        static_cast<void>(coarse.step({0, 0, 0}, 0.99F, 0.0));
        std::array<float, 3> a{}, b{};
        for (int i = 1; i <= 30; ++i) a = fine.step({1, 0, 0}, 0.99F, i / 30.0);
        for (int i = 1; i <= 10; ++i) b = coarse.step({1, 0, 0}, 0.99F, i / 10.0);
        expect(std::abs(a[0] - b[0]) < 1e-4F, "lag is independent of the render step");
        // #10044, BCAM-28: the C preview lags the eye's offset from the subject, not the subject's own travel. The subject flies at 5 units
        // per logical frame and turns 2 degrees per frame while the player sweeps the azimuth 1 degree per frame; the eye must sit exactly
        // where the same sweep puts it around a subject that hangs still (the player's input moves the eye by the expected amount), and
        // the old law (lag on the world position) trails the subject by about nine frames of travel (45 units) instead.
        {
            const float radians = std::numbers::pi_v<float> / 180.0F;
            BattlecamLag about, still, world;
            float worst = 0.0F, trailed = 0.0F;
            for (int frame = 0; frame <= 120; ++frame) {
                const float yaw = 2.0F * frame * radians;
                const float c = std::cos(yaw), s = std::sin(yaw);
                const auto o = preview_offset(100.0F, 1.0F * frame, 30.0F);
                const std::array<float, 3> turned{c * o[0] - s * o[1], s * o[0] + c * o[1], o[2]};
                const std::array<float, 3> pivot{5.0F * frame, 0.0F, 0.0F};
                const std::array<float, 3> key{pivot[0] + turned[0], pivot[1] + turned[1], pivot[2] + turned[2]};
                const double elapsed = frame / 30.0;
                const auto eye = about.step_about(pivot, key, battlecam_preview_lag, elapsed);
                const auto expected = still.step(turned, battlecam_preview_lag, elapsed);
                const auto old_eye = world.step(key, battlecam_preview_lag, elapsed);
                for (std::size_t i = 0; i < 3; ++i) {
                    worst = std::max(worst, std::abs(eye[i] - pivot[i] - expected[i]));
                    trailed = std::max(trailed, std::abs(old_eye[i] - eye[i]));
                }
            }
            expect(worst < 1.0e-2F, "the preview eye moves around a flying, turning subject by what the same sweep gives around a still one");
            expect(trailed > 30.0F, "the old world-position lag trailed a flying subject like a chase camera (guard for the test's premise)");
        }
        {
            BattlecamLag about;
            const std::array<float, 3> offset{60.0F, 0.0F, 40.0F};
            std::array<float, 3> eye{};
            for (int frame = 0; frame <= 90; ++frame) {
                const std::array<float, 3> pivot{8.0F * frame, 3.0F * frame, 0.0F};
                eye = about.step_about(pivot, {pivot[0] + offset[0], pivot[1] + offset[1], pivot[2] + offset[2]}, 0.9F, frame / 30.0);
                expect(std::abs(eye[0] - pivot[0] - offset[0]) < 1.0e-3F && std::abs(eye[1] - pivot[1]) < 1.0e-3F
                    && std::abs(eye[2] - pivot[2] - offset[2]) < 1.0e-3F, "a fixed orbit keeps its distance around a fast subject");
            }
        }
    }
    {
        // BCAM-25: the shared shake effect.
        using namespace eawr::presentation::godot_backend;
        expect(battlecam_shot_shake(BattlecamShotKind::chase) && battlecam_shot_shake(BattlecamShotKind::floating),
            "chase and floating shake");
        expect(battlecam_shot_shake(BattlecamShotKind::frigate)->length_scale == 2.0F && battlecam_hardpoint_shake().length_scale == 2.0F,
            "frigate and hardpoint shake over twice the shot");
        expect(!battlecam_shot_shake(BattlecamShotKind::circle) && !battlecam_shot_shake(BattlecamShotKind::flyby)
            && !battlecam_shot_shake(BattlecamShotKind::belly), "circle, flyby and belly do not shake");
        const BattlecamShake shake;
        expect(shake.frequency == 10.0F && shake.amplitude_right == 20.0F && shake.amplitude_up == 20.0F
            && shake.ease_in == 0.0F && shake.ease_out == 0.1F, "retail shake defaults");
        float peak = 0.0F, tail_peak = 0.0F;
        bool moved = false;
        for (int frame = 0; frame <= 120; ++frame) {
            const float elapsed = static_cast<float>(frame) / 30.0F;
            const auto a = shake.offset(77U, elapsed, 4.0F), b = shake.offset(77U, elapsed, 4.0F);
            expect(a == b, "the shake is deterministic for a seed");
            peak = std::max({peak, std::abs(a[0]), std::abs(a[1])});
            moved = moved || a != shake.offset(78U, elapsed + 0.5F, 4.0F);
            if (elapsed >= 3.9F) tail_peak = std::max({tail_peak, std::abs(a[0]), std::abs(a[1])});
        }
        expect(peak <= 20.0F && peak > 1.0F, "shake stays within the amplitude and does move");
        expect(moved, "the shake moves over the shot");
        expect(shake.offset(1U, 1.5F, 4.0F) == shake.offset(999U, 1.5F, 4.0F), "the retail noise has no seed");
        expect(shake.offset(77U, 4.0F, 4.0F) == std::array<float, 2>{0.0F, 0.0F}, "the shake has faded out at the end of the shot");
        expect(tail_peak < 20.0F * 0.1F / 0.1F * 0.34F, "the last tenth of the shot eases out");
        // The retail 3-octave noise (the debug build): right axis from (x, 0, 0), up axis from (x, 0, 100), x = frames * frequency / 1000.
        // Reference values from an independent re-implementation of that function; a long shot keeps the ease-out envelope at 1.
        const auto early = shake.offset(77U, 0.0F, 4.0F);
        close(early[0], 0.0F, "the right axis starts at exactly zero");
        expect(std::abs(early[1]) < 0.6F, "the up axis starts within a hundredth of a degree of zero");
        struct Pin final { float elapsed, right, up; };
        for (const Pin pin : {Pin{0.5F, 2.87996850F, 2.44819630F}, Pin{1.0F, 1.05233834F, 4.09243961F}, Pin{2.5F, 4.23342966F, 2.24760944F},
                              Pin{5.0F, 8.86851996F, -3.01501833F}, Pin{10.0F, 4.06736842F, -1.05557640F}, Pin{33.3F, -2.35170083F, -1.95122175F}}) {
            const auto pinned = shake.offset(1U, pin.elapsed, 1000.0F);
            expect(std::abs(pinned[0] - pin.right) < 2.0e-3F && std::abs(pinned[1] - pin.up) < 2.0e-3F, "retail noise value at a pinned frame");
        }
        // The camera moves a tenth of the offset; the view aims at a point 1000 units along the view, moved by all of it.
        std::array<float, 3> eye{0, 0, 0}, aim{100, 0, 0};
        BattlecamShake::apply(eye, aim, {10.0F, 0.0F});
        close(eye[1], -1.0F, "the eye moves one tenth of the shake");
        close(aim[1], -10.0F, "the far aim point moves all of the shake");
        close(aim[0], 1000.0F, "the aim point is 1000 units along the view");
        // #9497: the turn of the view is the same for every subject size (fighter squadron, corvette / small cruiser, capital
        // ship), about offset / 1000 radians, and the tracked craft stays within a few degrees of the screen centre (the eye share adds offset / 10 / distance).
        for (const float distance : {97.0F, 400.0F, 3000.0F}) {
            std::array<float, 3> shaken_eye{0, 0, 0}, shaken_aim{distance, 0, 0};
            const std::array<float, 3> craft = shaken_aim;
            BattlecamShake::apply(shaken_eye, shaken_aim, {20.0F, 20.0F});
            const auto direction = [](const std::array<float, 3>& from, const std::array<float, 3>& to) {
                const std::array<float, 3> d{to[0] - from[0], to[1] - from[1], to[2] - from[2]};
                const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                return std::array<float, 3>{d[0] / length, d[1] / length, d[2] / length};
            };
            const auto view = direction(shaken_eye, shaken_aim), to_craft = direction(shaken_eye, craft);
            const float cosine = view[0] * to_craft[0] + view[1] * to_craft[1] + view[2] * to_craft[2];
            const float degrees = std::acos(std::min(cosine, 1.0F)) * 180.0F / 3.14159265F;
            expect(degrees < 4.0F, "a full shake keeps the craft within 4 degrees of the view centre at every subject distance");
        }
    }
    {
        // BCAM-26: the chase spiral.
        using namespace eawr::presentation::godot_backend;
        expect(battlecam_shot_spiral(BattlecamShotKind::chase) && !battlecam_shot_spiral(BattlecamShotKind::floating)
            && !battlecam_shot_spiral(BattlecamShotKind::circle) && !battlecam_shot_spiral(BattlecamShotKind::frigate),
            "only the chase has the spiral");
        const BattlecamSpiral spiral;
        expect(spiral.frequency == 0.001F && spiral.amplitude_scale == std::array<float, 3>{10.0F, 1.0F, 10.0F}, "BCAM-26 constants");
        const float radius = 7.0F;
        float peak[3]{};
        bool varies = false;
        for (int i = 0; i < 2000; ++i) {
            const std::array<float, 3> position{static_cast<float>(i) * 37.0F - 30000.0F, static_cast<float>(i % 17) * 211.0F - 900.0F,
                                                static_cast<float>(i % 5) * 400.0F};
            const auto a = spiral.offset(position, radius), b = spiral.offset(position, radius);
            expect(a == b, "the spiral is stable for a fixed position");
            for (std::size_t axis = 0; axis < 3; ++axis) peak[axis] = std::max(peak[axis], std::abs(a[axis]));
            varies = varies || a != spiral.offset({position[0] + 1500.0F, position[1], position[2]}, radius);
        }
        expect(varies, "the spiral changes with the camera position");
        expect(peak[0] <= 10.0F * radius && peak[1] <= radius && peak[2] <= 10.0F * radius, "the spiral stays within 10R / R / 10R");
        expect(peak[0] > 2.0F * radius && peak[2] > 2.0F * radius && peak[1] > 0.2F * radius, "the spiral uses its amplitudes");
        // The debug build's single-octave gradient noise read at position x 0.001 (right axis), with the last coordinate 100 and
        // 303.14159 further for the up and forward axes; reference values from an independent re-implementation (radius 7).
        struct SpiralPin final { std::array<float, 3> position, offset; };
        for (const SpiralPin& pin : {SpiralPin{{-4000.0F, 4500.0F, 0.0F}, {17.5F, 0.0F, 23.13889F}},
                                     SpiralPin{{-1237.5F, 820.25F, -40.0F}, {8.42037F, -0.48078F, 13.00499F}},
                                     SpiralPin{{2500.0F, -3100.0F, 300.0F}, {0.07997F, 0.28724F, -22.03925F}},
                                     SpiralPin{{512.0F, -777.0F, 123.0F}, {18.52021F, -0.93864F, 18.88218F}}}) {
            const auto got = spiral.offset(pin.position, radius);
            expect(std::abs(got[0] - pin.offset[0]) < 3.0e-2F && std::abs(got[1] - pin.offset[1]) < 3.0e-2F
                       && std::abs(got[2] - pin.offset[2]) < 3.0e-2F, "retail gradient noise value at a pinned camera position");
        }
        // Retail composition (debug build camera transform): the spiral is an effect like the shake. Its offset (world vector) moves the
        // eye by a tenth and the aim by all of it, the aim being a point 1000 units along the view, not the tracked craft.
        {
            std::array<float, 3> eye{0, -1000, 0}, aim{0, 0, 0};
            const auto before = eye;
            const auto want = spiral.world_offset(eye, aim, radius);
            spiral.apply(eye, aim, radius);
            for (std::size_t i = 0; i < 3; ++i) {
                close(eye[i], before[i] + 0.1F * want[i], "the spiral moves the eye a tenth of its offset");
                close(aim[i], before[i] + (i == 1 ? 1000.0F : 0.0F) + want[i], "the spiral turns the view: far aim point plus all of the offset");
            }
        }
        // The eye never leaves 0.1 x |(10R, R, 10R)| of its lagged position: R (about 1.43 R), not the 10 R the camera used to be pushed.
        {
            float worst = 0.0F;
            const float limit = 0.1F * std::sqrt(10.0F * 10.0F + 1.0F + 10.0F * 10.0F) * radius;
            for (int i = 0; i < 3000; ++i) {
                const std::array<float, 3> start{static_cast<float>(i) * 29.0F - 40000.0F, static_cast<float>(i % 23) * 173.0F - 1900.0F,
                                                 static_cast<float>(i % 7) * 150.0F - 300.0F};
                std::array<float, 3> moved = start, subject{start[0] + 45.0F, start[1] + 38.0F, start[2] + 11.0F};
                spiral.apply(moved, subject, radius);
                worst = std::max(worst, std::hypot(std::hypot(moved[0] - start[0], moved[1] - start[1]), moved[2] - start[2]));
            }
            expect(worst <= limit + 1.0e-3F, "the spiral moves the eye at most a tenth of its amplitude");
            expect(worst > 0.2F * radius, "the spiral still moves the eye");
        }
        // Shake and spiral add into one offset that is applied once (retail), whatever order they were evaluated in.
        {
            const std::array<float, 2> shake_offset{7.0F, -4.0F};
            std::array<float, 3> eye{1200.0F, -900.0F, 40.0F}, aim{1260.0F, -860.0F, 52.0F};
            const auto before = eye, aim_before = aim;
            const auto shake_world = BattlecamShake::world_offset(eye, aim, shake_offset);
            const auto spiral_world = spiral.world_offset(eye, aim, radius);
            apply_battlecam_effects(eye, aim, shake_offset, spiral, radius);
            const float aim_length = std::hypot(std::hypot(aim_before[0] - before[0], aim_before[1] - before[1]), aim_before[2] - before[2]);
            for (std::size_t i = 0; i < 3; ++i) {
                const float total = shake_world[i] + spiral_world[i];
                close(eye[i], before[i] + 0.1F * total, "combined effects move the eye a tenth of the summed offset");
                close(aim[i], before[i] + 1000.0F * (aim_before[i] - before[i]) / aim_length + total, "combined effects turn the view by the summed offset");
            }
            std::array<float, 3> untouched_eye = before, untouched_aim = aim_before;
            apply_battlecam_effects(untouched_eye, untouched_aim, std::nullopt, std::nullopt, radius);
            expect(untouched_eye == before && untouched_aim == aim_before, "no effect active: the pose is untouched");
        }
    }
    {
        // #9831 BCAM-04/BCAM-08: an object-attached key follows its subject while it is in the pose table (the sensor list, the fading
        // ghosts, the map props) and its last resolved pose once it is gone; the camera is never frozen while the shot runs. Retail
        // resolves by ID with fog off; whether it shows units the sensors miss is unproven (open item), so ours never peeks.
        using namespace eawr::presentation::godot_backend;
        BattlecamSubjectPose cached;
        cached.position = {100.0, 200.0, 0.0};
        cached.rotation = {{{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}};
        BattlecamSubjectPose seen = cached;
        seen.position = {110.0, 190.0, 5.0};
        const auto live = resolve_battlecam_subject(seen, std::array<double, 3>{999, 999, 999}, cached);
        expect(live.source == BattlecamSubjectSource::live && live.pose.position == seen.position, "a visible subject is followed at its visible pose");
        const auto fogged = resolve_battlecam_subject(std::nullopt, std::array<double, 3>{120.0, 180.0, 7.0}, cached);
        expect(fogged.source == BattlecamSubjectSource::tracked && fogged.pose.position == std::array<double, 3>{120.0, 180.0, 7.0}
                && fogged.pose.rotation == cached.rotation,
            "a subject out of the player's sensors but still in the pose table (a ghost, a prop) is followed: its drawn position, the last rotation");
        const auto gone = resolve_battlecam_subject(std::nullopt, std::nullopt, cached);
        expect(gone.source == BattlecamSubjectSource::cached && gone.pose.position == cached.position && gone.pose.rotation == cached.rotation,
            "a destroyed subject is followed at its last resolved pose");
        expect(resolve_battlecam_subject(std::nullopt, std::array<double, 3>{1, 2, 3}, std::nullopt).source == BattlecamSubjectSource::none,
            "a key with nothing resolved keeps the previous camera");

        // Lag metric (BattlecamLag fed a hand-made key, not the resolver): a chase of a fighter that crosses the edge of the player's
        // sensors for 40 frames (0.67 s). The lagged eye must keep gliding; frozen for the gap (the old rule) it caught up in one frame when the subject was visible again, a
        // jump in the eye's step (its second difference).
        const auto run = [](const bool follow_hidden) {
            BattlecamLag lag;
            float eye = 0.0F, previous = 0.0F, previous_step = 0.0F;
            double worst = 0.0, typical = 0.0;
            for (int frame = 0; frame < 200; ++frame) {
                const double t = frame / 60.0;
                const std::array<float, 3> key{static_cast<float>(2700.0 * t), 0.0F, 40.0F}; // a fast fighter, 45 units per frame
                const bool hidden = frame >= 60 && frame < 100;
                if (frame == 0 || !hidden || follow_hidden) eye = lag.step(key, 0.99F, t)[0];
                const float step = std::abs(eye - previous);
                if (frame >= 2) {
                    const double change = std::abs(step - previous_step);
                    if (frame < 60) typical = std::max(typical, change);
                    if (frame >= 100) worst = std::max(worst, change);
                }
                previous = eye;
                previous_step = step;
            }
            return std::pair<double, double>{worst, typical};
        };
        const auto followed = run(true), frozen = run(false);
        expect(followed.first <= 2.0 * followed.second + 1.0e-3, "lag metric: keeping the lag stepping through a sensor gap leaves no catch-up jump in the eye");
        expect(frozen.first > 100.0 * frozen.second, "lag metric: the old freeze caught up in one frame when the subject was visible again (the metric sees it)");

        // The same limit, driven through resolve_battlecam_subject with a STATIONARY subject (the case the lag-only run above cannot
        // show: the key moves only through the shot's own offset path). The subject is visible, then in a 40-frame gap with nothing but
        // its cached pose (a destroyed or untracked subject), then visible again at the same place; the eye key is its position plus
        // its rotated shot offset, which glides through the gap.
        const auto resolve_run = [&](const bool follow_hidden) {
            BattlecamLag lag;
            std::optional<BattlecamSubjectPose> cache;
            BattlecamSubjectPose still;
            still.position = {500.0, 300.0, 20.0};
            still.rotation = {{{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}};
            std::array<float, 3> eye{}, previous{};
            float previous_step = 0.0F;
            double worst = 0.0, typical = 0.0;
            bool gap_source_ok = true, resumed_live = true, rotation_kept = true;
            for (int frame = 0; frame < 200; ++frame) {
                const bool hidden = frame >= 60 && frame < 100;
                const double t = frame / 60.0;
                const auto resolution = resolve_battlecam_subject(hidden ? std::nullopt : std::optional<BattlecamSubjectPose>{still},
                    std::nullopt, cache);
                if (resolution.source != BattlecamSubjectSource::none) cache = resolution.pose;
                if (hidden) gap_source_ok = gap_source_ok && resolution.source == BattlecamSubjectSource::cached;
                else if (frame >= 100) resumed_live = resumed_live && resolution.source == BattlecamSubjectSource::live;
                rotation_kept = rotation_kept && resolution.pose.rotation == still.rotation && resolution.pose.position == still.position;
                const std::array<double, 3> path{-2000.0 + 600.0 * t, 40.0, 10.0}; // the shot's offset path in the subject frame
                std::array<float, 3> key{};
                for (std::size_t row = 0; row < 3; ++row) {
                    key[row] = static_cast<float>(resolution.pose.position[row]);
                    for (std::size_t col = 0; col < 3; ++col) key[row] += static_cast<float>(resolution.pose.rotation[row][col] * path[col]);
                }
                if (frame == 0 || !hidden || follow_hidden) eye = lag.step(key, 0.99F, t);
                const float step = std::hypot(eye[0] - previous[0], eye[1] - previous[1], eye[2] - previous[2]);
                if (frame >= 2) {
                    const double change = std::abs(step - previous_step);
                    if (frame < 60) typical = std::max(typical, change);
                    if (frame >= 100) worst = std::max(worst, change);
                }
                previous = eye;
                previous_step = step;
            }
            expect(gap_source_ok && resumed_live && rotation_kept, "a stationary subject resolves cached through the gap and live after, pose unchanged");
            return std::pair<double, double>{worst, typical};
        };
        const auto still_followed = resolve_run(true), still_frozen = resolve_run(false);
        expect(still_followed.first <= 2.0 * still_followed.second + 1.0e-3,
            "stationary subject: following through a sensor gap leaves no catch-up jump when it is visible again");
        expect(still_frozen.first > 100.0 * still_frozen.second,
            "stationary subject: the old freeze caught up in one frame (the metric sees it)");
    }
    {
        // A subject that is not in the visible set keeps its held rotation; its ship slot (recycled, so possibly another ship now) is
        // not read. A visible subject (nothing held) reads the live box.
        using namespace eawr::presentation::godot_backend;
        const RotationMatrix held{{{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}};
        const RotationMatrix recycled{{{1, 0, 0}, {0, 0, -1}, {0, 1, 0}}};
        bool read = false;
        const auto hidden = select_subject_rotation(std::optional<RotationMatrix>{held}, [&]() -> std::optional<RotationMatrix> {
            read = true;
            return recycled;
        });
        expect(hidden && *hidden == held && !read, "a held rotation wins and the (stale) ship slot is not read");
        const auto visible = select_subject_rotation(std::nullopt, [&]() -> std::optional<RotationMatrix> {
            read = true;
            return recycled;
        });
        expect(visible && *visible == recycled && read, "a visible subject reads the live box");
        expect(!select_subject_rotation(std::nullopt, []() -> std::optional<RotationMatrix> { return std::nullopt; }),
            "no held rotation and no box: no pose");
    }
    {
        // BCAM-10 variant A: the vertical sign is random (presentation random), both signs are reachable and deterministic per seed.
        using namespace eawr::presentation::godot_backend;
        bool above = false, below = false;
        BattlecamRandom a{4242U}, b{4242U};
        for (int i = 0; i < 400; ++i) {
            const auto first = BattlecamChase::make(5.0F, a), second = BattlecamChase::make(5.0F, b);
            expect(first.start == second.start && first.end == second.end, "chase variants are deterministic per seed");
            if (first.duration == 4.0F && first.start[1] < 0.0F && first.end[1] > 0.0F) continue; // variant B crosses the plane
            expect(first.start[1] * first.end[1] > 0.0F, "variant A keeps one vertical side for both endpoints");
            above = above || first.start[1] > 0.0F;
            below = below || first.start[1] < 0.0F;
        }
        expect(above && below, "both vertical signs are reachable");
    }
    {
        // BCAM-28: the C-key preview keeps the camera moving: lag 0.9 and the default shake for as long as it is on.
        using namespace eawr::presentation::godot_backend;
        expect(battlecam_preview_lag == 0.9F, "preview lag is 0.9");
        const auto shake = battlecam_preview_shake();
        float peak = 0.0F, late_peak = 0.0F;
        for (int frame = 0; frame <= 30 * 600; frame += 3) {
            const auto o = shake.offset(9U, static_cast<float>(frame) / 30.0F, battlecam_preview_shake_seconds);
            peak = std::max({peak, std::abs(o[0]), std::abs(o[1])});
            if (frame >= 30 * 590) late_peak = std::max({late_peak, std::abs(o[0]), std::abs(o[1])});
        }
        expect(peak <= 20.0F && peak > 5.0F, "the preview drift stays within 20 units and moves");
        expect(late_peak > 1.0F, "the preview drift never fades out (ten minutes in it still moves)");
    }
    {
        using namespace eawr::presentation::godot_backend;
        BattlecamRandom first{12345U}, second{12345U}, scaled{12345U};
        for (int i = 0; i < 32; ++i) {
            const auto a = BattlecamChase::make(5.0F, first);
            const auto b = BattlecamChase::make(5.0F, second);
            const auto c = BattlecamChase::make(50.0F, scaled);
            expect(a.start == b.start && a.end == b.end && a.duration == b.duration, "seeded chase is deterministic");
            expect(a.duration >= 2.0F && a.duration <= 4.0F, "chase duration is within BCAM-10 bounds");
            const auto end = a.at(a.duration);
            expect(a.at(0.0F) == a.start, "chase starts at its first endpoint");
            const auto mid = a.at(a.duration * 0.5F);
            for (std::size_t axis = 0; axis < 3; ++axis) {
                close(end[axis], a.end[axis], "chase reaches its final endpoint");
                close(mid[axis], (a.start[axis] + a.end[axis]) * 0.5F, "chase interpolates linearly");
                close(c.start[axis], a.start[axis] * 10.0F, "chase scales with model bounds");
            }
        }
    }
    {
        const camera::TacticalFrame original{1280, 720, 45, 1, 10000, {0, 100, 200}, {0, 0, 0}, {0, 1, 0}};
        const std::array<float, 3> subject{100, 20, -40};
        auto entry = camera::movie_frame(original, subject, 0);
        auto later = camera::movie_frame(original, subject, 5);
        expect(entry && later && entry.value().target == subject && later.value().target == subject,
            "movie camera keeps the supplied visible subject in view");
        expect(entry && later && entry.value().eye != later.value().eye, "movie camera moves on presentation time");
        expect(entry && entry.value().near_plane == original.near_plane && entry.value().far_plane == original.far_plane,
            "movie director keeps authored clipping");
        const std::array<float, 3> moved{110, 25, -30};
        auto followed = camera::movie_frame(original, moved, 5);
        expect(later && followed, "moving movie subject accepted");
        if (later && followed) for (std::size_t i = 0; i < 3; ++i)
            close(followed.value().eye[i] - later.value().eye[i], moved[i] - subject[i], "movie follows without a camera cut");
        expect(!camera::movie_frame(original, subject, -1), "movie refuses negative elapsed time");
        expect(!camera::movie_frame(original, subject, std::numeric_limits<double>::infinity()), "movie refuses non-finite time");
        expect(original.eye == std::array<float, 3>{0, 100, 200}, "tactical return frame remains intact");
    }
    test_view_yaw_pan();
    test_pan_speed_scale();
    test_three_second_held_key_rates();
    test_orbit_pitch_limits_and_persistence();
    test_orbit_zoom_resumes_smoothly();
    test_orbit_frame_rate_independence();
    test_foc_mouse_unit_law();
    test_drag_displacement_frame_rate();
    test_bounds_and_basis();
    test_corners_and_cancellation();
    test_zoom_and_push();
    test_atomic_rejections();
    test_fixed_capture();
    test_viewport_transaction();
    test_viewport_aspect();
    test_target_height();
    test_set_zoom();
    test_zoom_inertia_and_pitch();
    test_scroll_ramp();
    test_scroll_release_law();
    test_boundary_diagonal_frame_rate();
    test_concurrent_zoom_pan_frame_rate();
    test_flat_distance_spline_idle_pitch();
    test_battlecam_pose_guard();
    return failures == 0 ? 0 : 1;
}
