#include "eawr/presentation/animation/land_locomotion_clips.hpp"

#include "eawr/sim/tactical/types.hpp"
#include <array>
#include <cmath>
#include <iostream>
#include <iterator>
#include <limits>

using namespace eawr::presentation::animation;
int main() {
    {
        // Q5. Opposite targets, a moving shot and death between shots.
        // The muzzle's model +X leans 45 degrees left of model forward (-Y).
        constexpr LandAimDirection north{0, 7}, south{0, -4}, rifle{1, -1};
        auto yaw = land_aim_yaw({}, 0, 15, false, north, rifle);
        if (yaw != 15) return 90;
        yaw = land_aim_yaw(yaw, 0, 15, false, north, rifle);
        yaw = land_aim_yaw(yaw, 0, 15, false, north, rifle);
        if (yaw != 45) return 91; // +45 placement yaw plus the local rifle angle points north
        if (land_aim_yaw(yaw, 0, 15, false, {}, {}) != yaw) return 92; // hold when target is lost
        if (land_aim_yaw(yaw, 0, 15, false, south, {}) != 30) return 93; // replacement, no snap
        if (land_aim_yaw(yaw, 0, 15, true, {}, {}) != 30 || land_aim_yaw(15.0F, 0, 15, true, {}, {})) return 94;
        if (land_aim_yaw({}, 0, 0, false, north, {}) || land_aim_yaw({}, 0, 15, false, {}, rifle)) return 95;
        if (land_aim_yaw({}, 170, 15, true, south, {}) != -175) return 96;
        if (land_aim_yaw({}, 80, 15, false, north, {0, 1}) != 90) return 97;
    }
    {
        constexpr auto no_shot = std::numeric_limits<std::uint64_t>::max();
        constexpr auto frame = land_clip_subdivisions;
        const auto fraction = land_clip_fraction(42.5, 42, no_shot);
        if (fraction != 0.5 || land_clip_fraction(42.0, 42, no_shot) != 0.0) return 80;
        // A paused presentation can repeat any number of times. The next
        // commit still advances once from the original position.
        const auto draw = [=](double presented) {
            return land_clip_position(3 * frame, 12, 30, 1.5F, true, land_clip_fraction(presented, 42, no_shot));
        };
        const auto paused = draw(42.5);
        if (paused != 3 * frame + 768 || draw(42.5) != paused || draw(42.75) != 4 * frame + 128
            || draw(42.5) != paused) return 81;
        if (land_clip_position(3 * frame, 12, 30, 1.5F, true, 1.0) != 4 * frame + 512) return 82;
        // The outgoing clip has its own fps, rate and end. Its weight
        // continues to change even while its final pose is held.
        if (land_clip_position(5 * frame, 6, 60, 2, false, fraction) != 6 * frame
            || land_clip_position(6 * frame, 6, 60, 2, false, fraction) != 6 * frame
            || land_outgoing_weight(2, 4, fraction) != 0.375F
            || land_outgoing_weight(0, 4, 0) != 1 || land_outgoing_weight(4, 4, 0) != 0
            || land_outgoing_weight(0, 0, 0) != 0) return 83;
        if (land_clip_position(5 * frame, 6, 60, 2, true, fraction) != frame
            || land_clip_position(0, 6, 30, 15, true, fraction) != frame + 512) return 84;
        if (land_clip_position(123, 6, 30, 0, true, fraction) != 123
            || land_clip_position(123, 6, 30, -1, false, fraction) != 123
            || land_clip_position(123, 0, 30, 1, true, fraction) != 0) return 85;
        // Rewind, stale history and a skipped launch hold the committed pose.
        // Fast-forward resumes sampling at the newly consumed tick alone.
        if (draw(41.75) != 3 * frame || draw(43.0) != 3 * frame || draw(47.25) != 3 * frame
            || land_clip_fraction(47.25, 47, no_shot) != 0.25
            || land_clip_fraction(42.5, 42, 41) != 0 || land_clip_fraction(43.5, 43, 41) != 0.5
            || land_clip_fraction(0.5, 0, no_shot) != 0.5) return 86;
    }
    {
        LandClipInputs stock;
        stock.motion = LandMotion::moving;
        stock.move_speed = 0.8F;
        stock.set_linear_speeds(46.8F, 46.8F, 1.56F, eawr::sim::tactical::logical_frames_per_second);
        if (std::abs(select_land_clip(stock).rate - 1.25F) > 0.0001F) return 70;
        stock.motion = LandMotion::starting;
        stock.walk_transition = true;
        stock.move_speed = 0.8117F;
        stock.set_linear_speeds(0, 1.2F * 2 * eawr::sim::tactical::logical_frames_per_second, 2, eawr::sim::tactical::logical_frames_per_second);
        if (std::abs(select_land_clip(stock).rate - 1.2F / 0.8117F) > 0.0001F) return 71;
    }
    struct Example { const char* name; float maximum, authored, rate; bool bike; };
    constexpr std::array examples{
        Example{"Stormtrooper", 0.8F, 0.8F, 1.0F, false},
        Example{"Rebel_Trooper", 1.0F, 0.65F, 1.0F / 0.65F, false},
        Example{"AT-ST", 1.2F, 0.8117F, 1.2F / 0.8117F, false},
        Example{"AT-AT", 0.5F, 0.1366F, 0.5F / 0.1366F, false},
        Example{"bike", 1.0F, 3.0F, 1.0F, true}};
    for (const auto& example : examples) {
        LandClipInputs input;
        input.motion = LandMotion::moving;
        input.maximum_speed = input.speed = example.maximum;
        input.move_speed = example.authored;
        input.bike = example.bike;
        const auto choice = select_land_clip(input);
        if (choice.kind != LandClip::move || std::abs(choice.rate - example.rate) > 0.0001F) {
            std::cerr << example.name << " rate or clip mismatch\n";
            return 1;
        }
    }
    LandClipInputs input;
    input.motion = LandMotion::moving; input.maximum_speed = 1; input.speed = 0.3F;
    input.cutoff = 0.6F; input.has_walk = true; input.walk_speed = 0.366F;
    if (select_land_clip(input).kind != LandClip::walk) return 2;
    input.spread_out = true; input.has_crouch = true;
    if (select_land_clip(input).kind != LandClip::crouch) return 3;
    {
        auto cover = input;
        cover.motion = LandMotion::stopped;
        cover.speed = 0;
        if (select_land_clip(cover).kind != LandClip::idle) return 102;
        cover.has_crouch_idle = true;
        cover.has_crouch = false;
        cover.active = LandClip::idle;
        cover.idle_walk_blend = 0.375F;
        cover.crouch_idle_walk_blend = 0.25F;
        const auto resting = select_land_clip(cover, false);
        if (resting.kind != LandClip::crouch_idle || !resting.loop || resting.rate != 1) return 103;
        if (resting.blend_seconds != 0.25F) return 108;
        cover.active = resting.kind;
        if (select_land_clip(cover).blend_seconds != 0) return 109;
        cover.spread_out = false;
        const auto rise = select_land_clip(cover);
        if (rise.kind != LandClip::idle || rise.blend_seconds != 0.375F) return 110;
        cover.spread_out = true;
        cover.has_crouch = true;
        cover.motion = LandMotion::moving;
        cover.speed = 0.3F;
        const auto stride = select_land_clip(cover);
        if (stride.kind != LandClip::crouch || stride.blend_seconds != 0.25F) return 104;
        cover.active = stride.kind;
        cover.motion = LandMotion::stopping;
        cover.speed = 0;
        const auto settled = select_land_clip(cover);
        if (settled.kind != LandClip::crouch_idle || settled.blend_seconds != 0.25F) return 105;
        cover.motion = LandMotion::stopped;
        cover.has_attack = true;
        cover.ticks_since_shot = 0;
        if (select_land_clip(cover).kind != LandClip::attack) return 106;
        cover.ticks_since_shot = land_no_shot;
        cover.spread_out = false;
        if (select_land_clip(cover).kind != LandClip::idle) return 107;
    }
    input.blending = true; input.active = LandClip::walk;
    if (select_land_clip(input).kind != LandClip::walk) return 7;
    input.blending = false;
    input.walk_transition = true;
    if (select_land_clip(input).kind != LandClip::move) return 8;
    input.walk_transition = false;
    input.bike = true; input.spread_out = false; input.heading_degrees = 15;
    input.active = LandClip::turn_right;
    if (select_land_clip(input).kind != LandClip::move) return 4;
    if (land_bike_roll(34, 2, 35, LandClip::turn_right) != 35) return 5;
    if (land_bike_roll(1, 2, 35, LandClip::move) != 0) return 6;
    // LR6-22: into the turn (left is negative), rate limited, clamped by the authored angle, level again when straight.
    if (land_flyer_roll(0, 4.5F, 20, 5, 4) != -4.5F || land_flyer_roll(-18, 4.5F, 20, 5, 4) != -20
        || land_flyer_roll(3, 4.5F, 20, -0.5F, 1) != 5.25F || land_flyer_roll(3, 4.5F, 20, 0.01F, 1) != 0) return 23;
    input = {}; input.motion = LandMotion::turning; input.has_turn = true; input.pre_turn = true;
    input.heading_degrees = 30; input.stopped_turn_rate = 7.5F; input.rotation_speed = 2.5F;
    const auto turn = select_land_clip(input);
    if (turn.kind != LandClip::turn_left_half || turn.rate != 3 || turn.loop) return 9;
    input.turn_phase = LandTurnPhase::end; input.heading_degrees = 10; input.active = LandClip::turn_left_half;
    if (select_land_clip(input).kind != LandClip::turn_left_end) return 10;
    // WLAN-04..06. Feed the committed clip back into each order, including
    // the second tick of the ending and a new order during a step.
    for (const bool left : {false, true}) {
        LandClipInputs walker;
        walker.pre_turn = walker.has_turn = walker.walk_transition = true;
        walker.maximum_speed = walker.move_speed = 1;
        LandClipInputs clock = walker;
        clock.motion = LandMotion::turning;
        clock.stopped_turn_rate = 1; clock.rotation_speed = 0.5F;
        constexpr LandClip phases[]{LandClip::turn_left_begin, LandClip::turn_left, LandClip::turn_left_half,
            LandClip::turn_left_quarter, LandClip::turn_left_end, LandClip::turn_right_begin, LandClip::turn_right,
            LandClip::turn_right_half, LandClip::turn_right_quarter, LandClip::turn_right_end};
        for (std::uint8_t k = 0; k < std::size(phases); ++k) {
            clock.pivot_clip = static_cast<std::uint8_t>(k + 1U);
            const auto sample = select_land_clip(clock);
            if (sample.kind != phases[k] || sample.loop || sample.rate != 2) return 120;
        }
        const auto step = [&](const LandClip expected) {
            const auto next = select_land_clip(walker);
            walker.active = next.kind;
            return next.kind == expected;
        };
        if (!step(LandClip::idle)) return 108;
        walker.motion = LandMotion::turning;
        walker.turn_phase = land_turn_phase(LandTurnPhase::main, false, true, false, walker.motion, 0);
        const float sign = left ? 1.0F : -1.0F;
        LandClipInputs plain;
        plain.motion = LandMotion::turning;
        plain.has_turn = true;
        plain.heading_degrees = sign * 30;
        if (select_land_clip(plain).kind != (left ? LandClip::turn_left : LandClip::turn_right)) return 130;
        plain.heading_degrees = sign * 180;
        if (select_land_clip(plain).kind != LandClip::turn_right) return 131;
        plain.infantry = true;
        plain.heading_degrees = sign * 30;
        if (select_land_clip(plain).kind != (left ? LandClip::turn_right : LandClip::turn_left)) return 132;
        walker.heading_degrees = sign * 90;
        walker.stopped_turn_rate = 1;
        walker.rotation_speed = 0.5F;
        if (select_land_clip(walker).rate != 2) return 121;
        if (!step(left ? LandClip::turn_left_begin : LandClip::turn_right_begin)) return 109;
        walker.heading_degrees = 0;
        if (!step(left ? LandClip::turn_left_begin : LandClip::turn_right_begin)) return 118;
        walker.turn_phase = land_turn_phase(walker.turn_phase, true, true, true, walker.motion, 0);
        const auto full = left ? LandClip::turn_left : LandClip::turn_right;
        for (const float angle : {90.0F, 44.0F, 21.0F}) {
            walker.heading_degrees = sign * angle;
            if (!step(full)) return 110;
        }
        walker.turn_finished = true;
        if (!step(left ? LandClip::turn_left_quarter : LandClip::turn_right_quarter)) return 111;
        walker.turn_finished = false;
        walker.heading_degrees = -sign * 30;
        if (!step(left ? LandClip::turn_right_half : LandClip::turn_left_half)) return 112;
        walker.turn_phase = land_turn_phase(walker.turn_phase, true, false, false, LandMotion::stopped, 0);
        walker.heading_degrees = 0;
        const auto end = left ? LandClip::turn_right_end : LandClip::turn_left_end;
        if (!step(end) || !step(end)) return 113;
        walker.motion = LandMotion::starting;
        walker.turn_phase = land_turn_phase(LandTurnPhase::begin, true, false, false, walker.motion, 0);
        if (walker.turn_phase != LandTurnPhase::main) return 119;
        if (!step(LandClip::start)) return 114;
        walker.motion = LandMotion::moving;
        walker.speed = 1;
        if (land_turn_phase(LandTurnPhase::end, false, false, false, walker.motion, walker.speed)
            != LandTurnPhase::main) return 120;
        if (!step(LandClip::move)) return 115;
        walker.heading_degrees = -90;
        if (!step(LandClip::move)) return 116;
        walker.motion = LandMotion::stopping;
        walker.speed = 0;
        if (!step(LandClip::idle)) return 117;
    }
    input = {}; input.motion = LandMotion::stopping; input.walk_transition = true;
    input.stop_clip_count = 4; input.cycle_phase = 0.6F;
    // The pending stop gate leaves the published state at stopping. The renderer
    // feeds the previous clip back as active on each frame, including on restart.
    input.active = LandClip::move;
    input.maximum_speed = 1.2F;
    input.move_speed = 0.8F;
    const auto standing_walker = select_land_clip(input);
    if (standing_walker.kind != LandClip::idle) return 12;
    input.active = standing_walker.kind;
    const auto held_stance = select_land_clip(input);
    if (held_stance.kind != LandClip::idle || !held_stance.loop) return 75;
    input.active = held_stance.kind;
    input.motion = LandMotion::moving;
    input.speed = input.maximum_speed;
    const auto restart = select_land_clip(input);
    if (restart.kind != LandClip::move || restart.start_frame != LandStartFrame::carried
        || std::abs(restart.rate - 1.5F) > 0.0001F) return 76;
    input.active = restart.kind;
    input.motion = LandMotion::stopping;
    input.speed = 0;
    input.has_attack = true; input.ticks_since_shot = 0;
    if (select_land_clip(input).kind != LandClip::attack) return 72;
    input.ticks_since_shot = land_no_shot; input.speed = 0.1F;
    if (select_land_clip(input).kind != LandClip::move) return 73;
    input.speed = 0; input.turn_fraction = 0.1F;
    if (select_land_clip(input).kind != LandClip::move) return 74;
    input.turn_fraction = 0;
    input.stop_point = true;
    if (select_land_clip(input).stop_index != 2) return 11;
    input.stop_variant = 2;
    const auto committed = select_land_clip(input);
    if (committed.kind != LandClip::stop || committed.stop_index != 1 || committed.loop) return 81;
    input.cycle_phase = 0;
    if (select_land_clip(input).stop_index != 1) return 82;
    input = {}; input.motion = LandMotion::starting; input.walk_transition = true;
    input.maximum_speed = 1.2F; input.move_speed = 0.8F;
    const auto start = select_land_clip(input);
    if (start.kind != LandClip::start || std::abs(start.rate - 1.5F) > 0.0001F || start.loop || start.blend_seconds != 0.2F
        || start.start_frame != LandStartFrame::zero) return 13;
    input.motion = LandMotion::stopped; input.active = LandClip::stop; input.aligning_start = true;
    if (select_land_clip(input, false).kind != LandClip::start) return 121;
    if (select_land_clip(input, true).kind == LandClip::start) return 123;
    // A redirect releases the simulation stop region one sample before
    // moving again. Keep the outgoing region until the start clock runs.
    auto redirect = input;
    redirect.stop_clip_count = 3;
    redirect.stop_variant = 3;
    const auto plant = select_land_clip(redirect, false);
    if (plant.kind != LandClip::stop || plant.stop_index != 2 || plant.rate != 0 || plant.loop
        || plant.blend_seconds != 0 || plant.start_frame != LandStartFrame::carried) return 141;
    if (select_land_clip(redirect, true).kind == LandClip::stop) return 142;
    redirect.motion = LandMotion::starting;
    redirect.aligning_start = false;
    redirect.stop_variant = 0;
    const auto departure = select_land_clip(redirect, false);
    if (departure.kind != LandClip::start || departure.start_frame != LandStartFrame::zero
        || departure.blend_seconds != start.blend_seconds || departure.rate != start.rate) return 143;
    input.aligning_start = false;
    if (select_land_clip(input).kind != LandClip::idle) return 122;
    input.idle_walk_blend = 0.5F;
    const auto settle = select_land_clip(input);
    if (settle.blend_seconds != input.idle_walk_blend) return 124;
    input.motion = LandMotion::moving; input.speed = input.maximum_speed;
    const auto walk_transition = select_land_clip(input);
    if (walk_transition.kind != LandClip::move || walk_transition.blend_seconds != 0
        || walk_transition.start_frame != LandStartFrame::carried) return 14;
    input = {}; input.bike = true; input.motion = LandMotion::starting;
    const auto bike_start = select_land_clip(input);
    if (bike_start.kind != LandClip::start || bike_start.blend_seconds != 0.5F || bike_start.loop) return 15;
    input.motion = LandMotion::stopping; input.maximum_speed = 1; input.speed = 0.5F;
    const auto bike_stop = select_land_clip(input);
    if (bike_stop.kind != LandClip::stop || bike_stop.blend_seconds != 0.5F || bike_stop.loop
        || bike_stop.start_frame != LandStartFrame::zero) return 16;
    input.motion = LandMotion::moving; input.speed = 1; input.heading_degrees = 15;
    const auto bike_lean = select_land_clip(input);
    if (bike_lean.kind != LandClip::turn_left || bike_lean.rate != 1 || bike_lean.blend_seconds != 0.5F
        || bike_lean.start_frame != LandStartFrame::carried) return 17;
    input.heading_degrees = -15;
    if (select_land_clip(input).kind != LandClip::turn_right) return 40;
    for (const float error : {-10.0F, 10.0F}) {
        input.heading_degrees = error;
        if (select_land_clip(input).kind != LandClip::move) return 41;
    }
    if (land_turn_fraction(-0.01F, 0.6F, 30.0F) < 0.499F
        || land_turn_fraction(-0.01F, 0.6F, 30.0F) > 0.501F
        || land_turn_fraction(1.0F, 0.6F, 30.0F) != 1.0F
        || land_turn_fraction(1.0F, 0.0F, 30.0F) != 0.0F) return 18;
    // N7: a negative authored rate or limit leaves the roll at zero instead of reaching a clamp with its bounds reversed.
    if (land_bike_roll(0, -2, 35, LandClip::turn_right) != 0 || land_bike_roll(0, 2, -35, LandClip::turn_left) != 0
        || land_bike_roll(5, -2, -35, LandClip::move) != 0) return 19;
    // #6976 B: a member's own speed wobbles around the walk cutoff while its squad moves at a steady speed. Fed the member
    // speed, the choice flips between MOVE and WALK on nearly every step (no blend hold is set here); fed the squad speed,
    // the member speed varying under the steady squad speed, the choice and the clip rate stay the same on every step.
    {
        const float wobble[] = {0.62F, 0.58F, 0.61F, 0.57F, 0.63F, 0.59F, 0.6F, 0.56F, 0.64F, 0.58F};
        const auto flips = [&](const bool use_team) {
            LandClip active = LandClip::move; int count = 0; float first_rate = -1.0F; bool rate_changed = false;
            for (const float own : wobble) {
                LandClipInputs step;
                step.motion = LandMotion::moving; step.maximum_speed = 1.0F; step.cutoff = 0.6F; step.move_speed = 1.0F;
                step.walk_speed = 0.6F; step.has_walk = true; step.team = true; step.squad_move_blend = 0.2F;
                step.speed = land_clip_speed(own, 0.75F, use_team); step.active = active;
                const auto choice = select_land_clip(step);
                if (first_rate < 0.0F) first_rate = choice.rate;
                if (use_team && choice.rate != first_rate) rate_changed = true;
                if (choice.kind != active) ++count;
                active = choice.kind;
            }
            return rate_changed ? -1 : count;
        };
        if (flips(false) < 5) return 31;                           // the wobbling member speed does flip (the bug)
        if (flips(true) != 0) return 32;                           // the steady squad speed does not
        // A halted squad (speed 0) whose member is still walking to its slot: the member's own speed and rate stand, no idle.
        if (land_clip_speed(0.4F, 0.0F, true) != 0.4F) return 34;
        {
            LandClipInputs catching;
            catching.motion = LandMotion::moving; catching.maximum_speed = 1.0F; catching.cutoff = 0.6F; catching.move_speed = 1.0F;
            catching.walk_speed = 0.6F; catching.has_walk = true; catching.team = true; catching.squad_move_blend = 0.2F;
            catching.speed = land_clip_speed(0.4F, 0.0F, true);
            const auto choice = select_land_clip(catching);
            if (choice.kind != LandClip::walk || choice.rate <= 0.0F) return 35;
        }
        if (land_clip_speed(0.3F, 0.7F, false) != 0.3F || land_clip_speed(0.3F, 0.7F, true) != 0.7F) return 33;
    }
    // UA-04 on land: a stationary member that fires plays ATTACK once, then holds ATTACKIDLE, then returns to idle.
    input = {}; input.motion = LandMotion::stopped; input.has_attack = input.has_attack_idle = true;
    input.attack_blend = 0.2F; input.attack_idle_blend = 0.4F;
    if (select_land_clip(input).kind != LandClip::idle) return 20;                       // never fired
    if (select_land_clip(input, true).kind != LandClip::attack_idle) return 98;
    input.ticks_since_shot = 0;
    const auto shot = select_land_clip(input);
    if (shot.kind != LandClip::attack || shot.loop || shot.blend_seconds != 0.2F || shot.start_frame != LandStartFrame::zero) return 21;
    input.active = LandClip::attack; input.ticks_since_shot = 3;
    if (select_land_clip(input).kind != LandClip::attack) return 22;                      // still playing
    if (select_land_clip(input, false).kind != LandClip::attack) return 99; // victim gone, finish the shot
    input.ticks_since_shot = 0;
    if (select_land_clip(input).blend_seconds != 0.2F) return 23;                         // a new shot into a running attack clip
    input.attack_finished = true;
    if (select_land_clip(input).blend_seconds != 0.1F) return 113;                        // a new shot from a finished one
    input.blending = true;
    if (select_land_clip(input).blend_seconds != 0.2F) return 114;                        // the pose has not settled yet
    input.blending = input.attack_finished = false;
    input.barrage = true;
    if (!select_land_clip(input).loop || select_land_clip(input).start_frame != LandStartFrame::carried) return 111;
    input.ticks_since_shot = 10; input.attack_finished = true;
    if (select_land_clip(input).kind != LandClip::attack || !select_land_clip(input).loop) return 112;
    input.barrage = false;
    const auto stance = select_land_clip(input);
    if (select_land_clip(input, false).kind != LandClip::idle) return 100;
    if (stance.kind != LandClip::attack_idle || !stance.loop || stance.blend_seconds != 0.1F) return 24;
    input.active = LandClip::attack_idle; input.attack_finished = false; input.ticks_since_shot = land_attack_hold_ticks;
    const auto held = select_land_clip(input);
    if (held.kind != LandClip::attack_idle || held.blend_seconds != 0.4F) return 25;
    input.ticks_since_shot = land_attack_hold_ticks + 1;
    const auto released = select_land_clip(input);
    if (select_land_clip(input, true).kind != LandClip::attack_idle) return 101;
    if (released.kind != LandClip::idle || released.blend_seconds != 0.4F) return 26;      // stance over
    // A model without ATTACKIDLE (a walker): ATTACK, then idle once it has ended.
    input = {}; input.motion = LandMotion::stopped; input.has_attack = true; input.attack_blend = 0.2F; input.ticks_since_shot = 0;
    if (select_land_clip(input).kind != LandClip::attack) return 27;
    input.active = LandClip::attack; input.ticks_since_shot = 20; input.attack_finished = true;
    if (select_land_clip(input).kind != LandClip::idle) return 28;
    // UA-15: a type whose shots play as a layer has no attack of its own here, so a shot leaves its opening stride alone.
    input = {}; input.motion = LandMotion::stopped; input.walk_transition = input.aligning_start = true; input.ticks_since_shot = 0;
    if (select_land_clip(input).kind != LandClip::start) return 115;
    input.has_attack = true; input.attack_blend = 0.2F;
    if (select_land_clip(input).kind != LandClip::attack) return 116;
    // A model with no attack clip, or a member that is moving, keeps its locomotion choice.
    input = {}; input.motion = LandMotion::stopped; input.ticks_since_shot = 0;
    if (select_land_clip(input).kind != LandClip::idle) return 29;
    input = {}; input.motion = LandMotion::moving; input.maximum_speed = input.speed = 1; input.move_speed = 1;
    input.has_attack = input.has_attack_idle = true; input.ticks_since_shot = 0;
    if (select_land_clip(input).kind != LandClip::move) return 30;
    return 0;
}
