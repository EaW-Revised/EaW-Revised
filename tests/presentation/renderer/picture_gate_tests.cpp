#include "picture_gate.hpp"
#include "picture_marks.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>

namespace {

using namespace eawr::presentation::godot_backend;
using Note = PictureGates::Note;

int failures = 0;

void expect(const bool ok, const char* what) {
    if (ok) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

constexpr std::uint64_t frame_ms = 16;

void a_pass_is_reported_missing_and_back_once() {
    PictureGates gates;
    std::uint64_t now = 1'000;
    expect(gates.observe(1, true, now).note == Note::none, "a frame with the pass says nothing");
    auto step = gates.observe(1, false, now += frame_ms);
    expect(step.note == Note::lost && step.missing_ms == 0, "the first frame without it is reported");
    for (std::uint64_t frame = 1; frame <= 5; ++frame) {
        step = gates.observe(1, false, now += frame_ms);
        expect(step.note == Note::none && step.missing_ms == frame * frame_ms, "the following ones only count");
    }
    step = gates.observe(1, true, now += frame_ms);
    expect(step.note == Note::back && step.skipped == 6 && step.missing_ms == 0, "the first frame with it again is reported");
    expect(gates.observe(1, true, now += frame_ms).note == Note::none, "and then nothing more");
}

void a_flickering_picture_does_not_fill_the_log() {
    PictureGates gates;
    std::uint64_t lost = 0;
    std::uint64_t back = 0;
    std::uint64_t frame = 0;
    for (std::uint64_t now = 1'000; now < 1'000 + 2 * PictureGates::quiet_ms; now += frame_ms, ++frame) {
        const auto step = gates.observe(1, frame % 2 == 1, now);
        lost += step.note == Note::lost ? 1U : 0U;
        back += step.note == Note::back ? 1U : 0U;
    }
    expect(lost == 2 && back == 2, "a picture that comes and goes is reported once per quiet time");
}

void a_long_loss_soon_after_a_short_one_is_reported() {
    PictureGates gates;
    std::uint64_t now = 1'000;
    static_cast<void>(gates.observe(1, false, now));
    static_cast<void>(gates.observe(1, true, now += frame_ms));
    std::uint64_t lost = 0;
    for (const std::uint64_t end = now + 3 * PictureGates::quiet_ms; now < end;) {
        lost += gates.observe(1, false, now += frame_ms).note == Note::lost ? 1U : 0U;
    }
    expect(lost == 1, "one line once the quiet time is over");
}

void each_picture_is_judged_for_itself() {
    PictureGates gates;
    expect(gates.observe(1, false, 1'000).note == Note::lost, "the first picture is lost");
    expect(gates.observe(2, true, 1'000).note == Note::none, "a second view that works does not report the first as back");
    expect(gates.observe(2, false, 1'016).note == Note::lost, "its own loss is reported");
    expect(gates.observe(1, true, 1'016).note == Note::back && gates.observe(2, false, 1'032).note == Note::none,
        "and the first one's return says nothing about the second");
}

void a_dark_picture_does_not_last() {
    expect(keep_dark(0, false) && keep_dark(dark_at_most_ms - 1, false), "a refused frame is dark");
    expect(!keep_dark(dark_at_most_ms, false), "after five seconds the bright scene is shown");
    expect(!keep_dark(0, true), "and at once when the shader will never compile");
}

void a_picture_not_drawn_meanwhile_starts_anew() {
    PictureGates gates;
    static_cast<void>(gates.observe(1, false, 1'000));
    expect(gates.observe(1, false, 1'000 + PictureGates::drawn_gap_ms).missing_ms == PictureGates::drawn_gap_ms,
        "frames in a row count as one loss");
    expect(gates.observe(1, false, 60'000).missing_ms == 0, "a loss after a battle in between is a new one");
}

void the_marks_know_their_picture() {
    PictureMarks marks;
    marks.set(7, false);
    expect(!marks.any() && !marks.contains(7), "nothing is marked at first");
    marks.set(7, true);
    marks.set(7, true);
    marks.set(8, true);
    expect(marks.any() && marks.contains(7) && marks.contains(8) && !marks.contains(9), "each picture has its own mark");
    marks.set(7, false);
    expect(marks.any() && !marks.contains(7) && marks.contains(8), "one is good again, the other is not");
    marks.clear();
    expect(!marks.any() && !marks.contains(8), "and then none is marked");
}

void a_refused_program_is_tried_again() {
    BuildGate gate;
    expect(gate.may_try(1'000), "the first frame builds");
    gate.refused(1'000);
    expect(!gate.may_try(1'000 + BuildGate::pause_ms - 1), "after a refusal it waits a moment");
    expect(gate.may_try(1'000 + BuildGate::pause_ms) && !gate.hopeless(), "then it tries again");
    gate.not_compiled();
    expect(!gate.may_try(1'000'000) && gate.hopeless(), "a shader that does not compile is not tried again");
}

void the_decode_takes_the_best_path_it_has() {
    expect(decode_path(true, true, true, true) == DecodePath::samples, "with samples and their program: the samples");
    expect(decode_path(true, true, false, true) == DecodePath::resolved, "without samples: the resolve");
    expect(decode_path(true, true, true, false) == DecodePath::resolved, "without their program: the resolve");
    expect(decode_path(true, false, true, true) == DecodePath::samples, "the samples do not need the other program");
    expect(decode_path(true, false, false, true) == DecodePath::none, "no program fits: no decode");
    expect(decode_path(false, true, true, true) == DecodePath::none, "no colour buffer: no decode");
}

void bloom_follows_a_decode_of_this_frame() {
    DecodedPicture decoded;
    expect(!decoded.take(0) && !decoded.take(5), "nothing is decoded at first");
    decoded.begin();
    decoded.done(5);
    expect(decoded.take(5), "bloom may use the picture just decoded");
    expect(!decoded.take(5), "but only once");
    decoded.begin();
    decoded.done(5);
    expect(!decoded.take(6), "not for another picture");
    decoded.begin();
    decoded.done(5);
    decoded.begin(); // the next frame, whose decode does not run
    expect(!decoded.take(5), "nor from an earlier frame");
}

// Two pictures as a driver that may refuse either of them.
struct Pair final {
    std::array<bool, 2> made{};
    std::array<bool, 2> refuse{};
    std::array<int, 2> asked{};
    int drops{};

    bool ensure(PictureSets& sets, const std::int32_t size, const std::uint64_t now) {
        return sets.ensure(1, size, size, made.size(), now, [&](const std::size_t index) { return made[index]; },
            [&] { made = {}; ++drops; },
            [&](const std::size_t index) { ++asked[index]; made[index] = !refuse[index]; });
    }
};

void a_half_made_set_is_dropped_and_made_again() {
    for (std::size_t refused = 0; refused < 2; ++refused) {
        PictureSets sets;
        Pair pair;
        pair.refuse[refused] = true;
        expect(!pair.ensure(sets, 100, 1'000), "one picture is refused: no set");
        expect(!pair.made[0] && !pair.made[1], "the other one is not kept");
        expect(pair.asked[1] == (refused == 0 ? 0 : 1), "after a refusal the rest is not asked for");
        for (std::uint64_t now = 1'000; now < 1'000 + PictureSets::pause_ms; now += frame_ms) {
            expect(!pair.ensure(sets, 100, now), "it waits a moment");
        }
        expect(pair.asked[0] == 1, "and does not ask on every frame");
        pair.refuse = {};
        expect(pair.ensure(sets, 100, 1'000 + PictureSets::pause_ms), "the same size works once the driver allows it");
        expect(pair.made[0] && pair.made[1], "both pictures are there");
        const auto asked = pair.asked;
        expect(pair.ensure(sets, 100, 9'000) && pair.asked == asked, "a whole set is kept");
    }
}

void another_size_is_asked_for_at_once() {
    PictureSets sets;
    Pair pair;
    pair.refuse = {true, true};
    expect(!pair.ensure(sets, 100, 1'000), "refused");
    pair.refuse = {};
    expect(pair.ensure(sets, 90, 1'001), "a new size does not wait for the pause of the old one");
}

void a_set_that_no_longer_fits_is_replaced_whole() {
    PictureSets sets;
    Pair pair;
    expect(pair.ensure(sets, 100, 1'000), "made");
    pair.made[1] = false; // the wrong size now
    expect(pair.ensure(sets, 90, 1'016) && pair.asked[0] == 2 && pair.asked[1] == 2, "both are made anew");
}

} // namespace

int main() {
    a_pass_is_reported_missing_and_back_once();
    a_flickering_picture_does_not_fill_the_log();
    a_long_loss_soon_after_a_short_one_is_reported();
    each_picture_is_judged_for_itself();
    a_dark_picture_does_not_last();
    a_picture_not_drawn_meanwhile_starts_anew();
    the_marks_know_their_picture();
    a_refused_program_is_tried_again();
    the_decode_takes_the_best_path_it_has();
    bloom_follows_a_decode_of_this_frame();
    a_half_made_set_is_dropped_and_made_again();
    another_size_is_asked_for_at_once();
    a_set_that_no_longer_fits_is_replaced_whole();
    if (failures == 0) std::cout << "picture gate: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
