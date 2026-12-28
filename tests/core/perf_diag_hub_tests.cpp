// Contracts of the diagnostics hub (#8058 P4): one consumer for the SimFeed rings and the frame side, the verdict wiring,
// the hitch and pattern rows, the second reader next to the telemetry writer and the lifetime policy. Synthetic series only: every time is injected,
// no wall clock, no engine, no session.

#include "eawr/core/perf_diag/hub.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>

namespace {

int failures = 0;
void check(const bool ok, const char* const what) {
    if (!ok) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

using namespace eawr::core::perf_diag;

constexpr std::uint64_t tick_us = 33'333;

struct Tick final {
    float ms{4.0F};
    float cpu{0.5F};
    float lock{0.0F};
    float phase_ms{3.0F};
    const char* phase{"step"};
};

// Pushes one tick with a single phase at `wall_us`.
void push_tick(SimFeed& feed, const std::uint64_t tick, const std::uint64_t wall_us, const Tick& t, const float interval = 33.3F) {
    const PhaseId id = feed.intern(t.phase);
    feed.push_phase(tick, id, t.phase_ms);
    TickRecord record;
    record.tick = tick;
    record.wall_us = wall_us;
    record.total_ms = t.ms;
    record.session_lock_ms = t.lock;
    record.cpu_ratio = t.cpu;
    record.interval_ms = interval;
    record.phase_count = 1;
    feed.push_tick(record);
}

void push_frame(DiagHub& hub, const std::uint64_t frame, const std::uint64_t wall_us, const float ms, const float gpu, const float cpu) {
    HubFrame f;
    f.frame = frame;
    f.wall_us = wall_us;
    f.frame_ms = ms;
    f.main_ms = 2.0F;
    f.render_cpu_ms = cpu;
    f.gpu_ms = gpu;
    hub.push_frame(f);
}

void off_costs_nothing() {
    DiagHub hub;
    SimFeed feed;
    const int token = hub.attach_sim(feed, "tactical");
    check(token > 0, "attach returns a token");
    check(!hub.active(), "no consumer: inactive");
    check(!feed.enabled() && !feed.allocated(), "no consumer: the feed stays off and holds no rings");
    hub.push_frame(HubFrame{});
    hub.pump(1'000'000);
    check(hub.view().verdict_line == "idle" && !hub.view().has_source, "no consumer: the view stays idle");
    hub.detach_sim(token);
}

void consumers_switch_the_feeds() {
    DiagHub hub;
    SimFeed feed;
    bool frame_side = false;
    hub.set_on_active([](void* context, const bool on) { *static_cast<bool*>(context) = on; }, &frame_side);
    const int token = hub.attach_sim(feed, "tactical");
    hub.request(Consumer::overlay, true);
    check(hub.active() && feed.enabled() && frame_side, "overlay on: feed and frame side on");
    hub.request(Consumer::report, true);
    hub.request(Consumer::overlay, false);
    check(hub.active() && feed.enabled() && frame_side, "report still wants it");
    hub.request(Consumer::report, false);
    check(!hub.active() && !feed.enabled() && !frame_side, "last consumer leaves: everything off");
    hub.request(Consumer::overlay, true);
    hub.detach_sim(token);
    check(!feed.enabled(), "detach switches the feed off");
}

void sim_bound_verdict() {
    DiagHub hub;
    SimFeed feed;
    const int token = hub.attach_sim(feed, "tactical");
    hub.request(Consumer::overlay, true);
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t tick = 1; tick <= 200; ++tick) {
        wall += 50'000; // 20 ticks per second against 30 asked: not delivered
        Tick t;
        t.ms = 45.0F;
        t.cpu = 0.95F;
        t.phase_ms = 40.0F;
        t.phase = "command-source";
        push_tick(feed, tick, wall, t);
    }
    hub.pump(wall + 1000);
    const HubView& view = hub.view();
    check(view.has_source && view.source == "tactical", "view names the source");
    check(view.verdict.kind == VerdictKind::sim_bound, "slow, busy sim thread: sim-bound");
    check(view.verdict_line.find("sim-bound: command-source") == 0, "verdict names the phase");
    check(view.stats.delivered_ratio < 0.8F, "delivered ratio measured from the ticks");
    hub.detach_sim(token);
}

void render_bound_verdict() {
    DiagHub hub;
    SimFeed feed;
    hub.request(Consumer::overlay, true);
    hub.attach_sim(feed, "tactical");
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t tick = 1; tick <= 150; ++tick) {
        wall += tick_us;
        push_tick(feed, tick, wall, Tick{});
        push_frame(hub, tick, wall, 30.0F, 28.0F, 3.0F);
    }
    hub.pump(wall + 1000);
    check(hub.view().has_frame_data, "frames reached the view");
    check(hub.view().verdict.kind == VerdictKind::render_bound, "slow frames, GPU dominant: render-bound");
    check(hub.view().verdict_line.find("render-bound: GPU") == 0, "verdict names the GPU");
}

void hitches_and_pattern() {
    DiagHub hub;
    SimFeed feed;
    hub.request(Consumer::overlay, true);
    hub.attach_sim(feed, "tactical");
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t tick = 1; tick <= 600; ++tick) {
        wall += tick_us;
        Tick t;
        if (tick % 30 == 0) {
            t.ms = 40.0F;
            t.phase = "autosave-work";
            t.phase_ms = 36.0F;
            feed.mark(MarkerKind::autosave, tick);
        }
        push_tick(feed, tick, wall, t);
        if (tick % 50 == 0) hub.pump(wall);
    }
    hub.pump(wall + 1000);
    const HubView& view = hub.view();
    check(view.tick_hitches >= 15, "the spikes are counted as hitches");
    check(!view.hitches.empty() && view.hitches.size() <= DiagHub::hitch_rows, "the rows show the last few");
    check(!view.hitches.empty() && view.hitches[0].phase == "autosave-work", "hitch names its dominant phase");
    check(!view.hitches.empty() && view.hitches[0].text.find("[autosave]") != std::string::npos, "hitch names its marker");
    check(view.sim_pattern.find("every 30 ticks") != std::string::npos, "pattern: every 30 ticks");
    check(view.sim_pattern.find("marker autosave") != std::string::npos, "pattern: marker named");
    check(view.sim_pattern.find("autosave-work") != std::string::npos, "pattern: phase named");
    const std::string json = hub_view_json(view);
    check(json.find("\"sim_pattern\"") != std::string::npos && json.find("every 30 ticks") != std::string::npos,
          "report carries the pattern line");
}

void frame_pattern_counts_frames() {
    DiagHub hub;
    SimFeed feed;
    hub.request(Consumer::overlay, true);
    hub.attach_sim(feed, "tactical");
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t frame = 1; frame <= 600; ++frame) {
        wall += 16'667;
        push_frame(hub, frame, wall, frame % 40 == 0 ? 45.0F : 16.7F, frame % 40 == 0 ? 40.0F : 8.0F, 3.0F);
        if (frame % 50 == 0) hub.pump(wall);
    }
    hub.pump(wall + 1000);
    check(hub.view().frame_hitches >= 10, "frame hitches counted");
    check(hub.view().frame_pattern.find("every 40 frames") != std::string::npos, "frame pattern is in frames");
    check(hub.view().frame_pattern.find("gpu") != std::string::npos, "frame pattern names the frame part");
}

void writer_and_hub_read_independently() {
    // The telemetry writer (P6) owns the primary rings, the hub the observer rings: each sees every record once, and one
    // leaving never switches the other off.
    DiagHub hub;
    SimFeed feed;
    feed.set_enabled(true); // the writer attached
    hub.request(Consumer::overlay, true);
    const int token = hub.attach_sim(feed, "galactic");
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t tick = 1; tick <= 20; ++tick) {
        wall += tick_us;
        push_tick(feed, tick, wall, Tick{});
        feed.mark(MarkerKind::galactic_day, tick);
    }
    hub.pump(wall + 1000);
    check(hub.view().ticks_seen == 20, "the overlay saw every tick");
    std::size_t ticks = 0, phases = 0, markers = 0;
    TickRecord tick_record;
    PhaseRecord phase_record;
    Marker marker{};
    while (feed.pop_tick(tick_record)) ++ticks;
    while (feed.pop_phase(phase_record)) ++phases;
    while (feed.pop_marker(marker)) ++markers;
    check(ticks == 20 && phases == 20 && markers == 20, "the writer's rings still hold every record");
    hub.detach_sim(token);
    check(feed.enabled() && !feed.observer_enabled(), "the hub leaving leaves the writer on");
    feed.set_enabled(false);
    check(!feed.enabled(), "all readers gone: the feed is off");
    // The writer leaving never switches the hub off.
    const int again = hub.attach_sim(feed, "galactic");
    feed.set_enabled(true);
    feed.set_enabled(false);
    check(feed.enabled() && feed.observer_enabled(), "the writer leaving leaves the hub on");
    hub.detach_sim(again);
}

void async_lane_wait_is_not_starvation() {
    // The galactic sim thread idles while the AI lane computes: the fine phase "ai_lane_wait" turns that into its own
    // sim-bound rule instead of "starved of CPU (own threads)".
    DiagHub hub;
    SimFeed feed;
    hub.request(Consumer::overlay, true);
    const int token = hub.attach_sim(feed, "galactic");
    check(feed.fine(), "a galactic source gets the fine phases while the hub reads");
    SimFeed tactical;
    const int other = hub.attach_sim(tactical, "tactical");
    check(!tactical.fine(), "a tactical source stays coarse");
    hub.detach_sim(other);
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t tick = 1; tick <= 200; ++tick) {
        wall += 50'000; // 20 ticks per second against 30 asked
        feed.push_phase(tick, feed.intern("session-step"), 12.0);
        feed.push_phase(tick, feed.intern("ai_lane_wait"), 30.0);
        TickRecord record;
        record.tick = tick;
        record.wall_us = wall;
        record.total_ms = 45.0F;
        record.cpu_ratio = 0.3F; // mostly waiting
        record.interval_ms = 33.3F;
        record.phase_count = 2;
        feed.push_tick(record);
    }
    hub.pump(wall + 1000);
    const HubView& view = hub.view();
    check(view.verdict.sim_rule == 11 && view.verdict.kind == VerdictKind::sim_bound, "lane wait: its own sim-bound rule");
    check(view.verdict_line.find("waiting on the AI lane 30.0 ms per tick") != std::string::npos, "verdict names the wait in ticks");
    check(view.inputs_line.find("AI lane wait 30.0 ms/tick") != std::string::npos, "inputs show the lane wait");
    hub.detach_sim(token);
    check(!feed.fine(), "detach drops the fine request");
}

// The producer side of the feed with each reader on or off: what one tick (one phase record, one tick record, no marker)
// costs the simulation thread. Printed for the PR (ns per tick record); the only hard checks are the counters: a ring
// set that no reader owns is never written.
void producer_cost_by_readers() {
    struct Case final { const char* name; bool writer; bool hub; };
    const Case cases[] = {{"off", false, false}, {"writer", true, false}, {"hub", false, true}, {"writer+hub", true, true}};
    constexpr std::uint64_t ticks = 400'000;
    for (const Case& c : cases) {
        auto feed = std::make_unique<SimFeed>();
        if (c.writer) feed->set_enabled(true);
        if (c.hub) feed->set_observer(true);
        const PhaseId id = feed->intern("step");
        TickRecord record;
        record.total_ms = 4.0F;
        record.phase_count = 1;
        const auto begin = std::chrono::steady_clock::now();
        for (std::uint64_t tick = 1; tick <= ticks; ++tick) {
            record.tick = tick;
            feed->push_phase(tick, id, 3.0);
            feed->push_tick(record);
        }
        const auto end = std::chrono::steady_clock::now();
        const double ns = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count());
        std::cout << "producer cost, readers " << c.name << ": " << ns / static_cast<double>(ticks) << " ns per tick (phase + tick record)\n";
        std::uint64_t primary = 0, observer = 0;
        TickRecord out;
        while (feed->pop_tick(out)) ++primary;
        while (feed->observer_pop_tick(out)) ++observer;
        check(c.writer ? primary > 0 : primary == 0, "primary ring written only for a writer");
        check(c.hub ? observer > 0 : observer == 0, "observer ring written only for the hub");
        check(c.writer || c.hub || (!feed->allocated() && feed->ticks_pushed() == 0), "no reader: no ring exists, nothing pushed");
    }
}

void two_owners_do_not_fight_over_the_hub() {
    // The galaxy view (owner 0) shows the overlay; the battle it started (owner 1) has none and states "off" every frame.
    DiagHub hub;
    int frame_side_changes = 0;
    hub.set_on_active([](void* context, bool) { ++*static_cast<int*>(context); }, &frame_side_changes);
    SimFeed feed;
    hub.attach_sim(feed, "galactic");
    for (int frame = 0; frame < 100; ++frame) {
        hub.request(Consumer::overlay, true, 0);
        hub.request(Consumer::overlay, false, 1);
    }
    check(hub.active() && feed.enabled(), "one owner still wants the hub: it stays on");
    check(hub.switches() == 1 && frame_side_changes == 1, "100 frames of opposite wishes switch the hub once");
    check(hub.wished(Consumer::overlay, 0) && !hub.wished(Consumer::overlay, 1), "each owner keeps its own wish");
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t tick = 1; tick <= 50; ++tick) {
        wall += tick_us;
        push_tick(feed, tick, wall, Tick{});
        hub.request(Consumer::overlay, false, 1); // a second owner's "off" in between never clears the data
        hub.pump(wall);
    }
    hub.pump(wall + 1'100'000); // the view refreshes once a second: one more pump past it
    check(hub.view().ticks_seen == 50, "the view kept every tick: nothing was reset");
    hub.request(Consumer::overlay, false, 0);
    check(!hub.active() && !feed.enabled() && hub.switches() == 2, "the last wish leaves: the hub goes off once");
    hub.request(Consumer::report, true, 2);
    check(hub.active(), "another owner can switch it on again");
}

void pattern_needs_enough_hitches() {
    DiagHub hub;
    SimFeed feed;
    hub.request(Consumer::overlay, true);
    hub.attach_sim(feed, "tactical");
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t tick = 1; tick <= 400; ++tick) {
        wall += tick_us;
        Tick t;
        if (tick == 100 || tick == 160 || tick == 300) { t.ms = 40.0F; t.phase_ms = 36.0F; } // 3 hitches
        push_tick(feed, tick, wall, t);
        if (tick % 50 == 0) hub.pump(wall);
    }
    hub.pump(wall + 1000);
    check(hub.view().tick_hitches >= 2 && hub.view().tick_hitches < DiagHub::min_pattern_hitches, "a few hitches were seen");
    check(hub.view().sim_pattern.empty(), "three hitches: no pattern line (too few to judge), never 'irregular'");
    check(hub_view_json(hub.view()).find("irregular") == std::string::npos, "the report does not say irregular either");
    for (std::uint64_t tick = 401; tick <= 800; ++tick) {
        wall += tick_us;
        Tick t;
        if (tick % 40 == 0) { t.ms = 40.0F; t.phase_ms = 36.0F; }
        push_tick(feed, tick, wall, t);
        if (tick % 50 == 0) hub.pump(wall);
    }
    hub.pump(wall + 1000);
    check(!hub.view().sim_pattern.empty(), "enough hitches: the pattern line appears");
}

void pattern_starts_at_the_fifth_hitch() {
    DiagHub hub;
    SimFeed feed;
    hub.request(Consumer::overlay, true);
    hub.attach_sim(feed, "tactical");
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t tick = 1; tick <= 310; ++tick) {
        wall += tick_us;
        Tick t;
        if (tick >= 60 && tick % 60 == 0) { t.ms = 40.0F; t.phase_ms = 36.0F; } // 60, 120, 180, 240, 300
        push_tick(feed, tick, wall, t);
        if (tick % 10 == 0) hub.pump(wall);
        if (tick == 299) {
            hub.pump(wall + 1'100'000);
            check(hub.view().tick_hitches == 4 && hub.view().sim_pattern.empty(), "four hitches: no pattern line yet");
        }
    }
    hub.pump(wall + 2'000'000);
    check(hub.view().tick_hitches == 5 && !hub.view().sim_pattern.empty(), "the fifth hitch brings the pattern line");
}

// A frame can be slow while none of its measured parts is above its own median: the hitch then names no part.
void frame_hitch_without_a_slow_part_names_none() {
    DiagHub hub;
    hub.request(Consumer::overlay, true);
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t frame = 1; frame <= 100; ++frame) {
        const float ms = frame == 80 ? 45.0F : 16.7F;
        wall += static_cast<std::uint64_t>(ms * 1000.0F);
        push_frame(hub, frame, wall, ms, 8.0F, 3.0F); // main, render thread and GPU are the same in every frame
    }
    hub.pump(wall + 1000);
    check(hub.view().frame_hitches == 1 && hub.view().hitches.size() == 1, "the slow frame is one hitch");
    if (hub.view().hitches.empty()) return;
    const HubHitchLine& line = hub.view().hitches.front();
    check(line.phase.empty() && line.phase_excess_ms == 0.0F, "no part grew: no part is named");
    check(line.text.find("+0.0") == std::string::npos, "the line shows no part with +0.0 ms");
}

void frame_pattern_has_no_tick_wording() {
    DiagHub hub;
    SimFeed feed;
    hub.request(Consumer::overlay, true);
    hub.attach_sim(feed, "tactical");
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t frame = 1; frame <= 900; ++frame) {
        wall += 16'667;
        push_frame(hub, frame, wall, frame % 30 == 0 ? 45.0F : 16.7F, frame % 30 == 0 ? 40.0F : 8.0F, 3.0F);
        if (frame % 50 == 0) hub.pump(wall);
    }
    hub.pump(wall + 1000);
    const std::string& line = hub.view().frame_pattern;
    check(line.find("every 30 frames") != std::string::npos, "the render pattern counts frames");
    check(line.find("tick") == std::string::npos, "the render pattern never says tick");
    check(line.find("cadence") == std::string::npos && line.find("constant speed") == std::string::npos,
          "the render pattern carries no simulation cadence hint");
}

void main_thread_rule_says_engine_not_measured() {
    DiagHub hub;
    SimFeed feed;
    hub.request(Consumer::overlay, true);
    hub.attach_sim(feed, "tactical");
    std::uint64_t wall = 1'000'000;
    for (std::uint64_t frame = 1; frame <= 200; ++frame) {
        wall += 25'000;
        HubFrame f;
        f.frame = frame;
        f.wall_us = wall;
        f.frame_ms = 25.0F;
        f.main_ms = 22.0F;
        f.render_cpu_ms = 3.0F;
        f.gpu_ms = 3.0F;
        hub.push_frame(f);
    }
    for (std::uint64_t tick = 1; tick <= 180; ++tick) push_tick(feed, tick, 1'000'000 + tick * tick_us, Tick{});
    hub.pump(wall + 1000);
    const std::string& line = hub.view().verdict_line;
    check(line.find("main thread (viewer 22.0 ms, engine not measured)") != std::string::npos, "rule 10 does not print a made-up engine time");
    check(hub.view().inputs_line.find("main 22.0") != std::string::npos && hub.view().inputs_line.find("-1.0") == std::string::npos,
          "the inputs line shows the viewer main time, never the -1 placeholder");
}

void ended_session_is_forgotten() {
    DiagHub hub;
    hub.request(Consumer::overlay, true);
    {
        auto feed = std::make_unique<SimFeed>();
        hub.attach_sim(*feed, "tactical");
        push_tick(*feed, 1, 1'000'000, Tick{});
        hub.pump(1'000'100);
        check(hub.attached() == 1 && hub.view().has_source, "attached and seen");
    } // the session ends without detaching
    hub.pump(2'000'000);
    check(hub.attached() == 0, "a dead feed is dropped, never read");
    check(!hub.view().has_source, "its view goes");
}

void mode_switch_moves_the_view() {
    DiagHub hub;
    hub.request(Consumer::overlay, true);
    auto tactical = std::make_unique<SimFeed>();
    int token = hub.attach_sim(*tactical, "tactical");
    push_tick(*tactical, 1, 1'000'000, Tick{});
    hub.pump(1'000'100);
    check(hub.view().source == "tactical", "tactical view");
    hub.detach_sim(token);
    SimFeed galactic;
    token = hub.attach_sim(galactic, "galactic");
    push_tick(galactic, 1, 1'100'000, Tick{});
    hub.pump(1'100'100);
    check(hub.view().source == "galactic", "galactic view after the switch");
    hub.detach_sim(token);
    hub.detach_sim(token); // a stale detach is harmless
    check(hub.attached() == 0, "nothing attached");
}

void leaving_clears_the_view() {
    DiagHub hub;
    SimFeed feed;
    hub.request(Consumer::overlay, true);
    hub.attach_sim(feed, "tactical");
    push_tick(feed, 1, 1'000'000, Tick{});
    hub.pump(1'000'100);
    check(hub.view().has_source, "source seen");
    hub.request(Consumer::overlay, false);
    check(!hub.view().has_source && hub.view().ticks_seen == 0, "off: the view is cleared");
    hub.pump(2'000'000);
    check(!hub.view().has_source, "off: pump does nothing");
}

} // namespace

int main() {
    off_costs_nothing();
    consumers_switch_the_feeds();
    sim_bound_verdict();
    render_bound_verdict();
    hitches_and_pattern();
    frame_pattern_counts_frames();
    writer_and_hub_read_independently();
    async_lane_wait_is_not_starvation();
    producer_cost_by_readers();
    two_owners_do_not_fight_over_the_hub();
    pattern_needs_enough_hitches();
    pattern_starts_at_the_fifth_hitch();
    frame_hitch_without_a_slow_part_names_none();
    frame_pattern_has_no_tick_wording();
    main_thread_rule_says_engine_not_measured();
    ended_session_is_forgotten();
    mode_switch_moves_the_view();
    leaving_clears_the_view();
    if (failures == 0) std::cout << "perf_diag hub contracts passed\n";
    return failures == 0 ? 0 : 1;
}
