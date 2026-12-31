// Stage 2 of the slow save transfer fix: the sender-side pacer, exercised against a deterministic fluid bottleneck
// (capacity, one-way delay, one shared FIFO queue). No sockets, no clocks: the model advances in 1 ms steps.
#include "eawr/net/send_rate_order.hpp"
#include "eawr/net/transfer_pacer.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <iostream>
#include <string>
#include <vector>

namespace {
using eawr::net::PacerAction;
using eawr::net::TransferPacer;
using eawr::net::TransferPacerConfig;

int failures = 0;
// Every link contract runs twice. false: the caller meters its chunks at the pacer's rate. true: as in the real transfer, the
// caller hands over a whole window and the transport's own queue leaves at the pinned rate (a little under it: packet headers).
bool queueing_transport = false;
void expect(bool value, const std::string& message) {
    if (!value) { ++failures; std::cerr << "FAIL: " << message << (queueing_transport ? " [queueing transport]" : "") << '\n'; }
}

constexpr std::uint64_t chunk = 64U * 1024U;

struct Scenario {
    const char* name{};
    double capacity{};                 // bytes per second of the shared bottleneck
    std::uint64_t one_way_ms{};
    unsigned receivers{1};
    std::uint32_t start_rate{512U * 1024U};
    std::uint64_t duration_ms{60000};
    std::uint64_t drop_at_ms{};        // capacity changes to `drop_to` at this time (0: never)
    double drop_to{};
    std::uint64_t probe_ms{};          // record the first receiver's rate at this time (0: off)
    std::uint64_t step_at_ms{};        // the one-way delay changes to `one_way_after_ms` at this time (0: never)
    std::uint64_t one_way_after_ms{};
    bool report_queue{true};           // queueing transport: the pacer hears what is still queued
    std::uint64_t finish_bytes{};      // record when the first receiver has acknowledged this much (0: off)
};

struct Outcome {
    std::vector<double> goodput;       // per receiver, over the last 10 s
    double total{};
    std::vector<std::uint32_t> rate;
    std::uint64_t max_queue{};
    std::uint32_t probed_rate{};
    std::uint32_t max_rate_seen{};
    std::uint64_t final_min_rtt{}, final_window{}, late_window{};   // late_window: the largest window in the last 10 s
    std::uint64_t finished_ms{};
};

struct Receiver {
    explicit Receiver(std::uint32_t start) : pacer(start) {}
    TransferPacer pacer;
    std::uint64_t sent{}, acked{}, measured{};
    double tokens{};
    std::deque<std::pair<std::uint64_t, std::uint64_t>> acks;   // due ms, end offset
    std::deque<std::uint64_t> waiting;                          // queueing transport: chunks that have not left, end offsets
    double left{};                                              // queueing transport: bytes that have left
    void report_queue(std::uint64_t now) { pacer.on_queue(sent - static_cast<std::uint64_t>(left), now); }
};
struct Queued { unsigned owner; std::uint64_t end; };

Outcome run(const Scenario& scenario) {
    std::vector<Receiver> receivers;
    for (unsigned i = 0; i < scenario.receivers; ++i) receivers.emplace_back(scenario.start_rate);
    std::deque<Queued> queue;
    std::uint64_t queued_bytes = 0;
    double budget = 0;
    Outcome outcome;
    const auto measure_from = scenario.duration_ms - 10000;
    for (std::uint64_t t = 0; t < scenario.duration_ms; ++t) {
        double capacity = scenario.capacity;
        if (scenario.drop_at_ms && t >= scenario.drop_at_ms) capacity = scenario.drop_to;
        for (unsigned i = 0; i < receivers.size(); ++i) {
            auto& r = receivers[i];
            if (queueing_transport) {
                while (r.sent - r.acked < r.pacer.window_bytes()) {
                    r.sent += chunk; r.pacer.on_send(r.sent, t); r.waiting.push_back(r.sent);
                }
                r.left = std::min(r.left + 0.96 * static_cast<double>(r.pacer.rate()) / 1000.0, static_cast<double>(r.sent));
                while (!r.waiting.empty() && static_cast<double>(r.waiting.front()) <= r.left) {
                    queue.push_back({i, r.waiting.front()}); queued_bytes += chunk; r.waiting.pop_front();
                }
                if (scenario.report_queue && t % 5 == 0) r.report_queue(t);
                continue;
            }
            r.tokens = std::min(r.tokens + static_cast<double>(r.pacer.rate()) / 1000.0, 2.0 * static_cast<double>(chunk));
            while (r.tokens >= static_cast<double>(chunk) && r.sent - r.acked + chunk <= r.pacer.window_bytes()) {
                r.sent += chunk; r.tokens -= static_cast<double>(chunk);
                r.pacer.on_send(r.sent, t);
                queue.push_back({i, r.sent}); queued_bytes += chunk;
            }
        }
        outcome.max_queue = std::max(outcome.max_queue, queued_bytes);
        budget += capacity / 1000.0;
        while (!queue.empty() && budget >= static_cast<double>(chunk)) {
            const auto item = queue.front(); queue.pop_front();
            budget -= static_cast<double>(chunk); queued_bytes -= chunk;
            const auto one_way = scenario.step_at_ms && t >= scenario.step_at_ms ? scenario.one_way_after_ms : scenario.one_way_ms;
            receivers[item.owner].acks.emplace_back(t + 2 * one_way, item.end);
            if (t >= measure_from) receivers[item.owner].measured += chunk;
        }
        if (queue.empty()) budget = 0;
        for (auto& r : receivers) {
            while (!r.acks.empty() && r.acks.front().first <= t) {
                r.acked = r.acks.front().second; r.acks.pop_front();
                if (queueing_transport && scenario.report_queue) r.report_queue(t);
                r.pacer.on_ack(r.acked, t);
            }
            if (t % 50 == 0) r.pacer.on_tick(t);
            outcome.max_rate_seen = std::max(outcome.max_rate_seen, r.pacer.rate());
        }
        if (t >= measure_from) outcome.late_window = std::max(outcome.late_window, receivers[0].pacer.window_bytes());
        if (scenario.finish_bytes && !outcome.finished_ms && receivers[0].acked >= scenario.finish_bytes) outcome.finished_ms = t;
        if (scenario.probe_ms && t == scenario.probe_ms) outcome.probed_rate = receivers[0].pacer.rate();
    }
    outcome.final_min_rtt = receivers[0].pacer.min_rtt_ms(); outcome.final_window = receivers[0].pacer.window_bytes();
    for (const auto& r : receivers) {
        outcome.goodput.push_back(static_cast<double>(r.measured) / 10.0);
        outcome.total += outcome.goodput.back();
        outcome.rate.push_back(r.pacer.rate());
    }
    std::cout << scenario.name << ": capacity=" << static_cast<std::uint64_t>(scenario.capacity) << " receivers=" << scenario.receivers
              << " total_goodput=" << static_cast<std::uint64_t>(outcome.total) << " max_queue=" << outcome.max_queue << " rates=";
    for (const auto rate : outcome.rate) std::cout << rate << ' ';
    std::cout << "min_rtt=" << outcome.final_min_rtt << " finished_ms=" << outcome.finished_ms << (queueing_transport ? " queueing" : " metered") << '\n';
    return outcome;
}

void single_links() {
    // 20 Mbit / 80 ms RTT: climbs out of the stage-1 start rate to about the link's capacity.
    auto a = run({"20Mbit-80ms", 2'500'000, 40});
    expect(a.total >= 0.8 * 2'500'000 && a.total <= 2'500'000 * 1.01, "20 Mbit link: goodput within 80..100% of capacity");
    expect(a.rate[0] >= 0.6 * 2'500'000 && a.rate[0] <= 1.4 * 2'500'000, "20 Mbit link: the rate settles around the capacity");
    // 100 Mbit / 40 ms RTT: reaches the configured cap (8 MiB/s) region and never passes it.
    auto b = run({"100Mbit-40ms", 12'500'000, 20});
    expect(b.max_rate_seen <= TransferPacerConfig{}.max_rate, "100 Mbit link: the rate never passes the 8 MiB/s cap");
    expect(b.total >= 0.7 * 8.0 * 1024 * 1024, "100 Mbit link: goodput near the cap");
    // 2 Mbit (below the stage-1 total): backs off from the 512 KiB/s start and keeps the link full without collapsing.
    auto c = run({"2Mbit-120ms", 250'000, 60});
    expect(c.total >= 0.7 * 250'000 && c.total <= 250'000 * 1.01, "2 Mbit link: the link stays used, no collapse");
    expect(c.rate[0] <= 0.7 * 512 * 1024 && c.rate[0] >= TransferPacerConfig{}.base_rate, "2 Mbit link: the rate backs off under the start rate");
    expect(c.max_queue <= TransferPacerConfig{}.min_window_bytes + 2 * chunk, "2 Mbit link: the standing queue stays inside the transfer window");
}

void long_paths() {
    // 300 ms round trip: the cap (8 MiB/s) stays reachable because the window follows rate x min RTT x 2 (~4.8 MB).
    auto far = run({"cap-at-300ms", 20'000'000, 150});
    expect(far.rate[0] >= 0.9 * TransferPacerConfig{}.max_rate && far.total >= 0.7 * TransferPacerConfig{}.max_rate,
        "8 MiB/s is reachable at a 300 ms round trip");
    expect(far.final_window >= 4'000'000, "the window at 8 MiB/s and 300 ms is about 4.8 MB");
    // The round trip rises for good (route change, TURN relay): the minimum ages out and the window follows.
    Scenario step{"rtt-step-40ms-to-200ms", 5'000'000, 20};
    step.duration_ms = 60000; step.step_at_ms = 15000; step.one_way_after_ms = 100;
    const auto stepped = run(step);
    expect(stepped.final_min_rtt >= 190, "the windowed minimum round trip follows a permanent rise");
    expect(stepped.late_window >= 1'000'000, "the window follows the new minimum round trip once the old minimum has aged out");
    expect(stepped.total >= 0.7 * 5'000'000, "goodput recovers after the round trip rises for good");
}

void capacity_drop() {
    Scenario drop{"drop-20Mbit-to-2Mbit", 2'500'000, 40};
    drop.duration_ms = 40000; drop.drop_at_ms = 20000; drop.drop_to = 250'000; drop.probe_ms = 26000;
    const auto outcome = run(drop);
    expect(outcome.probed_rate <= 1.3 * 250'000, "after a 10x capacity drop the rate follows within 6 s");
}

void shared_uplink() {
    // Three receivers behind one 5 Mbit uplink: each starts at its stage-1 share; the total never exceeds the link and
    // nobody is starved (each within 2x of the fair share).
    const double capacity = 625'000;
    const auto outcome = run({"3-receivers-5Mbit", capacity, 40, 3, 174762});
    const double fair = capacity / 3.0;
    expect(outcome.total <= capacity * 1.01 && outcome.total >= 0.7 * capacity, "shared uplink: the total stays inside the link and the link stays used");
    for (const auto g : outcome.goodput) expect(g >= 0.5 * fair && g <= 2.0 * fair, "shared uplink: every receiver within 2x of its fair share");
    // And a wider room on a slower uplink (7 receivers, 2 Mbit): no collapse, nobody starved.
    const auto wide = run({"7-receivers-2Mbit", 250'000, 40, 7, 74898});
    expect(wide.total >= 0.7 * 250'000 && wide.total <= 250'000 * 1.01, "7 receivers on 2 Mbit: no collapse");
    for (const auto g : wide.goodput) expect(g >= 0.25 * (250'000 / 7.0) && g <= 3.0 * (250'000 / 7.0), "7 receivers on 2 Mbit: nobody starved");
    expect(wide.max_queue <= 7 * (TransferPacerConfig{}.min_window_bytes + 2 * chunk), "7 receivers on 2 Mbit: the standing queue is bounded by their windows");
}

// #11186: a 13 MB save over 20 Mbit / 80 ms through a queueing transport. Without the queue report the round trip holds the
// sender's own window, the rate never leaves its 512 KiB/s start and the save needs about 26 s.
void save_time() {
    Scenario save{"13MB-20Mbit-80ms", 2'500'000, 40};
    save.finish_bytes = 13'000'000;
    const auto timed = run(save);
    expect(timed.finished_ms && timed.finished_ms <= 9000, "a 13 MB save uses the 20 Mbit link");
    save.name = "13MB-20Mbit-80ms-no-report"; save.report_queue = false;
    const auto blind = run(save);
    expect(blind.finished_ms >= 20000, "control: without the queue report the model shows the slow transfer");
}

// The pair (min, max) is changed in a direction-aware order so min <= max holds after every single write.
void send_rate_write_order() {
    using eawr::net::send_rate_steps;
    struct Case { const char* name; std::uint32_t min0, max0, min1, max1; };
    const Case cases[] = {
        {"lower both", 1048576, 1048576, 131072, 131072}, {"raise both", 131072, 131072, 1048576, 1048576},
        {"release", 131072, 131072, 65536, 67108864}, {"first pin", 65536, 67108864, 524288, 524288},
        {"raise only the minimum", 65536, 67108864, 1048576, 0}, {"lower only the maximum", 65536, 67108864, 0, 1048576},
        {"unchanged", 65536, 65536, 65536, 65536}, {"leave as it is", 65536, 1048576, 0, 0},
        {"minimum above the new maximum", 65536, 1048576, 2097152, 524288},
        {"lower only the maximum below the minimum", 524288, 1048576, 0, 65536},
    };
    for (const auto& c : cases) {
        const auto steps = send_rate_steps(c.min0, c.max0, c.min1, c.max1);
        std::uint32_t min = c.min0, max = c.max0;
        expect(steps.count <= 2, std::string(c.name) + ": at most one write per bound");
        for (unsigned i = 0; i < steps.count; ++i) {
            (steps.step[i].is_max ? max : min) = steps.step[i].value;
            expect(min <= max, std::string(c.name) + ": the pair never crosses between writes");
        }
        const auto want_max = c.max1 ? c.max1 : c.max0;
        auto want_min = c.min1 ? c.min1 : c.min0;
        if (want_min > want_max) want_min = want_max;
        expect(min == want_min && max == want_max, std::string(c.name) + ": the pair ends at the requested bounds");
    }
    // Direction: lowering writes the minimum first, raising writes the maximum first.
    const auto lowering = send_rate_steps(1048576, 1048576, 131072, 131072);
    expect(lowering.count == 2 && !lowering.step[0].is_max && lowering.step[1].is_max, "lowering writes the minimum, then the maximum");
    const auto raising = send_rate_steps(131072, 131072, 1048576, 1048576);
    expect(raising.count == 2 && raising.step[0].is_max && !raising.step[1].is_max, "raising writes the maximum, then the minimum");
}

void unit_rules() {
    // A round trip alone never cuts: acknowledgements keep their cadence while every chunk looks sent 360 ms earlier
    // (a guest that is slow to answer), so goodput does not fall and the rate is never cut or drained below its start.
    {
        TransferPacer pacer(512U * 1024U);
        std::uint64_t sent = 0;
        bool reduced = false;
        for (std::uint64_t now = 100; now < 20000; now += 100) {
            sent += chunk;
            pacer.on_send(sent, now < 4000 ? now - 40 : now - 400);
            pacer.on_ack(sent, now);
            if (pacer.last_action() == PacerAction::cut || pacer.last_action() == PacerAction::stall) reduced = true;
        }
        expect(!reduced, "a slower guest answer at unchanged goodput is never a cut");
    }
    // Silence with data outstanding reduces once per 1.5 s, never below the base.
    {
        TransferPacer pacer(1024U * 1024U);
        pacer.on_send(chunk, 0);
        expect(!pacer.on_tick(1000), "no stall before 1.5 s");
        pacer.on_tick(1600);
        expect(pacer.last_action() == PacerAction::hold || pacer.rate() >= TransferPacerConfig{}.base_rate, "a stall never goes below the base");
        for (std::uint64_t t = 1700; t < 20000; t += 50) pacer.on_tick(t);
        expect(pacer.rate() == TransferPacerConfig{}.base_rate, "a long silence settles at the base rate");
    }
    // The round trip starts when a chunk leaves the transport's queue, and a chunk that has left keeps its time when lost data
    // is queued again behind it.
    {
        TransferPacer pacer(512U * 1024U);
        pacer.on_send(chunk, 0); pacer.on_send(2 * chunk, 0);
        pacer.on_queue(2 * chunk, 0);
        pacer.on_queue(chunk, 100);
        pacer.on_queue(chunk + 5000, 150);
        pacer.on_ack(chunk, 180);
        expect(pacer.min_rtt_ms() == 80, "the round trip runs from the departure, not from the hand-over or the resend");
        pacer.on_queue(0, 230);
        pacer.on_ack(2 * chunk, 330);
        expect(pacer.min_rtt_ms() == 80 && pacer.srtt_ms() == (80 * 7 + 100) / 8, "the second chunk is timed from its own departure");
    }
    // The window follows rate x smoothed round trip, between 2 MiB and the hard cap.
    {
        TransferPacer pacer(8U * 1024U * 1024U);
        expect(pacer.window_bytes() == TransferPacerConfig{}.min_window_bytes, "no round trip yet: the minimum window");
        pacer.on_send(chunk, 0); pacer.on_ack(chunk, 400);
        expect(pacer.window_bytes() > TransferPacerConfig{}.min_window_bytes && pacer.window_bytes() <= TransferPacerConfig{}.max_window_bytes,
            "a fast, long link gets a larger window, never above the cap");
    }
}
// #11982: the pacer for a running match reads the network's counters only.
void match_rules() {
    using eawr::net::MatchTransferPacer;
    constexpr std::uint32_t start = 512U * 1024U;
    // A TURN join starts with no data in flight. At 150 ms, just 75 ms of traffic
    // has been acknowledged. Later the ping repeatedly moves from 18 to 28 ms.
    {
        constexpr auto seed = 256U * 1024U;
        MatchTransferPacer pacer(seed);
        std::uint64_t delivered{};
        bool cut = false;
        for (std::uint64_t now = 0; now <= 10000; now += 25) {
            if (now > 75) delivered += pacer.rate() / 40;
            const auto ping = now / 500 % 3 == 1 ? 28U : 18U;
            pacer.observe({delivered, 150000, 6000, ping}, now);
            cut = cut || pacer.rate() < seed;
        }
        expect(!cut && pacer.rate() > seed, "first flight and TURN jitter do not pin a newcomer to the minimum");
    }
    // A late ACK can hide half the traffic for 150 ms, but a real delivery deficit still cuts the rate.
    {
        MatchTransferPacer pacer(start);
        pacer.observe({0, 1000000, 10000, 25}, 0);
        pacer.observe({0, 1000000, 10000, 25}, 100);
        pacer.observe({40000, 1000000, 10000, 25}, 250);
        expect(pacer.rate() == start, "one short reading does not collapse the send rate");
        pacer.observe({80000, 1000000, 10000, 25}, 400);
        expect(pacer.rate() < start && pacer.last_action() == PacerAction::cut, "sustained underdelivery with flat ping still backs off");
    }
    // Everything arrives and the ping stays: the rate climbs to the maximum and never passes it.
    {
        MatchTransferPacer pacer(start);
        double delivered = 0;
        for (std::uint64_t now = 0; now <= 60000; now += 100) {
            pacer.observe({static_cast<std::uint64_t>(delivered), 1000000, 20000, 20}, now);
            delivered += static_cast<double>(pacer.rate()) / 10.0;
        }
        expect(pacer.rate() == TransferPacerConfig{}.max_rate, "a free link is used up to the maximum");
        // A pause of the source itself, longer than any stall limit, changes nothing.
        const auto before = pacer.rate();
        pacer.observe({static_cast<std::uint64_t>(delivered), 0, 0, 20}, 70000);
        expect(pacer.rate() == before, "a pause of the sender is not a silent link");
        pacer.observe({static_cast<std::uint64_t>(delivered), 1000000, 0, 20}, 75000);
        expect(pacer.rate() == before, "one late service with data waiting is not a silent link either");
    }
    // A link that really is silent while the sender services it.
    {
        MatchTransferPacer pacer(start);
        for (std::uint64_t now = 0; now <= 1700; now += 100) pacer.observe({5000, 1000000, 20000, 20}, now);
        expect(pacer.rate() < start, "a silent link lowers the rate");
        for (std::uint64_t now = 1800; now <= 30000; now += 100) pacer.observe({5000, 1000000, 20000, 20}, now);
        expect(pacer.rate() == TransferPacerConfig{}.base_rate, "a long silence settles at the base rate");
    }
    // A queue on the path: 80% of what arrives, although the game's replies are not known at all.
    {
        MatchTransferPacer pacer(start);
        double delivered = 0;
        for (std::uint64_t now = 0; now < 300; now += 50) { pacer.observe({static_cast<std::uint64_t>(delivered), 1000000, 20000, 20}, now); delivered += 20000; }
        bool cut = false;
        for (std::uint64_t now = 300; now < 600 && !cut; now += 50) {
            cut = pacer.observe({static_cast<std::uint64_t>(delivered), 1000000, 20000, 40}, now) && pacer.last_action() == PacerAction::cut;
            delivered += 20000;
        }
        expect(cut && pacer.rate() >= 300000 && pacer.rate() <= 330000, "a queue on the path takes the rate to 80% of the measured rate");
    }
}
} // namespace

int main() {
    unit_rules(); match_rules(); send_rate_write_order();
    for (const bool queueing : {false, true}) {
        queueing_transport = queueing;
        single_links(); long_paths(); capacity_drop(); shared_uplink();
    }
    save_time();
    if (failures) { std::cerr << failures << " pacer check(s) failed\n"; return 1; }
    std::cout << "transfer pacer contracts passed\n";
    return 0;
}
