#include "picture_retry.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

namespace {

using eawr::presentation::godot_backend::PictureRetry;
using eawr::presentation::godot_backend::seen;
using Step = PictureRetry::Step;

int failures = 0;

void expect(const bool ok, const char* what) {
    if (ok) return;
    std::cerr << "FAILED: " << what << '\n';
    ++failures;
}

constexpr PictureRetry::Size window{1280, 720};
constexpr std::uint64_t frame_ms = 10;

struct Event final {
    Step step;
    std::uint64_t at_ms;
};

// Runs frames up to `end_ms` and keeps every step but none.
template <typename Missing>
std::vector<Event> run(PictureRetry& retry, std::uint64_t& now, const std::uint64_t end_ms, const Missing& missing,
                       const PictureRetry::Size size = window) {
    std::vector<Event> events;
    for (; now < end_ms; now += frame_ms) {
        const Step step = retry.observe(size, true, missing(now), now);
        if (step != Step::none) events.push_back({step, now});
    }
    return events;
}

void a_picture_that_exists_is_only_looked_at_once() {
    PictureRetry retry;
    std::uint64_t now = 0;
    const auto events = run(retry, now, 60'000, [](std::uint64_t) { return false; });
    expect(events.size() == 1 && events[0].step == Step::check && events[0].at_ms == PictureRetry::check_ms,
        "one look after a moment and nothing else");
}

void a_missing_picture_is_asked_for_after_the_quiet_time() {
    PictureRetry retry;
    std::uint64_t now = 0;
    const auto events = run(retry, now, 3'000, [](const std::uint64_t at) { return at < 700; });
    expect(events.size() == 3 && events[1].step == Step::ask && events[2].step == Step::back, "looked, asked, back");
    expect(events[1].at_ms >= PictureRetry::quiet_ms && events[1].at_ms <= PictureRetry::quiet_ms + 2 * frame_ms,
        "asked after half a second");
    expect(events[2].at_ms >= events[1].at_ms + PictureRetry::verdict_ms, "judged after the view was drawn again");
    expect(retry.requests() == 1, "one request was enough");
}

void it_stops_after_the_last_pause() {
    PictureRetry retry;
    std::uint64_t now = 0;
    const auto events = run(retry, now, 120'000, [](std::uint64_t) { return true; });
    std::vector<std::uint64_t> asked;
    std::uint64_t gave_up = 0;
    for (const Event& event : events) {
        if (event.step == Step::ask) asked.push_back(event.at_ms);
        if (event.step == Step::gave_up) ++gave_up;
        expect(event.step != Step::back, "a missing picture is never reported as back");
    }
    expect(asked.size() == PictureRetry::pauses_ms.size(), "a few requests");
    for (std::size_t index = 1; index < asked.size(); ++index) {
        expect(asked[index] - asked[index - 1] == PictureRetry::pauses_ms[index - 1], "with growing pauses");
    }
    expect(gave_up == 1 && events.back().step == Step::gave_up, "then one word and silence");

    const auto resized = run(retry, now, now + 1'000, [](std::uint64_t) { return true; }, {1000, 700});
    expect(resized.size() == 2 && resized[1].step == Step::ask, "a new size starts over");
}

void no_request_while_the_size_changes() {
    PictureRetry retry;
    std::uint64_t now = 0;
    for (std::uint32_t step = 0; step < 300; ++step, now += frame_ms) {
        expect(retry.observe({1280 - step, 720}, true, true, now) == Step::none, "a drag asks for nothing");
    }
    for (std::uint32_t step = 0; step < 300; ++step, now += frame_ms) {
        expect(retry.observe({0, 0}, true, true, now) == Step::none, "nor does a minimised window");
    }
}

void a_picture_that_keeps_getting_lost_does_not_ask_for_ever() {
    PictureRetry retry;
    std::uint64_t now = 0;
    // Back for a moment after every request, then lost again.
    std::uint64_t asked = 0;
    std::uint64_t asked_at = 0;
    for (; now < 120'000; now += frame_ms) {
        const bool missing = asked == 0 || now - asked_at > 900;
        if (retry.observe(window, true, missing, now) == Step::ask) {
            ++asked;
            asked_at = now;
        }
    }
    expect(asked == PictureRetry::pauses_ms.size(), "the requests are counted until the picture stays");
}

// The galaxy behind a battle: the tries must not be used up while nobody looks, and the return starts over.
void a_hidden_view_keeps_its_tries_for_the_return() {
    PictureRetry retry;
    std::uint64_t now = 0;
    static_cast<void>(run(retry, now, 600, [](std::uint64_t) { return true; }));
    expect(retry.requests() == 1, "asked once before it is hidden");
    for (const std::uint64_t end = now + 60'000; now < end; now += frame_ms) {
        expect(retry.observe(window, false, true, now) == Step::none, "nothing is asked for a hidden view");
    }
    const std::uint64_t shown = now;
    const auto events = run(retry, now, now + 120'000, [](std::uint64_t) { return true; });
    expect(events.size() == 2 + PictureRetry::pauses_ms.size() && events[0].step == Step::check
            && events[0].at_ms == shown + PictureRetry::check_ms, "back on the screen it looks again");
    expect(events[1].step == Step::ask && events[1].at_ms == shown + PictureRetry::quiet_ms, "and asks, at the same size as before");
    expect(events.back().step == Step::gave_up, "with all its tries");
}

// A galaxy layer in a minimised window: its owner stays visible and its size stays the same.
void a_layer_of_a_minimised_window_keeps_its_tries() {
    expect(seen(false, true, true) && !seen(true, true, true) && !seen(false, false, true) && !seen(false, true, false),
        "a view is seen in an open window, with a visible owner, while it is drawn");
    PictureRetry layer;
    std::uint64_t now = 0;
    for (; now < 60'000; now += frame_ms) {
        expect(layer.observe(window, seen(true, true, true), true, now) == Step::none, "nothing is asked while minimised");
    }
    const std::uint64_t opened = now;
    const auto events = run(layer, now, now + 120'000, [](std::uint64_t) { return true; });
    expect(events.size() == 2 + PictureRetry::pauses_ms.size() && events[1].step == Step::ask
            && events[1].at_ms == opened + PictureRetry::quiet_ms, "the open window asks at once, with all its tries");
}

void a_minimised_window_starts_over() {
    PictureRetry retry;
    std::uint64_t now = 0;
    static_cast<void>(run(retry, now, 60'000, [](std::uint64_t) { return true; })); // gave up at this size
    for (const std::uint64_t end = now + 1'000; now < end; now += frame_ms) {
        expect(retry.observe({0, 0}, true, true, now) == Step::none, "a zero size asks for nothing");
    }
    const auto events = run(retry, now, now + 1'000, [](std::uint64_t) { return true; });
    expect(events.size() == 2 && events[0].step == Step::check && events[1].step == Step::ask,
        "the same size after it is looked at and asked for anew");
}

} // namespace

int main() {
    a_picture_that_exists_is_only_looked_at_once();
    a_missing_picture_is_asked_for_after_the_quiet_time();
    it_stops_after_the_last_pause();
    no_request_while_the_size_changes();
    a_picture_that_keeps_getting_lost_does_not_ask_for_ever();
    a_hidden_view_keeps_its_tries_for_the_return();
    a_layer_of_a_minimised_window_keeps_its_tries();
    a_minimised_window_starts_over();
    if (failures == 0) std::cout << "picture retry: all checks passed\n";
    return failures == 0 ? 0 : 1;
}
