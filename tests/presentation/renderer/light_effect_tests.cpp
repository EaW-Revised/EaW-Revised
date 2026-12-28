// Light effect contracts (WSD-02, WSD-08, ABG-02): the self-destruct pulse, its cancel flash and the start on a
// free object only, from frame counts only.

#include "../../support/check.hpp"
#include "eawr/presentation/effects/light_effect.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <optional>
#include <string_view>

namespace {

namespace le = eawr::presentation::light_effect;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAILED: ");
}
bool near(const float a, const float b) { return std::fabs(a - b) < 1e-4F; }

constexpr std::array<float, 3> base{1.0F, 1.0F, 1.0F};

void test_pulse() {
    // 105-frame countdown: one linear pulse over 210 frames, peak (3, 0, 0) at frame 105.
    const auto state = le::self_destruct_pulse(1000.0, 0U, 105U);
    expect(state.kind == le::Kind::linear_pulse && state.duration_frames == 210.0 && state.pulses == 1U, "pulse shape");
    auto at = [&](const double frame) { return le::apply(state, frame, base); };
    expect(at(999.0) == std::nullopt, "not before the start");
    expect(at(1000.0) && near((*at(1000.0))[0], 1.0F) && near((*at(1000.0))[1], 1.0F), "starts at the base light");
    expect(at(1052.5) && near((*at(1052.5))[0], 2.0F) && near((*at(1052.5))[1], 0.5F) && near((*at(1052.5))[2], 0.5F),
           "a quarter in: half way to red");
    expect(at(1105.0) && near((*at(1105.0))[0], 3.0F) && near((*at(1105.0))[1], 0.0F), "peak at the expiry frame");
    expect(at(1157.5) && near((*at(1157.5))[0], 2.0F), "falls back symmetrically");
    expect(at(1210.0) == std::nullopt, "ends after twice the expiration");
}

void test_late_sight() {
    // First seen 30 frames into the countdown: the pulse is placed as if it started at the activation.
    const auto state = le::self_destruct_pulse(1030.0, 30U, 105U);
    expect(state.start_frame == 1000.0, "start frame back-dated by the elapsed frames");
}

void test_cancel_flash() {
    const auto running = le::self_destruct_pulse(1000.0, 0U, 105U);
    const auto flash = le::self_destruct_cancel(running, 1040.0, 65U);
    expect(flash.kind == le::Kind::color_flash && near(flash.color[0], 3.0F) && flash.duration_frames == 65.0, "flash shape");
    const auto start = le::apply(flash, 1040.0, base);
    expect(start && near((*start)[0], 3.0F) && near((*start)[1], 0.0F), "the flash starts at its full colour");
    const auto middle = le::apply(flash, 1072.5, base);
    expect(middle && near((*middle)[0], 2.0F) && near((*middle)[1], 0.5F), "returns linearly to the base light");
    expect(le::apply(flash, 1105.0, base) == std::nullopt, "ends after the remaining share");
    expect(le::apply(le::self_destruct_cancel(running, 1040.0, 0U), 1040.0, base) == std::nullopt, "a zero share never runs");
}

void test_two_way_pulse() {
    for (const auto pulses : {1U, 3U, 65535U}) {
        const le::State state{le::Kind::two_way_pulse, {4.0F, 0.0F, 0.0F}, 100.0, 60.0, pulses,
            {0.0F, 0.0F, 4.0F}};
        const double period = 60.0 / static_cast<double>(pulses);
        const auto at = [&](const double phase) { return le::apply(state, 100.0 + period * phase, base); };
        const auto first = at(0.25), middle = at(0.5), second = at(0.75);
        expect(first && near((*first)[0], 4.0F) && near((*first)[2], 0.0F), "ABG-13: first quarter reaches color one");
        expect(middle && near((*middle)[0], 1.0F) && near((*middle)[2], 1.0F), "ABG-13: half period returns to base");
        expect(second && near((*second)[0], 0.0F) && near((*second)[2], 4.0F), "ABG-13: third quarter reaches color two");
        if (pulses > 1U) {
            const auto repeated = at(1.25);
            expect(repeated && near((*repeated)[0], 4.0F), "ABG-13: authored count repeats equal periods");
        }
        expect(le::apply(state, 99.0, base) == std::nullopt && le::apply(state, 160.0, base) == std::nullopt,
            "ABG-13: finite pulse respects start and duration");
    }
}

void test_occupied_light() {
    // ABG-02: a second request during a running light is dropped; the light plays on from its own start.
    const le::State first{le::Kind::linear_pulse, {4.0F, 0.0F, 0.0F}, 100.0, 60.0, 1U};
    const le::State second{le::Kind::color_flash, {0.0F, 4.0F, 0.0F}, 130.0, 60.0, 1U};
    le::State light;
    expect(!le::active(light, 100.0), "ABG-02: an object without a light is free");
    le::start_if_free(light, first);
    expect(light == first, "ABG-02: a light starts on a free object");
    le::start_if_free(light, second);
    expect(light == first, "ABG-02: a running light is neither restarted nor replaced");
    auto same_frame = second;
    same_frame.start_frame = 100.0;
    le::start_if_free(light, same_frame);
    expect(light == first, "ABG-02: the first of two requests in one frame wins");
    auto last_frame = second;
    last_frame.start_frame = 159.0;
    le::start_if_free(light, last_frame);
    expect(light == first, "ABG-02: the light holds its object through its last frame");
    auto after = second;
    after.start_frame = 160.0;
    le::start_if_free(light, after);
    expect(light == after, "ABG-02: an ended light counts as free");
    // A light without a duration never runs, so it holds nothing.
    le::State empty{le::Kind::color_flash, {4.0F, 0.0F, 0.0F}, 200.0, 0.0, 1U};
    auto next = second;
    next.start_frame = 200.0;
    le::start_if_free(empty, next);
    expect(empty == next, "ABG-02: a zero-duration light does not occupy its object");
}

} // namespace

int main() {
    test_pulse();
    test_late_sight();
    test_cancel_flash();
    test_two_way_pulse();
    test_occupied_light();
    return failures == 0 ? 0 : 1;
}
