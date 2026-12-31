#include "eawr/presentation/animation/land_locomotion_clips.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

namespace eawr::presentation::animation {
std::optional<float> land_aim_yaw(const std::optional<float> previous, const float movement_yaw,
    const float degrees_per_tick, const bool moving, const LandAimDirection bearing, const LandAimDirection muzzle) noexcept {
    const bool tracking = bearing.x != 0.0 || bearing.y != 0.0;
    if (!tracking && (!moving || !previous)) return previous;
    if (!(degrees_per_tick > 0.0F)) return moving ? std::nullopt : previous;
    float desired = movement_yaw;
    if (tracking) {
        // Placement maps model -Y to facing. A sideways or rear-facing marker
        // cannot define a forward rifle pose. In that case aim the body alone.
        const double offset = muzzle.y < 0.0 ? std::atan2(muzzle.x, -muzzle.y) : 0.0;
        desired = static_cast<float>((std::atan2(bearing.y, bearing.x) - offset) * 180.0 / std::numbers::pi);
    }
    const float yaw = previous.value_or(movement_yaw);
    const float error = std::remainder(desired - yaw, 360.0F);
    if (!tracking && std::abs(error) <= degrees_per_tick) return std::nullopt;
    return std::remainder(yaw + std::clamp(error, -degrees_per_tick, degrees_per_tick), 360.0F);
}

double land_clip_fraction(const double presented_tick, const std::uint64_t tick, const std::uint64_t shot_step) noexcept {
    // Combat events carry the step's starting tick. The snapshot counts completed steps.
    if (tick && shot_step == tick - 1) return 0.0;
    const double delta = presented_tick - static_cast<double>(tick);
    return delta > 0.0 && delta < 1.0 ? delta : 0.0;
}

std::uint64_t land_clip_position(const std::uint64_t position, const std::uint32_t frames,
    const float fps, const float rate, const bool loop, const double ticks) noexcept {
    if (!frames) return 0;
    if (!(ticks > 0.0 && ticks <= 1.0)) return position;
    const auto end = static_cast<std::uint64_t>(frames) * land_clip_subdivisions;
    const double step = std::round(static_cast<double>(fps) * std::max(rate, 0.0F)
        * land_clip_subdivisions / sim::tactical::logical_frames_per_second);
    if (!std::isfinite(step) || step < 0.0) return position;
    // Scale before wrapping so even multiple strides per tick retain their phase.
    const double amount = std::round(step * ticks);
    if (loop) {
        const auto increment = static_cast<std::uint64_t>(std::fmod(amount, static_cast<double>(end)));
        return (position % end + increment) % end;
    }
    if (position >= end || amount >= static_cast<double>(end - position)) return end;
    return position + static_cast<std::uint64_t>(amount);
}

namespace {
float movement_rate(const LandClipInputs& i, float authored) noexcept {
    const float fraction = i.maximum_speed > 0 ? i.speed / i.maximum_speed : 0;
    const float multiplier = authored != 0 ? i.maximum_speed / authored : 1;
    return std::max(fraction, i.turn_fraction) * multiplier;
}
}
void LandClipInputs::set_linear_speeds(const float world_speed, const float world_maximum, const float land_multiplier,
    const std::uint32_t logical_fps) noexcept {
    const float world_units_per_authored_speed = land_multiplier * static_cast<float>(logical_fps);
    speed = world_speed / world_units_per_authored_speed;
    maximum_speed = world_maximum / world_units_per_authored_speed;
}

LandTurnPhase land_turn_phase(const LandTurnPhase phase, const bool was_turning, const bool turning,
    const bool finished, const LandMotion motion, const float speed) noexcept {
    // WLAN-04/05. A pivot may finish while the published start clock is
    // already running. A cosmetic ending must not mask that clock, or remain
    // pending behind a looping MOVE and fire on a later order.
    if (speed > 0 || (!turning && motion == LandMotion::starting)) return LandTurnPhase::main;
    if (turning != was_turning) return turning ? LandTurnPhase::begin : LandTurnPhase::end;
    return finished ? LandTurnPhase::main : phase;
}

LandClip land_turn_end(const LandClip active) noexcept {
    using enum LandClip;
    switch (active) {
    case turn_left_begin: case turn_left: case turn_left_half: case turn_left_quarter: case turn_left_end:
        return turn_left_end;
    case turn_right_begin: case turn_right: case turn_right_half: case turn_right_quarter: case turn_right_end:
        return turn_right_end;
    default: return idle;
    }
}

bool LandClipInputs::turns_left() const noexcept {
    // LR13-15/16. Desired minus actual yaw is positive on the left,
    // including for walkers without an opening. A half turn wraps right.
    if (heading_degrees == 0 && pre_turn) return land_turn_end(active) == LandClip::turn_left_end;
    if (infantry) return heading_degrees < 0;
    return heading_degrees >= 0 && heading_degrees < 180;
}

LandClipChoice select_land_clip(const LandClipInputs& i, const std::optional<bool> tracking) noexcept {
    LandClipChoice result;
    if (i.bike) {
        result.blend_seconds = 0.5F;
        result.start_frame = LandStartFrame::carried;
        if (i.motion == LandMotion::starting) return {LandClip::start, 1, 0.5F, LandStartFrame::zero, false};
        if (i.motion == LandMotion::stopping && i.speed < 0.55F * i.maximum_speed)
            return {LandClip::stop, 1, 0.5F, LandStartFrame::zero, false};
        if (i.motion != LandMotion::moving && i.motion != LandMotion::stopping && i.motion != LandMotion::turning) return {};
        const float threshold = i.motion == LandMotion::turning ? 0.0F : 10.0F;
        const auto desired = i.heading_degrees > threshold ? LandClip::turn_left :
            i.heading_degrees < -threshold ? LandClip::turn_right :
            i.motion == LandMotion::turning ? i.active : LandClip::move;
        result.kind = (desired == LandClip::turn_left && i.active == LandClip::turn_right) ||
            (desired == LandClip::turn_right && i.active == LandClip::turn_left) ? LandClip::move : desired;
        return result;
    }
    // UA-15: a shot that replaces no clip cannot hold the opening stride back.
    const bool aligning = i.motion == LandMotion::stopped && i.aligning_start && !tracking.value_or(false)
        && (i.ticks_since_shot > land_attack_hold_ticks || (!i.has_attack && !i.has_attack_idle));
    // WLAN-04/06. After braking, the departure blend starts with the
    // first moving sample. Keep the same planted leg throughout alignment.
    if (i.walk_transition && aligning && i.active == LandClip::stop && i.stop_variant && i.stop_variant <= i.stop_clip_count)
        return {LandClip::stop, 0, 0, LandStartFrame::carried, false, i.stop_variant - 1U};
    if (i.walk_transition && (i.motion == LandMotion::starting || aligning))
        return {LandClip::start, i.move_speed != 0 ? i.maximum_speed / i.move_speed : 1, 0.2F, LandStartFrame::zero, false};
    if (i.walk_transition && i.motion == LandMotion::stopping && i.stop_point && i.stop_clip_count != 0) {
        const float phase = std::clamp(i.cycle_phase, 0.0F, 0.999999F);
        const auto index = i.stop_variant && i.stop_variant <= i.stop_clip_count
            ? i.stop_variant - 1U : static_cast<std::uint32_t>(phase * static_cast<float>(i.stop_clip_count));
        return {LandClip::stop, movement_rate(i, i.move_speed), 0.2F, LandStartFrame::carried, false, index};
    }
    if (i.motion == LandMotion::turning && i.has_turn) {
        const float rate = i.stopped_turn_rate > 0 && i.rotation_speed > 0 ? i.stopped_turn_rate / i.rotation_speed : 1;
        // LR13-15/16: a sampled heading delta can be zero for both the opening
        // and the exit. The simulation owns the step across those samples.
        if (i.pre_turn && i.pivot_clip) {
            constexpr LandClip turns[]{LandClip::turn_left_begin, LandClip::turn_left, LandClip::turn_left_half,
                LandClip::turn_left_quarter, LandClip::turn_left_end, LandClip::turn_right_begin, LandClip::turn_right,
                LandClip::turn_right_half, LandClip::turn_right_quarter, LandClip::turn_right_end};
            if (i.pivot_clip <= std::size(turns)) {
                const auto phase = (i.pivot_clip - 1U) % 5U;
                return {turns[i.pivot_clip - 1U], rate, phase == 0U || phase == 4U ? 0.2F : 4.0F / 30.0F,
                    LandStartFrame::zero, false};
            }
        }
        const bool left = i.turns_left();
        LandClip clip = left ? LandClip::turn_left : LandClip::turn_right;
        if (i.pre_turn) {
            if (i.turn_phase != LandTurnPhase::main) {
                clip = i.turn_phase == LandTurnPhase::begin ?
                    (left ? LandClip::turn_left_begin : LandClip::turn_right_begin) :
                    land_turn_end(i.active);
                return {clip, rate, 0.2F, LandStartFrame::zero, false};
            }
            const float angle = std::abs(i.heading_degrees);
            if (angle < 22.5F) clip = left ? LandClip::turn_left_quarter : LandClip::turn_right_quarter;
            else if (angle < 45) clip = left ? LandClip::turn_left_half : LandClip::turn_right_half;
            // LR13-15/16: choose the step on entry. Crossing an angle threshold
            // during that step must not restart it. A reversal can interrupt it.
            if (!i.turn_finished && (i.active == (left ? LandClip::turn_left : LandClip::turn_right)
                || i.active == (left ? LandClip::turn_left_half : LandClip::turn_right_half)
                || i.active == (left ? LandClip::turn_left_quarter : LandClip::turn_right_quarter)))
                clip = i.active;
            return {clip, rate, 4.0F / 30.0F, LandStartFrame::zero, false};
        }
        return {clip, 1, std::min(i.infantry_turn_blend, i.turn_duration), LandStartFrame::zero, false};
    }
    // LR13-18: the stop clip normally finishes before the standing stance. Until the
    // sim publishes that gate, settle when neither translation nor turning supplies stride.
    const bool standing = i.motion == LandMotion::stopped || (i.walk_transition && i.motion == LandMotion::stopping
        && i.speed <= 0.0F && i.turn_fraction <= 0.0F);
    if (standing && i.barrage && i.has_attack)
        return {LandClip::attack, 1, i.attack_blend,
            i.active == LandClip::attack ? LandStartFrame::carried : LandStartFrame::zero, true};
    // UA-04: a member standing still that fired lately plays ATTACK once per shot (0.1 s blend from an attack clip) and
    // otherwise holds ATTACKIDLE (looped); a model without ATTACKIDLE returns to idle when ATTACK has ended.
    if (standing && (tracking.has_value() || i.ticks_since_shot <= land_attack_hold_ticks)) {
        const bool in_attack = i.active == LandClip::attack, in_stance = i.active == LandClip::attack_idle;
        if (i.has_attack && (i.ticks_since_shot == 0 || (in_attack && !i.attack_finished)))
            // The short blend needs a settled stance or a finished ATTACK. A shot into a running one takes the long blend.
            return {LandClip::attack, 1, !i.blending && (in_stance || (in_attack && i.attack_finished)) ? 0.1F : i.attack_blend,
                LandStartFrame::zero, false};
        if (i.has_attack_idle && tracking.value_or(true))
            return {LandClip::attack_idle, 1, in_attack ? 0.1F : i.attack_idle_blend, LandStartFrame::random, true};
    }
    if (standing && (i.active == LandClip::attack || i.active == LandClip::attack_idle))
        result.blend_seconds = i.attack_idle_blend; // the stance ends: back to idle over the stance blend
    if (standing || (i.motion != LandMotion::moving && i.motion != LandMotion::stopping)
        || (!i.walk_transition && i.speed <= 0 && i.turn_fraction <= 0)) {
        // LR13-07: Spread Out changes base idle independently of the moving crouch clip.
        if (i.spread_out && i.has_crouch_idle) result.kind = LandClip::crouch_idle;
        // Infantry TRANSITION ends in ATTACKIDLE. Blend the actual stance clips
        // on a stationary toggle, including the last step into a wider row.
        if (result.kind == LandClip::crouch_idle && (i.active == LandClip::idle || i.active == LandClip::crouch))
            result.blend_seconds = i.crouch_idle_walk_blend;
        else if (result.kind == LandClip::idle && (i.active == LandClip::crouch_idle
            || (i.walk_transition && i.active == LandClip::stop)))
            result.blend_seconds = i.idle_walk_blend;
        return result;
    }
    result.kind = !i.walk_transition && i.spread_out && i.has_crouch ? LandClip::crouch :
        (!i.walk_transition && i.has_walk && i.speed < i.maximum_speed * i.cutoff ? LandClip::walk : LandClip::move);
    if (!i.walk_transition && i.blending &&
        (i.active == LandClip::move || i.active == LandClip::walk || i.active == LandClip::crouch)) result.kind = i.active;
    const float authored = result.kind == LandClip::walk ? i.walk_speed : result.kind == LandClip::crouch ? i.crouch_speed : i.move_speed;
    result.rate = movement_rate(i, authored);
    result.blend_seconds = i.walk_transition ? 0 : result.kind == LandClip::crouch ?
        (i.team ? i.squad_crouch_blend : i.crouch_blend) : (i.team ? i.squad_move_blend : i.move_blend);
    result.start_frame = i.walk_transition ? LandStartFrame::carried :
        (i.active == LandClip::move || i.active == LandClip::walk || i.active == LandClip::crouch ?
            LandStartFrame::normalized : LandStartFrame::random);
    if (!i.walk_transition && (i.active == LandClip::idle || i.active == LandClip::crouch_idle))
        result.blend_seconds = result.kind == LandClip::crouch ? i.crouch_idle_walk_blend : i.idle_walk_blend;
    return result;
}
float land_clip_speed(const float member_speed, const float team_speed, const bool has_team_speed) noexcept {
    // Only while the squad moves: a halted squad has speed 0 while its members still walk to their slots.
    return has_team_speed && std::isfinite(team_speed) && team_speed > 0.0F ? team_speed : member_speed;
}
float land_bike_roll(float current, float rate, float limit, LandClip active) noexcept {
    rate = std::max(rate, 0.0F);
    limit = std::max(limit, 0.0F);
    const float target = active == LandClip::turn_left ? -limit : active == LandClip::turn_right ? limit : 0;
    return std::clamp(current + std::clamp(target - current, -rate, rate), -limit, limit);
}
float land_flyer_roll(float current, float rate, float limit, float turn_degrees, float max_turn) noexcept {
    rate = std::max(rate, 0.0F);
    limit = std::max(limit, 0.0F);
    if (!std::isfinite(turn_degrees)) turn_degrees = 0.0F;
    if (std::abs(turn_degrees) <= 0.01F || !(max_turn > 0.0F))
        return std::clamp(current - std::clamp(current, -rate, rate), -limit, limit);
    return std::clamp(current - rate * std::clamp(turn_degrees / max_turn, -1.0F, 1.0F), -limit, limit);
}
float land_turn_fraction(const float facing_delta, const float turn_rate_limit, const float ticks_per_second) noexcept {
    if (!std::isfinite(facing_delta) || !std::isfinite(turn_rate_limit) || !std::isfinite(ticks_per_second)
        || turn_rate_limit <= 0.0F || ticks_per_second <= 0.0F) return 0.0F;
    return std::clamp(std::abs(facing_delta) * ticks_per_second / turn_rate_limit, 0.0F, 1.0F);
}
} // namespace eawr::presentation::animation
