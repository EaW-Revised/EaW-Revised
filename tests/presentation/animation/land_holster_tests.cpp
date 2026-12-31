#include "eawr/presentation/animation/land_holster.hpp"

#include <cmath>
#include <cstdint>
#include <optional>

using namespace eawr::presentation::animation;

namespace {
constexpr std::uint32_t fps = 30;

bool near(const std::optional<HolsterVector>& value, const HolsterVector& expected) {
    if (!value) return false;
    for (std::size_t axis = 0; axis < expected.size(); ++axis)
        if (std::abs((*value)[axis] - expected[axis]) > 1e-4F) return false;
    return true;
}

HolsterType saber() {
    HolsterType type;
    type.holster = true;
    type.bone = "b_saber";
    type.holstered = {0.0F, -5.835F, 0.0F};
    type.drawn = {0.0F, 0.0F, 0.0F};
    type.transition_seconds = 0.17F;
    type.minimum_drawn_seconds = 15.0F;
    type.disable_engine_loops = true;
    return type;
}

// Services every tick in [first, last] with the same inputs and returns the last cue seen.
std::optional<HolsterCue> run(HolsterState& state, const HolsterType& type, const std::uint64_t first,
                              const std::uint64_t last, const HolsterInputs& inputs, int* cues = nullptr) {
    std::optional<HolsterCue> seen;
    for (std::uint64_t tick = first; tick <= last; ++tick) {
        if (const auto cue = state.service(tick, type, fps, inputs)) {
            seen = cue;
            if (cues) ++*cues;
        }
    }
    return seen;
}
} // namespace

int main() {
    {
        // WLAN-20: the value splits on spaces and commas; a short value keeps the earlier components.
        if (!near(holster_translation("0.0, -5.835, 0.0", {9, 9, 9}), {0.0F, -5.835F, 0.0F})) return 1;
        if (!near(holster_translation(" 1\t2\n3 ", {}), {1, 2, 3})) return 2;
        if (!near(holster_translation("1 2", {7, 8, 9}), {1, 2, 9})) return 3;
        if (!near(holster_translation("abc,3,,4", {7, 8, 9}), {0, 3, 4})) return 4;
        if (!near(holster_translation("", {7, 8, 9}), {7, 8, 9})) return 5;
        if (!near(holster_translation("1,2,3,4", {}), {1, 2, 3})) return 6;
        // The original's defaults.
        const HolsterType defaults;
        if (defaults.holster || std::abs(defaults.transition_seconds - 1.0F / 6.0F) > 1e-7F
            || defaults.minimum_drawn_seconds != 5.0F || defaults.disable_engine_loops) return 7;
    }
    {
        // WLAN-21
        if (holster_frames(0.17F, fps) != 5 || holster_frames(0.2F, fps) != 6 || holster_frames(15.0F, fps) != 450) return 10;
        if (holster_frames(1.0F / 6.0F, fps) != 5 || holster_frames(0.5F, fps) != 15 || holster_frames(0.0F, fps) != 0) return 11;
        if (holster_frames(0.05F, fps) != 2 || holster_frames(-0.05F, fps) != -2 || holster_frames(0.049F, fps) != 1) return 12;
    }
    const auto type = saber();
    const HolsterInputs idle{};
    const HolsterInputs attacking{true, false, false, false};
    {
        // WLAN-20: set up holstered; the bone takes the holstered translation and the engine loops are blocked.
        const HolsterState state(type, true);
        if (state.phase() != HolsterPhase::holstered || state.drawn() || !state.engine_loops_blocked()) return 20;
        if (!near(state.translation(), type.holstered)) return 21;
        // Without the bone nothing is overridden and no loop is blocked; nothing ever changes.
        HolsterState missing(type, false);
        if (missing.translation() || missing.engine_loops_blocked()) return 22;
        int cues = 0;
        run(missing, type, 0, 1000, attacking, &cues);
        run(missing, type, 1001, 2000, idle, &cues);
        if (cues != 0 || missing.drawn() || missing.engine_loops_blocked()) return 23;
    }
    {
        // WLAN-22, 23, 24, 25: a fight from tick 7 draws at the next decision frame, 15.
        HolsterState state(type, true);
        if (run(state, type, 1, 14, attacking)) return 30;
        const auto cue = state.service(15, type, fps, attacking);
        if (!cue || *cue != HolsterCue{15, HolsterCue::Kind::draw, false}) return 31;
        if (state.phase() != HolsterPhase::drawing || !near(state.translation(), type.holstered)) return 32;
        // The bone moves a fifth of the way on each of the next five frames.
        state.service(16, type, fps, attacking);
        if (!near(state.translation(), {0.0F, -5.835F * 0.8F, 0.0F})) return 33;
        state.service(17, type, fps, attacking);
        state.service(18, type, fps, attacking);
        state.service(19, type, fps, attacking);
        if (state.phase() != HolsterPhase::drawing || !state.engine_loops_blocked()) return 34;
        state.service(20, type, fps, attacking);
        if (state.phase() != HolsterPhase::drawn || !near(state.translation(), type.drawn)) return 35;
        // WLAN-25: the end of the draw lets the engine loops play.
        if (state.engine_loops_blocked()) return 36;
        // The fight ends after tick 30: the weapon stays out until 30 + 450 frames.
        run(state, type, 21, 30, attacking);
        if (run(state, type, 31, 479, idle) || !state.drawn()) return 37;
        const auto away = state.service(480, type, fps, idle);
        if (!away || *away != HolsterCue{480, HolsterCue::Kind::holster, true}) return 38;
        if (state.phase() != HolsterPhase::holstering || !state.engine_loops_blocked()) return 39;
        run(state, type, 481, 485, idle);
        if (state.phase() != HolsterPhase::holstered || !near(state.translation(), type.holstered)) return 40;
    }
    {
        // WLAN-22: fighting again inside the minimum drawn time restarts it from that decision frame.
        HolsterState state(type, true);
        run(state, type, 0, 15, attacking);
        run(state, type, 16, 299, idle);
        run(state, type, 300, 300, {false, false, true, false});
        int cues = 0;
        run(state, type, 301, 749, idle, &cues);
        if (cues != 0 || !state.drawn()) return 50;
        const auto away = state.service(750, type, fps, idle);
        if (!away || away->kind != HolsterCue::Kind::holster) return 51;
        // Each input alone draws.
        for (const HolsterInputs inputs : {HolsterInputs{false, true, false, false}, HolsterInputs{false, false, true, false},
                 HolsterInputs{false, false, false, true}}) {
            HolsterState other(type, true);
            const auto drawn = other.service(30, type, fps, inputs);
            if (!drawn || drawn->kind != HolsterCue::Kind::draw) return 52;
        }
    }
    {
        // A short minimum drawn time: the weapon goes away at the first decision frame after the fight.
        auto quick = type;
        quick.minimum_drawn_seconds = 0.5F;
        HolsterState state(quick, true);
        run(state, quick, 0, 30, attacking);
        const auto away = state.service(45, quick, fps, idle);
        if (!away || away->tick != 45 || away->kind != HolsterCue::Kind::holster) return 60;
    }
    {
        // WLAN-25: without Holster_Disable_Engine_Loops the setup block is never lifted and a holster stops nothing.
        auto loud = type;
        loud.disable_engine_loops = false;
        HolsterState state(loud, true);
        run(state, loud, 0, 15, attacking);
        run(state, loud, 16, 40, attacking);
        if (state.phase() != HolsterPhase::drawn || !state.engine_loops_blocked()) return 70;
        const auto away = run(state, loud, 41, 600, idle);
        if (!away || away->stop_engine_loops || !state.engine_loops_blocked()) return 71;
    }
    {
        // WLAN-24: a change that starts before the last one ended runs from the far end of the new direction.
        auto slow = type;
        slow.transition_seconds = 1.0F;
        slow.minimum_drawn_seconds = 0.0F;
        HolsterState state(slow, true);
        state.service(15, slow, fps, attacking);
        run(state, slow, 16, 29, idle);
        if (state.phase() != HolsterPhase::drawing || !near(state.translation(), {0.0F, -5.835F * 16.0F / 30.0F, 0.0F})) return 80;
        const auto away = state.service(30, slow, fps, idle);
        if (!away || away->kind != HolsterCue::Kind::holster) return 81;
        state.service(31, slow, fps, idle);
        if (!near(state.translation(), {0.0F, -5.835F / 30.0F, 0.0F})) return 82;
        // A zero transition completes on the next frame.
        auto instant = type;
        instant.transition_seconds = 0.0F;
        HolsterState snap(instant, true);
        snap.service(15, instant, fps, attacking);
        snap.service(16, instant, fps, attacking);
        if (snap.phase() != HolsterPhase::drawn || !near(snap.translation(), instant.drawn)) return 83;
    }
    {
        // WLAN-27: release wins over a draw in progress, a drawn weapon's minimum
        // time and every fighting decision while away. Catch is also silent.
        for (const auto release : {17U, 21U, 30U}) {
            HolsterState state(type, true);
            run(state, type, 1, release - 1, attacking);
            auto away = attacking;
            away.weapon_in_flight = true;
            for (auto tick = release; tick < 60; ++tick) {
                if (state.service(tick, type, fps, away) || state.phase() != HolsterPhase::holstered
                    || !near(state.translation(), type.holstered)) return 90;
            }
            if (state.service(60, type, fps, idle) || state.phase() != HolsterPhase::drawn
                || !near(state.translation(), type.drawn)) return 91;
            if (run(state, type, 61, 75, attacking) || !state.drawn()) return 92;
        }
        HolsterState resting(type, true);
        auto away = idle;
        away.weapon_in_flight = true;
        if (run(resting, type, 21, 33, away) || resting.drawn()) return 93;
        if (resting.service(34, type, fps, idle) || !near(resting.translation(), type.drawn)
            || !resting.engine_loops_blocked()) return 94;
    }
    return 0;
}
