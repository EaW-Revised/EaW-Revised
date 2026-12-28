// #4043: the overlay's network model: the stall ledger (sub-second waits count), the verdict and
// the stable godot.log summary line. Synthetic samples and a synthetic clock only.

#include "eawr/presentation/ui/net_perf.hpp"
#include "ui_test_support.hpp"

#include <iostream>
#include <string>

namespace {
using namespace eawr;
namespace ui = presentation::ui;

void expect(const bool condition, const std::string& message) { test::ui::expect(condition, message.c_str()); }

void test_subsecond_waits_count() {
    ui::NetStallLedger ledger;
    // Three waits of 40, 60 and 20 ms inside one second; none reaches the 1 s stall-start threshold.
    ledger.observe(1000, true, 2);
    ledger.observe(1040, false, 0);
    ledger.observe(1300, true, 2);
    ledger.observe(1360, false, 0);
    ledger.observe(1600, true, 1);
    ledger.observe(1620, false, 0);
    const ui::NetStallSnapshot now = ledger.snapshot(1700);
    expect(!now.waiting, "no wait is running");
    expect(now.stalls_last_second == 3, "all three sub-second waits are counted");
    expect(now.stalled_ms_last_second == 120, "their durations add up");
    expect(now.longest_ms_last_second == 60 && now.longest_peer_last_second == 2, "the longest wait names its peer");
    expect(now.longest_ms_10s == 60, "the 10 s longest agrees");
}

void test_wait_classes() {
    ui::NetStallLedger ledger;
    ledger.observe(100, true, 1, ui::NetWaitKind::batch);
    ledger.observe(140, true, 1, ui::NetWaitKind::queued);
    ledger.observe(150, true, 1, ui::NetWaitKind::hash);
    ledger.observe(210, true, 0, ui::NetWaitKind::timing);
    ledger.observe(230, true, 0, ui::NetWaitKind::other);
    ledger.observe(240, false, 0);
    const auto sample = ledger.snapshot(250);
    expect(sample.stalls_by_kind == std::array<std::uint32_t, 5>{1, 1, 1, 1, 1}, "each changed wait cause is attributed");
    expect(sample.ms_by_kind == std::array<std::uint64_t, 5>{40, 10, 60, 20, 10} && sample.stalled_ms_last_second == 140,
        "wait classes partition elapsed waiting time without double counting");
}

void test_per_second_window_and_history() {
    ui::NetStallLedger ledger;
    ledger.observe(0, true, 1);
    ledger.observe(500, false, 0);
    ui::NetStallSnapshot at = ledger.snapshot(900);
    expect(at.stalls_last_second == 1 && at.stalled_ms_last_second == 500, "a fresh wait is in the last second");
    at = ledger.snapshot(1800);
    expect(at.stalls_last_second == 0 && at.stalled_ms_last_second == 0, "it leaves the per-second figures");
    expect(at.longest_ms_10s == 500 && at.longest_peer_10s == 1, "the 10 s longest still remembers it");
    at = ledger.snapshot(11000);
    expect(at.longest_ms_10s == 0, "after ten seconds it is forgotten");
    ledger.observe(20000, false, 0);  // trims
    expect(ledger.snapshot(20000).longest_ms_10s == 0, "trimming keeps the ledger empty");
}

void test_running_wait() {
    ui::NetStallLedger ledger;
    ledger.observe(5000, true, 3);
    ledger.observe(5400, true, 3);
    const ui::NetStallSnapshot now = ledger.snapshot(5640);
    expect(now.waiting && now.wait_peer == 3 && now.wait_ms == 640, "the running wait is measured to now");
    expect(now.stalls_last_second == 1 && now.stalled_ms_last_second == 640 && now.longest_ms_10s == 640,
           "the running wait is in the per-second and 10 s figures");
}

void test_verdict() {
    ui::NetPerfReport report;
    report.frame_ms = 8.0;
    report.sim_ms = 5.0;
    expect(ui::net_verdict(report).text == "ok" && ui::net_verdict(report).blame == ui::NetBlame::ok, "quiet is ok");

    report.frame_ms = 48.0;
    report.sim_ms = 31.0;
    ui::NetVerdict verdict = ui::net_verdict(report);
    expect(verdict.blame == ui::NetBlame::game && verdict.text == "game: frame 48 ms, sim 31 ms", "slow frames blame the game");

    report.stall.waiting = true;
    report.stall.wait_peer = 1;
    report.stall.wait_ms = 640;
    report.stall.stalled_ms_last_second = 640;
    report.stall.longest_ms_last_second = 640;
    report.stall.longest_peer_last_second = 1;
    verdict = ui::net_verdict(report);
    expect(verdict.blame == ui::NetBlame::network && verdict.text == "network: waiting on peer 1 640 ms",
           "a long wait blames the network even when frames are slow too");

    report.stall = {};
    report.stall.stalled_ms_last_second = 99;
    report.frame_ms = 8.0;
    report.sim_ms = 5.0;
    expect(ui::net_verdict(report).blame == ui::NetBlame::ok, "99 ms of waiting in a second is below the blame line");
    report.stall.stalled_ms_last_second = 120;
    report.stall.longest_ms_last_second = 60;
    report.stall.longest_peer_last_second = 2;
    expect(ui::net_verdict(report).text == "network: waiting on peer 2 60 ms", "many short waits blame the network too");
}

// legacy #7528: the owner's log of 2026-11-17: every wait misses the peer's input, RTT 85-94 ms, jitter 1-6 ms, no loss.
void test_slow_peer_is_not_the_network() {
    ui::NetPerfReport report;
    report.frame_ms = 8.0;
    report.sim_ms = 5.0;
    report.input_delay_ticks = 4;
    report.stall.waiting = true;
    report.stall.wait_peer = 1;
    report.stall.wait_ms = 640;
    report.stall.stalled_ms_last_second = 640;
    report.stall.ms_by_kind[0] = 640;
    report.stall.longest_ms_last_second = 640;
    report.stall.longest_peer_last_second = 1;
    report.peers.push_back({2, true, 20.0, 1.0, 0.0});
    report.peers.push_back({1, true, 90.0, 3.0, 0.0});
    report.peers[1].input_tick_ms = 300.0;
    const ui::NetVerdict verdict = ui::net_verdict(report);
    expect(verdict.blame == ui::NetBlame::peer && verdict.text == "peer slow: peer 1 at 300 ms per tick",
           "a slow peer over a steady link is named: " + verdict.text);
    expect(ui::net_summary_line(report).find("verdict=peer-slow wait_peer=1") != std::string::npos
               && ui::net_report_json(report).find("\"verdict\": \"peer-slow\"") != std::string::npos,
           "the summary line and the report carry the verdict");
    const auto blame = [&](const auto& change) {
        ui::NetPerfReport changed = report;
        change(changed);
        return ui::net_verdict(changed).blame;
    };
    using Blame = ui::NetBlame;
    expect(blame([](auto& r) { r.peers[1].input_tick_ms = 68.0; }) == Blame::peer, "the log's fastest slow tick counts");
    expect(blame([](auto& r) { r.peers[1].input_tick_ms = 60.0; }) == Blame::network, "a pace near the match speed does not");
    expect(blame([](auto& r) { r.peers[1].input_tick_ms = 0.0; }) == Blame::network, "a peer that stopped stays a network wait");
    expect(blame([](auto& r) { r.peers[1].loss_pct = 5.0; }) == Blame::network, "loss blames the network");
    expect(blame([](auto& r) { r.peers[1].jitter_ms = 40.0; }) == Blame::network, "jitter blames the network");
    expect(blame([](auto& r) { r.peers[1].route_lossy = true; }) == Blame::network, "a degraded route blames the network");
    expect(blame([](auto& r) { r.peers[1].measured = false; }) == Blame::network, "an unmeasured link proves nothing");
    expect(blame([](auto& r) { r.peers.pop_back(); }) == Blame::network, "a peer without a link row proves nothing");
    expect(blame([](auto& r) { r.sim_ms = 200.0; }) == Blame::network, "our own tick cost explains the pace");
    expect(blame([](auto& r) { r.stall.ms_by_kind = {100, 540, 0, 0, 0}; }) == Blame::network, "our own backlog is not the peer");
    // A round trip longer than the input delay throttles both sides: 1400 / 2 ms over 4 ticks is 175 ms per tick.
    expect(blame([](auto& r) { r.peers[1].rtt_ms = 1400.0; }) == Blame::network, "a long steady link explains the pace");
    expect(blame([](auto& r) { r.tick_ms = 100.0; r.peers[1].input_tick_ms = 110.0; }) == Blame::network,
           "a slow agreed match speed is not a slow peer");
    expect(blame([](auto& r) { r.tick_ms = 1000.0 / 60.0; r.peers[1].input_tick_ms = 50.0; }) == Blame::peer,
           "a peer that cannot follow 2x is slow");
}

void test_summary_line_is_stable() {
    ui::NetPerfReport report;
    report.seat = 0;
    report.frame_ms = 48.04;
    report.sim_ms = 31.0;
    report.stall.waiting = true;
    report.stall.wait_peer = 1;
    report.stall.wait_ms = 640;
    report.stall.stalls_last_second = 3;
    report.stall.stalled_ms_last_second = 700;
    report.stall.longest_ms_10s = 900;
    report.peers.push_back({1, true, 80.4, 5.0, 1.26, ui::NetRoute::relay_own});
    report.peers.push_back({2, false, 0.0, 0.0, 0.0, ui::NetRoute::unknown});
    const std::string expected = "EAWR net summary seat=0 verdict=network wait_peer=1 wait_ms=640 stalls_per_s=3 "
                                 "stalled_ms_1s=700 longest_ms_10s=900 frame_ms=48.0 sim_ms=31.0 "
                                 "wait_batch_s=0 wait_batch_ms=0 wait_queued_s=0 wait_queued_ms=0 wait_hash_s=0 wait_hash_ms=0 "
                                 "wait_timing_s=0 wait_timing_ms=0 wait_other_s=0 wait_other_ms=0 poll_gap_max_ms=0.0 "
                                 "peers=1:route=relay-own,rtt_ms=80,jitter_ms=5,loss_pct=1.3;2:route=unknown,unmeasured";
    expect(ui::net_summary_line(report) == expected, "the summary line keeps its format: " + ui::net_summary_line(report));

    const ui::NetPerfReport idle;
    expect(ui::net_summary_line(idle) == "EAWR net summary seat=0 verdict=ok wait_peer=- wait_ms=0 stalls_per_s=0 "
                                         "stalled_ms_1s=0 longest_ms_10s=0 frame_ms=0.0 sim_ms=0.0 "
                                         "wait_batch_s=0 wait_batch_ms=0 wait_queued_s=0 wait_queued_ms=0 wait_hash_s=0 wait_hash_ms=0 "
                                         "wait_timing_s=0 wait_timing_ms=0 wait_other_s=0 wait_other_ms=0 poll_gap_max_ms=0.0 peers=-",
           "an idle report prints dashes");
    const std::string json = ui::net_report_json(report);
    expect(json.find("\"verdict\": \"network\"") != std::string::npos && json.find("\"wait_peer\": 1") != std::string::npos
               && json.find("\"measured\": false") != std::string::npos
               && json.find("\"route\": \"relay-own\"") != std::string::npos,
           "the report object carries the verdict, the gate peer and unmeasured links");
    report.input_delay_ticks = 4; report.lead_ticks = 4; report.local_tick_ms = 33.3;
    report.peers.front().input_tick_ms = 45.0;
    const auto timed = ui::net_summary_line(report);
    expect(timed.find("lead_ticks=4 input_delay_ms=133.3 local_tick_ms=33.3") != std::string::npos
        && timed.find("input_tick_ms=45.0") != std::string::npos, "summary exposes actual lead, delay and input cadence");
    expect(ui::net_report_json(report).find("\"input_tick_ms\": 45.000") != std::string::npos,
        "structured diagnostics preserve peer cadence");
    // legacy #7472: the delay is sealed in ticks, so its wall-clock length follows the agreed speed.
    report.tick_ms = 1000.0 / 60.0;
    expect(ui::net_summary_line(report).find("input_delay_ms=66.7 ") != std::string::npos
        && ui::net_report_json(report).find("\"input_delay_ms\": 66.667") != std::string::npos, "four ticks at 2x are 66.7 ms");
}

// The degraded-route hint (observation only): named for the lossiest flagged relayed link, empty when none is flagged.
void test_degraded_route_hint() {
    ui::NetPerfReport report;
    report.peers.push_back({1, true, 80.0, 5.0, 22.4, ui::NetRoute::relay_own, true});
    report.peers.push_back({2, true, 60.0, 4.0, 31.6, ui::NetRoute::relay_cloudflare, true});
    report.peers.push_back({3, true, 40.0, 2.0, 55.0, ui::NetRoute::direct, false});
    expect(ui::net_route_hint(report) == "Network route degraded (relay cloudflare, 32% loss)",
           "the hint names the lossiest flagged relay and its loss: " + ui::net_route_hint(report));
    report.peers[1].route_lossy = false;
    expect(ui::net_route_hint(report) == "Network route degraded (relay own, 22% loss)", "an unflagged link is not named");
    report.peers[0].route_lossy = false;
    expect(ui::net_route_hint(report).empty(), "no flagged link, no hint (a lossy direct link is not a relay problem)");
    report.peers[0].route_lossy = true;
    expect(ui::net_summary_line(report).find("1:route=relay-own,degraded,rtt_ms=80") != std::string::npos
           && ui::net_report_json(report).find("\"route_lossy\": true") != std::string::npos,
           "the summary line and the report carry the flag");
}

} // namespace

int main() {
    test_subsecond_waits_count();
    test_wait_classes();
    test_per_second_window_and_history();
    test_running_wait();
    test_verdict();
    test_slow_peer_is_not_the_network();
    test_summary_line_is_stable();
    test_degraded_route_hint();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " net perf check(s) failed\n";
        return 1;
    }
    std::cout << "ui net perf passed\n";
    return 0;
}
