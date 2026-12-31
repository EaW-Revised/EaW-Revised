// LockstepSession over an N-peer room mesh with cuttable pairs (docs/net-online-npeer.md, section 3 and the test plan rows
// "Lockstep integration" and "Pair-loss agreement"): the pair-loss decision, its hand-off to the departure protocol, the
// per-pair RTT minimum at the host and the timing freeze. Repair cases compare partitioned adapter tick hashes at 1/2/4/8
// workers here; the same equality over the real tactical simulation is mesh_session_workers_tests.cpp.

#include "../support/check.hpp"
#include "../support/result_require.hpp"
#include "mesh_seal_support.hpp"
#include "pair_network.hpp"
#include "setup_test_support.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/net/lockstep_session.hpp"
#include "eawr/net/desync_monitor.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace net = eawr::net;
namespace sim = eawr::sim;
using eawr::testing::PairNetwork;
using eawr::testing::PairTransport;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
unsigned test_workers{1};
std::vector<std::string> worker_evidence;
void expect(bool value, const std::string& message) {
    if (!value) local_checker.check_before_print(value, message, std::cerr, "FAIL: ");
}
using eawr::testing::result_code_colon::require;

class CounterAdapter final : public net::SessionAdapter {
public:
    std::uint64_t tick{};
    bool budget_mode{};
    std::string_view install_error{};
    std::uint64_t diverges_at{}; // from this tick on the state differs from the other seats': a real desync
    const sim::PartitionExecutor* executor{};
    std::array<std::uint64_t, 8> partition_digest{};
    std::vector<std::uint8_t> history;
    std::vector<std::string> tick_hashes;
    std::uint64_t completed_tick() const override { return tick; }
    std::string state_hash() const override { return eawr::core::sha256_hex(canonical_state()); }
    std::vector<std::uint8_t> canonical_state() const override {
        auto bytes = history;
        for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(tick >> (8 * i)));
        for (const auto shard : partition_digest)
            for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(shard >> (8 * i)));
        return bytes;
    }
    eawr::core::Result<void> validate(const net::SeatInput& input) const override {
        if ((input.bytes.size() == 1 || (budget_mode && !input.bytes.empty() && input.bytes.size() < net::max_batch_bytes))
            && (input.bytes.front() == input.key.seat.value || input.bytes.front() == 0))
            return eawr::core::Result<void>::success();
        eawr::core::Diagnostic error;
        error.code = input.bytes.size() == 1 && input.bytes.front() == 99 ? net::session_errors::simulation : net::session_errors::admission;
        error.message = "refused";
        return eawr::core::Result<void>::failure(std::move(error));
    }
    eawr::core::Result<void> install(std::span<const net::SeatInput> commands) override {
        if (!install_error.empty()) {
            eawr::core::Diagnostic error;
            error.code = install_error; error.message = "local install failed";
            return eawr::core::Result<void>::failure(std::move(error));
        }
        if (budget_mode) return eawr::core::Result<void>::success();
        history.push_back(0xAA);
        for (const auto& input : commands) {
            history.push_back(static_cast<std::uint8_t>(input.key.seat.value));
            history.insert(history.end(), input.bytes.begin(), input.bytes.end());
        }
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<std::vector<std::uint8_t>> canonical_input() const override {
        return eawr::core::Result<std::vector<std::uint8_t>>::success({});
    }
    eawr::core::Result<net::CompletedTick> step() override {
        if (diverges_at && tick + 1 == diverges_at) history.push_back(0xDD);
        const auto input = history; // Immutable copied input, fixed logical partitions, disjoint staging.
        std::array<std::uint64_t, 8> staged{};
        auto ran = executor->execute(staged.size(), [&](std::size_t partition) {
            std::uint64_t digest = 1469598103934665603ULL;
            for (std::size_t index = partition; index < input.size(); index += staged.size())
                digest = (digest ^ input[index]) * 1099511628211ULL;
            staged[partition] = digest;
        });
        if (!ran) return eawr::core::Result<net::CompletedTick>::failure(ran.error());
        partition_digest = staged; // Ordered commit; the network never runs in a partition.
        ++tick;
        tick_hashes.push_back(state_hash());
        return eawr::core::Result<net::CompletedTick>::success({tick, tick_hashes.back()});
    }
    bool is_departure(const net::SeatInput& input) const override { return input.bytes.size() == 1 && input.bytes.front() == 0; }
};

void three_seat_online_start_barrier(std::vector<std::uint8_t> late_frame = {}) {
    // Match the viewer: online mesh policy is already configured during Start,
    // while departure encoding is installed only after setup transfers its core.
    constexpr net::PeerIndex count = 3;
    PairNetwork network(count);
    eawr::platform::ThreadWorkerAdapter executor(test_workers);
    std::vector<std::unique_ptr<PairTransport>> transports;
    std::vector<std::unique_ptr<net::DesyncMonitor>> monitors;
    std::vector<net::SetupSession> staged;
    auto selected = setup_test::offer();
    selected.setup = require(net::encode_skirmish_setup(setup_test::human_setup(count)));
    selected.seats = {{0, sim::SeatId{1}, 1}, {1, sim::SeatId{2}, 2}, {2, sim::SeatId{3}, 3}};
    selected.input_delay = 1; selected.final_tick_count = 4;
    net::SetupOptions options;
    options.auto_start = false; options.auto_accept = false;
    options.session.final_tick_count = selected.final_tick_count;
    options.session.mesh.emplace();
    for (net::PeerIndex peer = 0; peer < count; ++peer) {
        transports.push_back(std::make_unique<PairTransport>(network, peer));
        net::DesyncOptions monitor_options; monitor_options.input_delay = selected.input_delay;
        monitors.push_back(std::make_unique<net::DesyncMonitor>(*transports.back(), monitor_options));
        auto* monitor = monitors.back().get();
        net::SetupProviders provider;
        provider.monitor = monitor;
        provider.identify = [identity = selected.identity](const auto&) {
            return eawr::core::Result<sim::MatchAgreement>::success(identity);
        };
        provider.build = [&executor](const auto&) -> eawr::core::Result<std::unique_ptr<net::SessionAdapter>> {
            auto adapter = std::make_unique<CounterAdapter>(); adapter->executor = &executor;
            return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::move(adapter));
        };
        provider.tick_zero_agreed = [monitor] { return monitor->setup_agreed(); };
        provider.tick_zero_mismatch = [] { return std::optional<net::TickZeroMismatch>{}; };
        staged.push_back(peer == 0
            ? require(net::SetupSession::host(*transports.back(), selected, std::move(provider), options))
            : require(net::SetupSession::join(*transports.back(), std::move(provider), options)));
    }
    require(staged.front().start());
    bool ready{};
    for (unsigned round = 0; round < 100 && !ready; ++round) {
        ++network.round;
        for (auto& session : staged) {
            require(session.pump(network.round));
            if (session.phase() == net::SetupPhase::reviewing_offer) require(session.accept());
        }
        ready = std::all_of(staged.begin(), staged.end(), [](const auto& session) { return session.phase() == net::SetupPhase::ready; });
    }
    expect(ready, "three online seats complete Start with mesh policy before departure encoding is installed");
    std::vector<net::SetupResult> running;
    for (auto& session : staged) {
        running.push_back(require(session.take_result()));
        expect(running.back().adapter().completed_tick() == 0, "the Start barrier never advanced simulation");
        running.back().session().enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
    }
    if (!late_frame.empty()) {
        network.inbox[0].insert(network.inbox[0].begin(), {network.round, {2, std::move(late_frame)}});
        ++network.round;
        require(running.front().session().pump(network.round));
        expect(network.is_cut(0, 2) && !staged.front().refusal() && network.sent[{0, net::setup_refuse_kind}] == 0,
            "a late setup control or one player's refusal cannot re-close the gate or broadcast a setup refusal");
        return;
    }
    for (unsigned round = 0; round < 100; ++round) {
        ++network.round;
        for (auto& result : running) require(result.session().pump(network.round));
    }
    for (auto& result : running) {
        expect(result.adapter().completed_tick() == selected.final_tick_count, "all three seats advance after Start commits");
        expect(result.adapter().state_hash() == running.front().adapter().state_hash(), "the three online Start peers finish identically");
        std::string evidence;
        for (const auto& hash : static_cast<const CounterAdapter&>(result.adapter()).tick_hashes) evidence += hash + ",";
        worker_evidence.push_back(std::move(evidence));
    }
}

class SetupGate final : public net::SessionMonitor {
public:
    bool open{};
    bool needs_encoding(std::uint64_t, bool) const override { return false; }
    eawr::core::Result<void> record(std::uint64_t, std::string_view, std::span<const std::uint8_t>,
        std::span<const std::uint8_t>, bool) override { return eawr::core::Result<void>::success(); }
    eawr::core::Result<void> receive(const net::Received&) override { return eawr::core::Result<void>::success(); }
    eawr::core::Result<void> on_link_repair(net::PeerIndex, std::function<bool(net::PeerIndex)> = {}) override {
        return eawr::core::Result<void>::success();
    }
    bool may_step() const override { return open; }
};

void departure_encoding_remains_required_after_setup() {
    PairNetwork network(3);
    PairTransport transport(network, 0);
    CounterAdapter adapter;
    SetupGate gate;
    net::SessionOptions options; options.mesh.emplace();
    const std::vector<net::PeerSeat> seats{{sim::SeatId{1}, true}, {sim::SeatId{2}, true}, {sim::SeatId{3}, true}};
    auto session = require(net::LockstepSession::create(adapter, transport, seats, options, &gate));
    require(session.pump(0));
    expect(adapter.tick == 0, "a gated setup can pump tick zero before departure encoding is installed");
    gate.open = true;
    const auto opened = session.pump(1);
    expect(!opened && opened.error().code == net::mesh_errors::options, "opening the gate without a departure encoder still fails closed");

    CounterAdapter advanced;
    gate.open = false;
    auto past_zero = require(net::LockstepSession::create(advanced, transport, seats, options, &gate));
    advanced.tick = 1;
    const auto pumped = past_zero.pump(0);
    expect(!pumped && pumped.error().code == net::mesh_errors::options, "a gate cannot defer missing departure encoding after tick zero");
}

// #8892: a LOADED room's setup session starts at the checkpoint's tick. Its first tick is pumped behind the monitor gate before
// departure encoding is installed, exactly as a new room's tick zero is; one tick later, or with the gate open, it still fails closed.
void loaded_room_setup_pumps_before_departure_encoding() {
    PairNetwork network(3);
    PairTransport transport(network, 0);
    CounterAdapter adapter;
    adapter.tick = 137;
    SetupGate gate;
    net::SessionOptions options; options.mesh.emplace(); options.initial_tick = 137;
    const std::vector<net::PeerSeat> seats{{sim::SeatId{1}, true}, {sim::SeatId{2}, true}, {sim::SeatId{3}, true}};
    auto session = require(net::LockstepSession::create(adapter, transport, seats, options, &gate));
    require(session.pump(0));
    expect(adapter.tick == 137, "a gated loaded room pumps its first tick before departure encoding is installed (#8892)");
    gate.open = true;
    const auto opened = session.pump(1);
    expect(!opened && opened.error().code == net::mesh_errors::options, "opening the gate without a departure encoder still fails closed at the loaded tick");
    CounterAdapter advanced;
    advanced.tick = 137;
    gate.open = false;
    auto past_first = require(net::LockstepSession::create(advanced, transport, seats, options, &gate));
    advanced.tick = 138;
    const auto pumped = past_first.pump(0);
    expect(!pumped && pumped.error().code == net::mesh_errors::options, "a gate cannot defer missing departure encoding after the first tick of a loaded room");
}

struct Options {
    std::uint64_t input_delay{4}, final_tick{80};
    std::chrono::milliseconds grace{2000};
    unsigned rounds{1}; // one window: these cases end at the first deadline; the rolling windows are in mesh_cascade_tests
    bool adaptive{}, monitored{}, recovery{};
    std::function<std::optional<std::uint32_t>(net::PeerIndex self, net::PeerIndex remote)> rtt;
    std::uint64_t pump_every{1}; // rounds (fake milliseconds) between pumps: 33 is the 30 Hz game
    int lag_seat{-1};            // this seat pumps only every lag_every-th round: a slow machine
    std::uint64_t lag_every{1};
    std::uint64_t completeness_timeout{100'000}; // ms of a missing batch before an ordinary timeout departure starts
    unsigned slow_timeout_seats{0};              // these seats never time out on their own: they learn of timeout departures from the others
    int stall_seat{-1};                          // this seat stops pumping at stall_from (a frozen but still connected machine)
    std::uint64_t stall_from{0};
    bool deferred{true};
    bool evidence{};
    bool mesh{true};           // online room rules; off: the LAN rules
    bool campaign{};           // the galactic rules for a match that is down to two
    std::uint64_t victory{0};  // the battle is won at this tick, before final_tick: the seat stops playing but serves its last hashes
    std::vector<std::uint64_t> victories{}; // per seat, instead of victory: a desync can end the battle at different ticks (0: never)
    int second_lag_seat{-1};   // lags like lag_seat
};

// GCC 14 reports the std::function destructor inside the engaged-optional emplace of SessionOptions::adaptive_timing as
// maybe-uninitialized (a false positive: the optional starts empty); the identical assignment in lockstep_session_tests.cpp
// is not inlined the same way.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
struct Rig {
    Rig(unsigned count, Options settings) : network(count), setup(settings), executor(test_workers), adapters(count), failed(count), departures(count) {
        monitors.resize(count);
        for (auto& adapter : adapters) adapter.executor = &executor;
        std::vector<net::PeerSeat> seats;
        for (unsigned seat = 0; seat < count; ++seat) seats.push_back({sim::SeatId{seat + 1}, true});
        for (net::PeerIndex seat = 0; seat < count; ++seat) {
            transports.push_back(std::make_unique<PairTransport>(network, seat));
            net::SessionOptions options;
            options.input_delay = settings.input_delay; options.final_tick_count = settings.final_tick;
            options.completeness_timeout_ms = (settings.slow_timeout_seats >> seat) & 1U ? 100'000'000 : settings.completeness_timeout;
            net::MeshIncidentOptions mesh;
            mesh.repair_grace = settings.grace;
            mesh.rounds = settings.rounds;
            mesh.seal = eawr::testing::seal_of(seat);
            if (settings.rtt) mesh.rtt_ms = [&, seat](net::PeerIndex remote) { return setup.rtt(seat, remote); };
            if (settings.mesh) options.mesh = mesh;
            if (settings.campaign) options.unconfirmed_departure = net::UnconfirmedDeparture::host_continues;
            if (settings.adaptive) { options.non_lan = true; options.adaptive_timing.emplace(); } // host 0, broadband, link-stats RTT
            if (settings.recovery) {
                options.reconnect.emplace();
                options.reconnect->match_identity.fill(7);
                options.reconnect->setup = {1};
                options.reconnect->seat_tokens = setup_test::pair_keys(seat, count);
                options.resync.emplace();
                options.resync->rebuild = [](auto) {
                    return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::success({});
                };
            }
            if (settings.monitored) {
                net::DesyncOptions monitoring; monitoring.input_delay = settings.input_delay; monitoring.exchange_every = 10;
                monitoring.deferred_compare = settings.deferred; monitoring.share_evidence = settings.evidence;
                monitors[seat] = std::make_unique<net::DesyncMonitor>(*transports.back(), monitoring);
            }
            sessions.push_back(require(net::LockstepSession::create(adapters[seat], *transports.back(), seats, options, monitors[seat].get())));
            if (settings.recovery) sessions.back().enable_checkpoint_barrier({});
            sessions.back().enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
        }
    }
    ~Rig() {
        std::string receipt;
        for (std::size_t peer = 0; peer < adapters.size(); ++peer) {
            receipt += std::to_string(adapters[peer].tick) + ":" + adapters[peer].state_hash() + ":" + failed[peer] + ":";
            for (const auto& hash : adapters[peer].tick_hashes) receipt += hash + ",";
            receipt += ":";
            for (const auto& event : departures[peer]) receipt += std::to_string(event.key.tick) + "/"
                + std::to_string(event.key.seat.value) + "/" + std::to_string(static_cast<unsigned>(event.reason)) + ",";
            receipt += ";";
        }
        worker_evidence.push_back(std::move(receipt));
    }
    void round(std::uint64_t submit_until = ~0ULL) {
        ++now;
        network.round = now;
        if (now % setup.pump_every != 0) return;
        for (net::PeerIndex seat = 0; seat < sessions.size(); ++seat) {
            if (!failed[seat].empty()) continue;
            if ((static_cast<int>(seat) == setup.lag_seat || static_cast<int>(seat) == setup.second_lag_seat) && now % setup.lag_every != 0) continue;
            if (static_cast<int>(seat) == setup.stall_seat && now >= setup.stall_from) continue;
            const auto victory = setup.victories.empty() ? setup.victory : setup.victories[seat];
            if (victory && adapters[seat].tick >= victory) {
                // As the viewer does after a victory: only the final hash exchange still runs.
                while (auto frame = transports[seat]->poll()) {
                    if (frame->frame.empty() || (frame->frame.front() != net::desync_combined_kind && frame->frame.front() != net::desync_rows_kind
                        && frame->frame.front() != net::desync_evidence_kind)) continue;
                    if (auto received = monitors[seat]->receive(*frame); !received) { failed[seat] = received.error().code; break; }
                }
                continue;
            }
            if (adapters[seat].tick < submit_until && adapters[seat].tick + setup.input_delay < setup.final_tick && !sessions[seat].failure())
                static_cast<void>(sessions[seat].submit([](sim::SeatCommandKey key) {
                    return eawr::core::Result<std::vector<std::uint8_t>>::success({static_cast<std::uint8_t>(key.seat.value)});
                }));
            auto pumped = sessions[seat].pump(now);
            if (!pumped) { failed[seat] = pumped.error().code; continue; }
            for (const auto& event : pumped.value().departure_events) departures[seat].push_back(event);
            if (victory && adapters[seat].tick == victory)
                if (auto ended = monitors[seat]->finish(); !ended) failed[seat] = ended.error().code;
        }
    }
    template<class F> bool until(F predicate, std::uint64_t budget) {
        const auto end = now + budget;
        while (now < end) { if (predicate()) return true; round(); }
        return predicate();
    }
    PairNetwork network;
    Options setup;
    std::uint64_t now{};
    eawr::platform::ThreadWorkerAdapter executor;
    std::vector<CounterAdapter> adapters;
    std::vector<std::unique_ptr<PairTransport>> transports;
    std::vector<std::unique_ptr<net::DesyncMonitor>> monitors;
    std::vector<net::LockstepSession> sessions;
    std::vector<std::string> failed;
    std::vector<std::vector<net::DepartureEvent>> departures;
};
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

void partitioned_pair_loss() {
    // Seats a<b<c<d: pairs ab, ac, bc are lost mid-battle. d is the only all-open seat and decides; a and d continue,
    // run the existing departure protocol for b then c with the pair-loss reason and finish the match identically.
    Rig rig(4, {});
    while (rig.now < 30) rig.round();
    const auto at_cut = rig.adapters[3].tick;
    expect(at_cut > 5 && at_cut < 60, "the cut lands mid-battle");
    rig.network.cut(0, 1); rig.network.cut(0, 2); rig.network.cut(1, 2);
    expect(rig.until([&] { return rig.adapters[0].tick == 80 && rig.adapters[3].tick == 80; }, 90'000),
        "the survivors finish the match after the agreed departures");
    expect(rig.failed[0].empty() && rig.failed[3].empty(), "survivors never failed: " + rig.failed[0] + rig.failed[3]);
    for (const auto seat : {1U, 2U})
        expect(rig.failed[seat] == net::mesh_errors::left, "a removed seat leaves with the pair-loss reason: " + rig.failed[seat]);
    expect(rig.adapters[0].state_hash() == rig.adapters[3].state_hash(), "survivor tick hashes are equal");
    for (const auto seat : {0U, 3U}) {
        expect(rig.departures[seat].size() == 2, "each survivor reports both departures");
        if (rig.departures[seat].size() == 2) {
            expect(rig.departures[seat][0].reason == net::DepartureReason::pair_loss && rig.departures[seat][1].reason == net::DepartureReason::pair_loss,
                "the departures carry the pair-loss reason");
            expect((rig.departures[seat][0].key.seat == sim::SeatId{2} && rig.departures[seat][1].key.seat == sim::SeatId{3})
                || (rig.departures[seat][0].key.seat == sim::SeatId{3} && rig.departures[seat][1].key.seat == sim::SeatId{2}),
                "b and c are the removed seats");
        }
        const auto& results = rig.sessions[seat].mesh_results();
        expect(results.size() == 1 && results.front().removed == 0b0110 && results.front().survivors == 0b1001,
            "the session keeps the incident result for the notice");
        expect(!rig.sessions[seat].mesh_running(), "the incident settled once both departures were agreed");
    }
    expect(rig.departures[0] == rig.departures[3], "both survivors agree every cutoff tick");
}

void no_decider_ends_the_match() {
    Rig rig(4, {});
    while (rig.now < 30) rig.round();
    rig.network.cut(0, 1); rig.network.cut(2, 3);
    rig.until([&] { return false; }, 1'000);
    std::array<std::uint64_t, 4> stalled{};
    for (unsigned seat = 0; seat < 4; ++seat) stalled[seat] = rig.adapters[seat].tick;
    rig.until([&] { return false; }, 40'000);
    for (unsigned seat = 0; seat < 4; ++seat) {
        expect(rig.failed[seat] == net::mesh_errors::no_majority, "every seat leaves with 'nobody could decide': " + rig.failed[seat]);
        expect(rig.adapters[seat].tick == stalled[seat] && rig.adapters[seat].tick < 80, "nobody steps past the stall tick");
        expect(rig.departures[seat].empty(), "no departure was agreed");
    }
}

const auto quit_command = [](sim::SeatCommandKey) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); };

void mesh_quit_during_late_proposal(unsigned count, unsigned quit_tick, unsigned delay_ms, unsigned close_ms) {
    Options settings;
    settings.adaptive = true;
    settings.final_tick = 260;
    settings.pump_every = 33;
    settings.rtt = [](auto, auto) -> std::optional<std::uint32_t> { return 300; };
    Rig rig(count, settings);
    const net::PeerIndex quitter = count - 1;
    const auto name = std::to_string(count) + " seats, quit at " + std::to_string(quit_tick)
        + ", proposal delay " + std::to_string(delay_ms) + " ms, close after " + std::to_string(close_ms) + " ms";
    bool delayed{};
    rig.network.fault = [&](auto from, auto to, auto bytes) {
        eawr::testing::FakeDelivery delivery;
        if (from == 0 && to == 1 && !bytes.empty() && bytes.front() == net::timing_proposal_kind) {
            delivery.ordered_delay = delay_ms;
            delayed = true;
        }
        return delivery;
    };
    expect(rig.until([&] { return rig.adapters[quitter].tick == quit_tick; }, 10'000), name + " reaches quit tick");
    const auto key = require(rig.sessions[quitter].submit(quit_command));
    // Measure the close from execution, after the input delay, not from submission.
    expect(rig.until([&] { return !rig.departures[quitter].empty(); }, 10'000), name + " executes the quit");
    const auto close_at = rig.now + close_ms;
    while (rig.now < close_at) rig.round();
    rig.network.isolate(quitter);
    rig.until([&] {
        for (net::PeerIndex seat = 0; seat < quitter; ++seat)
            if (rig.adapters[seat].tick != settings.final_tick && rig.failed[seat].empty()) return false;
        return true;
    }, 20'000);
    expect(delayed, name + " delays the host proposal to seat 1");
    for (net::PeerIndex seat = 0; seat < quitter; ++seat) {
        const auto label = name + ", survivor " + std::to_string(seat);
        expect(rig.failed[seat].empty() && rig.adapters[seat].tick == settings.final_tick,
            label + " finishes without failure " + rig.failed[seat]);
        expect(rig.departures[seat].size() == 1 && rig.departures[seat].front().key == key
            && rig.departures[seat].front().reason == net::DepartureReason::quit, label + " executes only the original quit");
        expect(rig.adapters[seat].tick_hashes == rig.adapters[0].tick_hashes, label + " agrees at every tick");
        expect(rig.sessions[seat].input_delay() == net::adaptive_input_delay(300), label + " applies the new delay");
        expect(rig.sessions[seat].mesh_results().empty() && !rig.sessions[seat].mesh_running(), label + " has no mesh incident");
        for (net::PeerIndex other = seat + 1; other < quitter; ++other)
            expect(!rig.network.is_cut(seat, other), label + " stays linked to seat " + std::to_string(other));
    }
}

void ordinary_quit_never_starts_an_incident(unsigned count) {
    // The quitter executes its quit tick and its transport closes while one survivor still lags behind that tick. The lagging
    // seat has the quitter's sealed quit already, so the closed link is an ordinary departure, not a pair loss: no incident
    // starts and nobody leaves (a shared active set, not each seat's own bookkeeping).
    Options settings;
    settings.lag_seat = static_cast<int>(count) - 2; settings.lag_every = 9;
    Rig rig(count, settings);
    const net::PeerIndex quitter = count - 1;
    while (rig.now < 30) rig.round();
    static_cast<void>(rig.sessions[quitter].submit(quit_command));
    bool closed{};
    const auto survivors_done = [&] {
        for (net::PeerIndex seat = 0; seat < quitter; ++seat) if (rig.adapters[seat].tick != 80) return false;
        return true;
    };
    rig.until([&] {
        if (!closed && !rig.departures[quitter].empty()) { closed = true; rig.network.isolate(quitter); }
        return survivors_done();
    }, 600'000);
    expect(closed, "the quitter executed its quit tick: " + std::to_string(count) + " seats");
    expect(survivors_done(), "all survivors finish after the ordinary quit: " + std::to_string(count) + " seats");
    for (net::PeerIndex seat = 0; seat < quitter; ++seat) {
        expect(rig.failed[seat].empty(), "survivor " + std::to_string(seat) + " of " + std::to_string(count) + " finishes: " + rig.failed[seat]);
        expect(rig.sessions[seat].mesh_results().empty() && !rig.sessions[seat].mesh_running(), "an ordinary quit starts no pair-loss incident");
        expect(rig.departures[seat].size() == 1 && rig.departures[seat].front().reason == net::DepartureReason::quit
            && rig.departures[seat].front().key.seat == sim::SeatId{quitter + 1}, "the departure is the quit, not a pair loss");
        expect(rig.adapters[seat].state_hash() == rig.adapters[0].state_hash(), "survivor tick hashes are equal");
    }
}

void ordinary_timeout_ends_without_an_invented_departure() {
    // Application silence is not a confirmed pair-loss decision, even on a healthy mesh.
    Options settings;
    settings.completeness_timeout = 3'000; settings.stall_seat = 3; settings.stall_from = 30;
    Rig rig(4, settings);
    expect(rig.until([&] { return !rig.failed[0].empty() && !rig.failed[1].empty() && !rig.failed[2].empty(); }, 200'000),
        "all still-running seats reach their bounded connection-loss deadline");
    for (const net::PeerIndex seat : {0U, 1U, 2U}) {
        expect(rig.failed[seat] == net::session_errors::stalled, "application timeout is connection loss on every running seat");
        expect(rig.departures[seat].empty() && rig.adapters[seat].tick < 80,
            "unconfirmed application silence cannot manufacture a removed seat or let the match finish");
    }
}

// Cut pairs in the middle of a match; `survivors` finish it identically and every `leavers` seat ends with exactly its code.
void cut_scenario(const std::string& label, unsigned count, const std::vector<std::pair<unsigned, unsigned>>& cuts,
        const std::vector<unsigned>& survivors, const std::vector<std::pair<unsigned, std::string_view>>& leavers) {
    Rig rig(count, {});
    while (rig.now < 30) rig.round();
    for (const auto& [a, b] : cuts) rig.network.cut(a, b);
    const auto done = [&] {
        for (const auto seat : survivors) if (rig.adapters[seat].tick != 80) return false;
        for (const auto& [seat, code] : leavers) if (rig.failed[seat].empty()) return false;
        return true;
    };
    expect(rig.until(done, 200'000), label + ": the survivors finish and the removed seats end");
    for (const auto seat : survivors) {
        expect(rig.failed[seat].empty(), label + ": survivor " + std::to_string(seat) + " never fails: " + rig.failed[seat]);
        expect(rig.adapters[seat].state_hash() == rig.adapters[survivors.front()].state_hash(), label + ": survivor hashes are equal");
        std::set<std::uint32_t> gone;
        for (const auto& event : rig.departures[seat]) {
            expect(event.reason == net::DepartureReason::pair_loss, label + ": the departures carry the pair-loss reason");
            gone.insert(event.key.seat.value);
        }
        std::set<std::uint32_t> expected;
        for (const auto& [seat_index, code] : leavers) { static_cast<void>(code); expected.insert(seat_index + 1); }
        expect(gone == expected, label + ": exactly the removed seats departed at survivor " + std::to_string(seat));
        expect(rig.sessions[seat].mesh_results().size() == 1, label + ": one incident");
    }
    for (const auto& [seat, code] : leavers) expect(rig.failed[seat] == code, label + ": seat " + std::to_string(seat) + " ends with " + std::string(code) + ", got " + rig.failed[seat]);
}

void decider_loss_ends_the_match() {
    // The only all-open seat (d) decides, collects a pledge and drops before it can confirm. Nobody may continue on a private
    // survivor set and nobody may hang: every seat ends with a typed reason inside the agreed windows.
    Rig rig(4, {});
    while (rig.now < 30) rig.round();
    bool dropped{};
    unsigned pledges{};
    rig.network.on_send = [&](net::PeerIndex, net::PeerIndex to, std::span<const std::uint8_t> frame) {
        // The decider dies as the last of the three pledges is sent: every seat accepted and pledged, nobody gets a confirmation.
        if (!dropped && frame.front() == net::mesh_pledge_kind && to == 3 && ++pledges == 3) { dropped = true; rig.network.isolate(3); }
    };
    rig.network.cut(0, 1); rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.until([&] { return std::all_of(rig.failed.begin(), rig.failed.end(), [](const auto& code) { return !code.empty(); }); }, 120'000);
    expect(dropped, "the decider was reached by a pledge and then dropped");
    for (unsigned seat = 0; seat < 4; ++seat) {
        // Seats a, b and c accepted d's proposal (victims b and c included) and none received a confirmation: the exact reason
        // is "the decision did not complete", never "removed" (that is for a seat a confirmation named).
        if (seat < 3) expect(rig.failed[seat] == net::mesh_errors::no_decision, "seat " + std::to_string(seat) + " ends with 1781, not a hang: " + rig.failed[seat]);
        else expect(!rig.failed[seat].empty(), "the isolated decider ends too: " + rig.failed[seat]);
        expect(rig.adapters[seat].tick < 80 && rig.departures[seat].empty(), "nobody continues or agrees a departure without a confirmation");
    }
}

void damaged_messages_close_only_the_sender() {
    // Cutting 0--2 leaves 1 as the decider. The agreed survivors are 0 and 1.
    Options options;
    options.monitored = options.adaptive = options.recovery = true;
    options.pump_every = 25;
    options.final_tick = 40;
    using Bytes = std::vector<std::uint8_t>;
    const auto run = [&](const std::string& label, auto make_frame) {
        Rig rig(3, options);
        expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 2'000), label + " reaches live play");
        // Put it ahead of the next sealed batch, on the authenticated stream of seat 2.
        const auto next = rig.sessions[0].received_through(2);
        auto& inbox = rig.network.inbox[0];
        inbox.insert(inbox.begin(), {rig.now, {2, make_frame(next)}});
        expect(rig.until([&] { return rig.adapters[0].tick == options.final_tick
            && rig.adapters[1].tick == options.final_tick; }, 60'000), label + " survivors finish " + rig.failed[0] + " " + rig.failed[1]);
        expect(rig.network.failed_repairs.size() == 1 && rig.network.failed_repairs.contains({0, 2}),
            label + " only the offending link was rejected");
        expect(rig.network.sent[{0, net::session_abort_kind}] == 0 && rig.network.sent[{0, net::resync_abort_kind}] == 0,
            label + " no abort was announced");
        for (const auto seat : {0U, 1U}) {
            const auto& events = rig.departures[seat];
            expect(rig.failed[seat].empty() && events.size() == 1 && events.front().key.seat == sim::SeatId{3}
                && events.front().reason == net::DepartureReason::pair_loss, label + " sender leaves by agreement");
        }
        expect(rig.adapters[0].tick_hashes == rig.adapters[1].tick_hashes, label + " survivors agree at every tick");
    };
    for (const auto kind : {net::sealed_batch_kind, net::session_abort_kind, net::busy_notice_kind,
            net::desync_combined_kind, net::desync_rows_kind, net::desync_evidence_kind,
            net::departure_proposal_kind, net::departure_recovery_kind, net::departure_ready_kind, net::departure_ack_kind,
            net::timing_proposal_kind, net::timing_ready_kind, net::resync_vote_kind, net::resync_offer_kind,
            net::resync_chunk_kind, net::resync_proof_kind, net::resync_ready_kind, net::resync_abort_kind,
            net::rejoin_hello_kind, net::rejoin_offer_kind, net::rejoin_chunk_kind, net::rejoin_barrier_kind,
            net::rejoin_proof_kind, net::rejoin_ready_kind, net::rejoin_resume_kind, net::rejoin_expire_kind,
            net::mesh_report_kind, net::mesh_proposal_kind, net::mesh_pledge_kind, net::mesh_confirm_kind,
            net::checkpoint_drain_kind, net::checkpoint_cutoff_kind, net::checkpoint_proof_kind, net::checkpoint_release_kind,
            std::uint8_t{255}})
        run("truncated kind " + std::to_string(kind), [kind](auto) { return Bytes{kind}; });
    run("empty message", [](auto) { return Bytes{}; });
    run("false sender", [](auto tick) { return require(net::encode_batch({1, tick, tick, {}})); });
    run("contradictory duplicate", [](auto) { return require(net::encode_batch({2, 0, 0, {{{0, {3}, 0}, {3}}}})); });
    for (const auto bad : {std::uint8_t{98}, std::uint8_t{99}})
        run("invalid input after quit " + std::to_string(bad), [bad](auto tick) {
            return require(net::encode_batch({2, tick, tick, {{{tick, {3}, 100}, {0}}, {{tick, {3}, 101}, {bad}}}}));
        });
}

void local_failures_still_abort() {
    for (const auto code : {net::session_errors::simulation, net::session_errors::admission}) {
        Rig rig(3, {});
        while (rig.now < 10) rig.round();
        rig.adapters[2].install_error = code;
        for (unsigned round = 0; round < 4; ++round) rig.round();
        expect(rig.failed[2] == code && rig.network.sent[{2, net::session_abort_kind}] == 2, "local refusal reaches both peers");
        for (const auto seat : {0U, 1U})
            expect(rig.failed[seat] == code && rig.sessions[seat].abort_from() == 2 && !rig.network.sent[{seat, net::session_abort_kind}],
                "a valid abort ends the peer session without echo");
    }
}

void pair_loss_proposal_needs_a_decision() {
    // A survivor-style proposal for a seat nobody removed: held back, then refused when no decision ever arrives.
    Rig rig(3, {});
    while (rig.now < 30) rig.round();
    std::vector<std::uint8_t> frame{net::departure_proposal_kind, 2, 0, 0, 0, static_cast<std::uint8_t>(net::DepartureReason::pair_loss)};
    for (unsigned i = 0; i < 8; ++i) frame.push_back(0);
    rig.network.deliver(1, 0, frame);
    rig.until([&] { return false; }, 5'000);
    expect(rig.failed[0].empty(), "an early pair-loss proposal waits for the decision instead of failing at once");
    expect(rig.until([&] { return rig.network.is_cut(0, 1); }, 60'000) && rig.failed[0].empty()
        && !rig.network.is_cut(0, 2), "an unconfirmed proposal expires against its sender alone");
    // A proposal against ourselves or with an unknown reason is malformed at once.
    Rig other(3, {});
    while (other.now < 30) other.round();
    std::vector<std::uint8_t> bad{net::departure_proposal_kind, 0, 0, 0, 0, 3};
    for (unsigned i = 0; i < 8; ++i) bad.push_back(0);
    other.network.deliver(1, 0, bad);
    expect(other.until([&] { return other.network.is_cut(0, 1); }, 1'000) && other.failed[0].empty(),
        "a proposal naming the receiver closes its sender");
}

std::uint32_t model_worst(const std::function<std::uint32_t(unsigned, unsigned)>& claim, unsigned count) {
    std::uint32_t worst{};
    for (unsigned a = 0; a < count; ++a) for (unsigned b = a + 1; b < count; ++b)
        worst = std::max(worst, a == 0 ? claim(0, b) : std::min(claim(a, b), claim(b, a)));
    return worst;
}

void host_timing_takes_the_per_pair_minimum() {
    constexpr unsigned count = 4;
    const std::uint32_t truth[count][count] = {{0, 40, 80, 60}, {40, 0, 100, 300}, {80, 100, 0, 90}, {60, 300, 90, 0}};
    for (const unsigned liar : {0U, 1U, 2U}) { // none, seat 3 claims a huge RTT, seat 3 claims none
        const auto claim = [&](unsigned from, unsigned to) -> std::uint32_t {
            if (from == 3 && liar == 1) return 5000;
            if (from == 3 && liar == 2) return 1;
            return truth[from][to];
        };
        Options settings;
        settings.adaptive = true; settings.final_tick = 420; settings.pump_every = 33;
        settings.rtt = [&](net::PeerIndex self, net::PeerIndex remote) -> std::optional<std::uint32_t> { return claim(self, remote); };
        Rig rig(count, settings);
        while (rig.now < 33 * 480) rig.round();
        const auto expected = net::adaptive_input_delay(model_worst(claim, count));
        for (unsigned seat = 0; seat < count; ++seat) {
            expect(rig.failed[seat].empty(), "adaptive mesh run stays healthy: " + rig.failed[seat]);
            expect(rig.sessions[seat].input_delay() == expected, "liar mode " + std::to_string(liar) + " seat " + std::to_string(seat)
                + ": delay " + std::to_string(rig.sessions[seat].input_delay()) + " vs " + std::to_string(expected));
        }
        if (liar == 0) expect(expected == 6, "the honest numbers move the delay off its start (6 for a 300 ms worst pair)");
        if (liar == 1) expect(expected == 6, "a seat inflating its claims cannot raise the delay (the other end of each pair says otherwise)");
    }
}

void repaired_pair_replays_its_own_tail() {
    Rig rig(4, {});
    while (rig.now < 30) rig.round();
    rig.network.cut(0, 1);
    while (rig.now < 500) rig.round();
    std::array<std::uint64_t, 4> stalled{};
    for (unsigned seat = 0; seat < 4; ++seat) stalled[seat] = rig.adapters[seat].tick;
    rig.network.heal(0, 1);
    while (rig.now < 1000) rig.round();
    for (unsigned seat = 0; seat < 4; ++seat)
        expect(rig.adapters[seat].tick == stalled[seat], "an open repaired pair cannot bypass the restoration confirmation");
    expect(rig.until([&] { return rig.adapters[0].tick == 80 && rig.adapters[1].tick == 80
        && rig.adapters[2].tick == 80 && rig.adapters[3].tick == 80; }, 15'000), "authenticated replacement tail fills every sealed gap");
    for (unsigned seat = 0; seat < 4; ++seat) {
        expect(rig.failed[seat].empty(), "repair has no stream-gap/fatal-send error: " + rig.failed[seat]);
        expect(rig.departures[seat].empty(), "restored pairs cause no departure");
        expect(rig.adapters[seat].state_hash() == rig.adapters[0].state_hash(), "repaired peers end at equal hashes");
    }
}
void bounded_tail_overflow_uses_departure() {
    Rig rig(3, {});
    for (auto& adapter : rig.adapters) adapter.budget_mode = true;
    std::optional<std::uint64_t> last_large_tick;
    while (rig.now < 25) {
        if (rig.now < 16 && (!last_large_tick || rig.adapters[0].tick + rig.setup.input_delay > *last_large_tick)) {
            const auto key = require(rig.sessions[0].submit([](sim::SeatCommandKey) {
                return eawr::core::Result<std::vector<std::uint8_t>>::success(std::vector<std::uint8_t>(900'000, 1));
            }));
            last_large_tick = key.tick;
        }
        rig.round(0);
    }
    rig.network.cut(0, 1);
    while (rig.now < 500) rig.round();
    rig.network.heal(0, 1);
    expect(rig.until([&] { return rig.adapters[0].tick == 80 && rig.adapters[2].tick == 80; }, 70'000),
        "a replacement whose tail exceeded the cap ends in agreed departure");
    expect(rig.network.failed_repairs[{0, 1}] == 1794, "tail overflow closes the candidate with its typed reason");
    expect(rig.failed[0].empty() && rig.failed[2].empty() && rig.failed[1] == net::mesh_errors::left,
        "the bounded-tail fallback keeps the agreed survivors and removes the later seat");
}

void late_noticing_send_failure_uses_the_mesh(bool monitored = false) {
    Options options; options.monitored = monitored;
    Rig rig(3, options);
    while (rig.now < 30) rig.round();
    rig.network.cut(0, 1, 0, 100'000'000);
    expect(rig.until([&] { return !rig.failed[1].empty(); }, 70'000), "the late-noticing seat reaches a typed decision");
    expect(rig.until([&] {
        for (unsigned peer = 0; peer < 3; ++peer) if (rig.failed[peer].empty() && rig.adapters[peer].tick != 80) return false;
        return true;
    }, 30'000), "every late-noticing seat reaches a terminal outcome");
    std::vector<unsigned> survivors;
    for (unsigned peer = 0; peer < 3; ++peer) if (rig.failed[peer].empty()) survivors.push_back(peer);
    expect(survivors.empty() || survivors.size() >= 2, "a continuing late-noticing clique has at least two seats");
    for (const auto peer : survivors)
        expect(rig.adapters[peer].state_hash() == rig.adapters[survivors.front()].state_hash(), "late-noticing survivors have equal hashes");
    for (const auto& code : rig.failed) expect(code.empty() || code == net::mesh_errors::left
        || code == net::mesh_errors::no_majority || code == net::mesh_errors::no_decision,
        "late-noticing sends end in a typed mesh decision: " + code);
}
void repaired_pair_preserves_an_ordinary_quit() {
    Rig rig(4, {});
    while (rig.now < 30) rig.round();
    const auto quit = require(rig.sessions[3].submit([](sim::SeatCommandKey) {
        return eawr::core::Result<std::vector<std::uint8_t>>::success({0});
    }));
    rig.round(); rig.network.cut(0, 1);
    expect(rig.until([&] { return rig.adapters[3].tick > quit.tick; }, 100), "quitter executes before its close");
    rig.network.isolate(3);
    while (rig.now < 500) rig.round();
    rig.network.heal(0, 1);
    expect(rig.until([&] { return rig.adapters[0].tick == 80 && rig.adapters[1].tick == 80 && rig.adapters[2].tick == 80; }, 60'000),
        "lost ordinary-departure controls are restored over the repaired pair");
    for (const unsigned seat : {0U, 1U, 2U}) {
        expect(rig.failed[seat].empty(), "ordinary-quit repair never fails: " + rig.failed[seat]);
        expect(rig.departures[seat].size() == 1 && rig.departures[seat].front().reason == net::DepartureReason::quit,
            "only the original quitter departs after a successful pair repair");
        expect(rig.adapters[seat].state_hash() == rig.adapters[0].state_hash(), "quit and repair preserve equal hashes");
    }
}
void repaired_pair_preserves_pending_timing() {
    Options options; options.adaptive = true; options.final_tick = 420; options.pump_every = 33;
    options.rtt = [](net::PeerIndex, net::PeerIndex) -> std::optional<std::uint32_t> { return 300; };
    Rig rig(3, options);
    std::optional<std::uint64_t> cut_at;
    rig.network.on_send = [&](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) {
        if (!cut_at && from == 0 && to == 1 && !frame.empty() && frame.front() == net::timing_proposal_kind) {
            cut_at = rig.now; rig.network.cut(0, 1);
        }
    };
    bool healed = false;
    while (rig.now < 70'000 && (rig.adapters[0].tick != 420 || rig.adapters[1].tick != 420 || rig.adapters[2].tick != 420)) {
        if (cut_at && !healed && rig.now >= *cut_at + 500) { rig.network.heal(0, 1); healed = true; }
        rig.round();
    }
    expect(cut_at && healed, "the repair crosses an in-flight timing proposal");
    for (const unsigned seat : {0U, 1U, 2U}) {
        expect(rig.failed[seat].empty() && rig.adapters[seat].tick == 420, "pending timing survives repair: " + rig.failed[seat]);
        expect(rig.sessions[seat].input_delay() == rig.sessions[0].input_delay(), "repaired peers agree the adaptive delay");
        expect(rig.adapters[seat].state_hash() == rig.adapters[0].state_hash(), "repaired timing retains equal final hashes");
    }
}

void settled_vote_replay_requires_an_exact_vote() {
    for (const bool replacement : {false, true}) {
        Rig rig(3, {});
        // A pre-battle grant already used generation two; that alone is not a repair.
        rig.network.generations[{0, 1}] = rig.network.generations[{1, 0}] = 1;
        while (rig.now < 30) rig.round();
        std::vector<std::uint8_t> proposal;
        rig.network.on_send = [&](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) {
            if (from == 1 && to == 0 && !frame.empty() && frame.front() == net::departure_proposal_kind)
                proposal.assign(frame.begin(), frame.end());
        };
        rig.network.isolate(2);
        expect(rig.until([&] { return rig.adapters[0].tick == 80 && rig.adapters[1].tick == 80; }, 70'000), "the original departure settles");
        expect(proposal.size() == 14, "the settled voter proposal was captured");
        if (proposal.size() != 14) return;
        if (replacement) {
            rig.network.heal(0, 1); rig.round();
            rig.network.deliver(1, 0, proposal);
            for (unsigned round = 0; round < 5; ++round) rig.round();
            expect(rig.failed[0].empty(), "a replacement accepts the identical settled proposal");
        }
        proposal[6] ^= 1; // A different, still bounded receive frontier.
        rig.network.deliver(1, 0, proposal);
        expect(rig.until([&] { return rig.network.is_cut(0, 1); }, 20) && rig.failed[0].empty(),
            "a changed vote closes the sender even after repair and leaves the completed match intact");
    }
}

void unsupported_monitor_fails_before_play() {
    class Unsupported final : public net::SessionMonitor {
    public:
        bool needs_encoding(std::uint64_t, bool) const override { return false; }
        eawr::core::Result<void> record(std::uint64_t, std::string_view, std::span<const std::uint8_t>, std::span<const std::uint8_t>, bool) override {
            return eawr::core::Result<void>::success();
        }
        eawr::core::Result<void> receive(const net::Received&) override { return eawr::core::Result<void>::success(); }
        bool may_step() const override { return true; }
    } monitor;
    CounterAdapter adapter;
    PairNetwork network(3); PairTransport transport(network, 0);
    net::SessionOptions options; options.mesh.emplace();
    const auto result = net::LockstepSession::create(adapter, transport,
        {{sim::SeatId{1}, true}, {sim::SeatId{2}, true}, {sim::SeatId{3}, true}}, options, &monitor);
    expect(!result && result.error().code == "EAWR-NET-1790", "a monitor wrapper missing repair support fails before tick zero");
}

void confirmed_departure_keeps_its_timeout() {
    Options options; options.completeness_timeout = 2000;
    Rig rig(3, options);
    while (rig.now < 30) rig.round();
    rig.network.cut(0, 1);
    bool stopped = false;
    rig.network.on_send = [&](auto, auto, std::span<const std::uint8_t> frame) {
        if (!stopped && !frame.empty() && frame.front() == net::departure_proposal_kind) {
            stopped = true; rig.setup.stall_seat = 2; rig.setup.stall_from = rig.now;
        }
    };
    rig.until([&] { return rig.failed[0] == net::departure_errors::timeout; }, 60'000);
    expect(stopped && rig.failed[0] == net::departure_errors::timeout,
        "a confirmed pair-loss departure still has a bounded settlement timeout");
}

void ordinary_departure_waits_for_the_incident() {
    Options options; options.grace = std::chrono::seconds(35); options.completeness_timeout = 30'000;
    Rig rig(4, options);
    while (rig.now < 30) rig.round();
    // The quitter's sealed batch reaches everyone before an unrelated pair dies.
    const auto quit = require(rig.sessions[3].submit([](sim::SeatCommandKey) {
        return eawr::core::Result<std::vector<std::uint8_t>>::success({0});
    }));
    rig.round(); rig.network.cut(0, 1);
    expect(rig.until([&] { return rig.adapters[3].tick > quit.tick; }, 100), "the quitter executes its already sealed quit");
    rig.network.isolate(3);
    rig.until([&] { return rig.adapters[0].tick == 80 && rig.adapters[2].tick == 80; }, 65'000);
    for (const auto& code : rig.failed) expect(code != net::departure_errors::timeout,
        "an ordinary departure never races the incident grace: " + code);
    expect(rig.adapters[0].tick == 80 && rig.adapters[2].tick == 80,
        "ordinary departure and pair-loss departure both settle at the surviving clique");
    expect(rig.adapters[0].state_hash() == rig.adapters[2].state_hash(), "overlapping departure survivors agree their final state");
}

void host_loss_freezes_timing() {
    Options settings;
    settings.adaptive = true; settings.final_tick = 420; settings.pump_every = 33;
    // A worst pair that would move the delay if anyone proposed; only the host proposes.
    settings.rtt = [](net::PeerIndex, net::PeerIndex) -> std::optional<std::uint32_t> { return 300; };
    Rig rig(4, settings);
    // The host quits early in the match (byte 0 is the synthetic quit of this adapter): an ordinary agreed departure.
    while (rig.now < 33 * 30) rig.round();
    static_cast<void>(rig.sessions[0].submit([](sim::SeatCommandKey) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); }));
    while (rig.now < 33 * 480) rig.round();
    for (const net::PeerIndex seat : {1U, 2U, 3U}) {
        expect(rig.failed[seat].empty(), "survivors stay healthy after the host leaves: " + rig.failed[seat]);
        expect(rig.sessions[seat].timing_frozen(), "with the host departed, timing freezes at the last agreed delay");
        expect(rig.sessions[seat].input_delay() == 4, "no delay change after the host left");
        expect(rig.adapters[seat].tick == 420, "play continues without a host");
    }
}

// Seat 2 sends the offending message, seat 0 receives it, and seat 1 is honest.
using Frame = std::vector<std::uint8_t>;
void number(Frame& frame, std::uint64_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) frame.push_back(static_cast<std::uint8_t>(value >> (8U * i)));
}
void hashes(Frame& frame, unsigned count) { for (unsigned i = 0; i < 64U * count; ++i) frame.push_back('a'); }
void inject(Rig& rig, net::PeerIndex from, net::PeerIndex to, const std::vector<Frame>& frames) {
    auto& inbox = rig.network.inbox[to];
    std::vector<PairNetwork::Entry> entries;
    for (const auto& frame : frames) entries.push_back({rig.now, {from, frame}});
    inbox.insert(inbox.begin(), entries.begin(), entries.end());
}
void report(const std::string& name, Rig& rig) {
    std::cout << name << ": now " << rig.now;
    for (std::size_t seat = 0; seat < rig.adapters.size(); ++seat)
        std::cout << " | seat " << seat << " tick " << rig.adapters[seat].tick << " failed [" << rig.failed[seat] << "] "
            << (rig.sessions[seat].failure() ? rig.sessions[seat].failure()->message : std::string{});
    std::cout << " | cut 0-1 " << rig.network.is_cut(0, 1) << " 0-2 " << rig.network.is_cut(0, 2) << " 1-2 " << rig.network.is_cut(1, 2)
        << " | rejected by 0:";
    for (const auto& [pair, code] : rig.network.failed_repairs) if (pair.first == 0) std::cout << ' ' << pair.second << '/' << code;
    std::cout << std::endl;
}
Options attack_options() {
    Options options;
    options.monitored = true; options.pump_every = 25; options.final_tick = 60;
    return options;
}
void sender_only(const std::string& name, Rig& rig) {
    report(name, rig);
    expect(rig.failed[0].empty() && rig.failed[1].empty(), name + ": the receiver and the honest seat play on");
    expect(!rig.network.is_cut(0, 1), name + ": the honest pair stays");
    expect(!rig.network.sent[{0, net::session_abort_kind}] && !rig.network.sent[{0, net::resync_abort_kind}],
        name + ": the receiver announced no abort");
}
void survivors_finish(const std::string& name, Rig& rig) {
    expect(rig.until([&] { return rig.adapters[0].tick == rig.setup.final_tick
        && rig.adapters[1].tick == rig.setup.final_tick; }, 60'000), name + ": the honest pair finishes");
    sender_only(name, rig);
    expect(rig.network.failed_repairs.contains({0, 2}), name + ": receiver rejected the sender");
    expect(rig.adapters[0].tick_hashes == rig.adapters[1].tick_hashes, name + ": survivor hashes agree");
}
void repaired_link_during_refusal() {
    Rig rig(3, attack_options());
    expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), "live play before refusal");
    inject(rig, 2, 0, {{net::sealed_batch_kind}}); // truncated batch
    expect(rig.until([&] { return rig.network.is_cut(0, 2); }, 1'000), "receiver refuses the damaged batch");
    expect(rig.departures[0].empty() && rig.departures[1].empty(), "repair precedes removal");
    rig.network.heal(0, 2);
    expect(rig.until([&] { return std::all_of(rig.adapters.begin(), rig.adapters.end(),
        [&](const auto& adapter) { return adapter.tick == rig.setup.final_tick; }); }, 60'000),
        "all three seats finish after the refused link is repaired");
    for (unsigned seat : {0U, 1U, 2U}) {
        expect(rig.failed[seat].empty(), "repair during refusal keeps the seat in play: " + rig.failed[seat]);
        expect(rig.departures[seat].empty(), "early repair cancels the removal");
        expect(rig.adapters[seat].tick_hashes == rig.adapters[0].tick_hashes, "repaired seat and peers agree on every tick");
    }
}
// One combined hash for the open window with a wrong end arrives before this seat has its own.
void attack_early_window(std::uint64_t last) {
    Rig rig(3, attack_options());
    expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), "live play");
    Frame frame{net::desync_combined_kind};
    number(frame, 11, 8); number(frame, last, 8); hashes(frame, 1); frame.push_back(1);
    inject(rig, 2, 0, {frame});
    survivors_finish("early window 11.." + std::to_string(last), rig);
}
// The same false end, and its sender never shows the rows for it: it is removed when the wait for them expires.
void attack_unproven_end() {
    auto options = attack_options(); options.completeness_timeout = 3'000;
    Rig rig(3, options);
    rig.network.fault = [](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery action;
        action.drop = from == 2 && to == 0 && !bytes.empty() && bytes.front() == net::desync_rows_kind;
        return action;
    };
    expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), "live play");
    Frame frame{net::desync_combined_kind};
    number(frame, 11, 8); number(frame, 12, 8); hashes(frame, 1); frame.push_back(1);
    inject(rig, 2, 0, {frame});
    survivors_finish("unproven end", rig);
}
// A battle won long before the tick limit ends cleanly for every seat, whoever gets there first.
void early_victory(unsigned count, bool online, bool deferred, std::uint64_t victory) {
    const auto name = std::string(online ? "online" : "LAN") + " victory at " + std::to_string(victory) + " with "
        + std::to_string(count) + " seats" + (deferred ? "" : ", synchronous hashes");
    for (unsigned last = 0; last < count; ++last) {
        auto options = attack_options();
        options.mesh = online; options.deferred = deferred; options.victory = victory; options.pump_every = 1;
        options.lag_seat = static_cast<int>(last); options.lag_every = 9; // this seat sees the others end first
        Rig rig(count, options);
        const auto agreed = [&] {
            return std::all_of(rig.monitors.begin(), rig.monitors.end(), [](const auto& monitor) { return monitor->agreed_end(); });
        };
        const bool ended = rig.until(agreed, 20'000);
        if (!ended) report(name, rig);
        expect(ended, name + ": every seat agrees the final hash, seat " + std::to_string(last) + " last");
        for (unsigned seat = 0; seat < count; ++seat) {
            expect(rig.failed[seat].empty() && rig.departures[seat].empty() && rig.adapters[seat].tick == victory
                && rig.adapters[seat].tick_hashes == rig.adapters[0].tick_hashes, name + ": seat " + std::to_string(seat) + " ends normally " + rig.failed[seat]);
            for (unsigned other = 0; other < seat; ++other) expect(!rig.network.is_cut(other, seat), name + ": no link is closed");
        }
        expect(rig.network.failed_repairs.empty(), name + ": nobody is rejected");
    }
}
Options won_battle(bool online, std::uint64_t victory) {
    auto options = attack_options();
    options.mesh = online; options.victory = victory; options.pump_every = 1;
    return options;
}
std::string battle_name(const char* what, unsigned count, bool online, std::uint64_t victory) {
    return std::string(online ? "online" : "LAN") + " " + what + " with " + std::to_string(count) + " seats, won at " + std::to_string(victory);
}
// #12827 case 1: the others have won and only serve their last hashes. The seat behind them then rejects one of them (or loses its
// link), and nobody is left to agree that departure with. It holds every input up to the end, so it plays on and wins too.
enum class LateLoss { damaged_message, damaged_message_first, closed_link };
void rejection_after_the_win(unsigned count, bool online, std::uint64_t victory, LateLoss loss, bool sender_lags) {
    const auto name = battle_name(loss == LateLoss::closed_link ? "late closed link" : "late rejection", count, online, victory)
        + (sender_lags ? ", the lost seat lags too" : "") + (loss == LateLoss::damaged_message_first ? ", ahead of its last frames" : "");
    auto options = won_battle(online, victory);
    const net::PeerIndex lost = count - 1;
    options.lag_seat = 0; options.lag_every = 9;
    if (sender_lags) options.second_lag_seat = static_cast<int>(lost);
    Rig rig(count, options);
    expect(rig.until([&] {
        for (net::PeerIndex seat = 1; seat < count; ++seat)
            if (rig.adapters[seat].tick != victory && !(sender_lags && seat == lost)) return false;
        return true;
    }, 5'000) && rig.adapters[0].tick < victory, name + ": the others win first");
    if (loss == LateLoss::closed_link) { rig.round(); rig.round(); while (rig.now % options.lag_every != 0) rig.round(); rig.network.cut(0, lost); }
    else if (loss == LateLoss::damaged_message_first) inject(rig, lost, 0, {{net::sealed_batch_kind}});
    else { rig.round(); rig.network.deliver(lost, 0, Frame{net::sealed_batch_kind}); }
    const bool won = rig.until([&] { 
        for (net::PeerIndex seat = 0; seat < count; ++seat) // a sender of damaged messages that lags as well has no claim to the win
            if (rig.adapters[seat].tick != victory && !(sender_lags && seat == lost)) return false;
        return rig.monitors[0]->agreed_end();
    }, 3'000);
    if (!won) report(name, rig);
    expect(won && rig.failed[0].empty(), name + ": the lagging seat keeps the win");
    expect(rig.network.is_cut(0, lost), name + ": the lost link is gone");
    for (net::PeerIndex seat = 1; seat < count; ++seat) if (!(sender_lags && seat == lost))
        expect(rig.failed[seat].empty() && !rig.monitors[seat]->report() && rig.adapters[seat].tick_hashes == rig.adapters[0].tick_hashes,
            name + ": seat " + std::to_string(seat) + " keeps the same win " + rig.failed[seat]);
}
// #12827 case 2: one seat's state differs from tick `diverges` on, so its battle ends at another tick (0: it plays on). Every seat
// names that tick in a desync report; nobody is taken for a sender of false messages.
void different_ends_are_a_desync(unsigned count, bool online, bool evidence, std::uint64_t diverges, std::uint64_t odd_end, std::uint64_t end) {
    for (int slow = -1; slow < static_cast<int>(count); ++slow) {
        const auto name = battle_name("desync", count, online, end) + ", one seat at " + std::to_string(odd_end) + " after tick "
            + std::to_string(diverges) + (evidence ? " with evidence" : "") + ", slow seat " + std::to_string(slow);
        auto options = won_battle(online, 0);
        options.evidence = evidence; options.lag_seat = slow; options.lag_every = 9;
        options.victories.assign(count, end); options.victories.back() = odd_end;
        Rig rig(count, options);
        rig.adapters.back().diverges_at = diverges;
        const auto reported = [&] {
            return std::all_of(rig.monitors.begin(), rig.monitors.end(), [](const auto& monitor) {
                return monitor->frozen() && monitor->report() && !monitor->report()->diagnostic_only
                    && !monitor->waiting_for_evidence() && monitor->waiting_for_peers().empty();
            });
        };
        const bool all = rig.until(reported, 3'000);
        if (!all) report(name, rig);
        expect(all, name + ": every seat reports the desync");
        for (net::PeerIndex seat = 0; seat < count; ++seat) {
            const auto& found = rig.monitors[seat]->report();
            expect(found && found->first_divergent_tick == diverges && (seat + 1 == count) != (found->remote_peer + 1 == count),
                name + ": seat " + std::to_string(seat) + " names the first divergent tick and the other side");
            expect(rig.failed[seat].empty() && rig.departures[seat].empty(), name + ": seat " + std::to_string(seat) + " stays " + rig.failed[seat]);
        }
        expect(rig.network.failed_repairs.empty(), name + ": nobody is rejected");
    }
}
// #12827 case 3: the last seat's ordinary hash for the window up to `last` is false and reaches seat 0 before the win.
void false_hash_before_the_win(unsigned count, bool online, std::uint64_t victory, std::uint64_t last, bool slow) {
    const auto name = battle_name("false hash", count, online, victory) + ", window up to " + std::to_string(last) + (slow ? ", receiver last" : "");
    auto options = won_battle(online, victory);
    if (slow) { options.lag_seat = 0; options.lag_every = 9; }
    Rig rig(count, options);
    expect(rig.until([&] { return rig.adapters[0].tick == last - 6; }, 5'000), name + ": live play");
    Frame frame{net::desync_combined_kind};
    number(frame, last - 9, 8); number(frame, last, 8); hashes(frame, 1); frame.push_back(0);
    inject(rig, count - 1, 0, {frame});
    const auto honest = [&](net::PeerIndex seat) { return seat == 0 || seat + 1 < count; };
    bool won = rig.until([&] {
        for (net::PeerIndex seat = 0; seat < count; ++seat)
            if (honest(seat) && (rig.adapters[seat].tick != victory || !rig.monitors[seat]->agreed_end())) return false;
        return true;
    }, 3'000);
    // LAN rules: the refused sender may stand still before the win, because nobody removes the receiver on its word alone (#12403). Its
    // last hash then never comes. The others have won and wait for that hash only; a real match ends this exchange at a deadline.
    if (!won && !online) {
        won = true;
        for (net::PeerIndex seat = 0; seat < count; ++seat) if (honest(seat)) {
            const auto missing = rig.monitors[seat]->waiting_for_peers();
            won = won && rig.adapters[seat].tick == victory && (rig.monitors[seat]->agreed_end() || missing == std::vector<net::PeerIndex>{count - 1});
        }
    }
    if (!won) report(name, rig);
    expect(won, name + ": every honest seat keeps the win");
    for (net::PeerIndex seat = 0; seat < count; ++seat) if (honest(seat)) {
        expect(rig.failed[seat].empty() && !rig.monitors[seat]->report() && rig.adapters[seat].tick_hashes == rig.adapters[0].tick_hashes,
            name + ": seat " + std::to_string(seat) + " has no error and no desync " + rig.failed[seat]);
        for (net::PeerIndex other = 0; other < seat; ++other) expect(!rig.network.is_cut(other, seat) || !honest(other), name + ": honest links stay");
    }
    const auto refused = rig.monitors[0]->false_match_ends();
    expect(rig.network.failed_repairs.contains({0, count - 1}) || refused == std::vector<net::PeerIndex>{count - 1},
        name + ": the false hash counts against its sender");
}
void ends_of_a_won_battle() {
    attack_unproven_end();
    for (const unsigned count : {2U, 3U, 4U}) for (const bool online : {false, true}) {
        for (const std::uint64_t victory : {12U, 17U, 20U, 22U}) {
            rejection_after_the_win(count, online, victory, LateLoss::damaged_message, false);
            rejection_after_the_win(count, online, victory, LateLoss::closed_link, false);
            if (count == 2) continue;
            rejection_after_the_win(count, online, victory, LateLoss::damaged_message_first, false);
            rejection_after_the_win(count, online, victory, LateLoss::damaged_message, true);
        }
        for (const bool evidence : {false, true}) {
            struct Ends { std::uint64_t diverges, odd, rest; };
            for (const auto& ends : {Ends{15, 17, 18}, Ends{15, 18, 17}, Ends{15, 17, 0}, Ends{15, 0, 17}, Ends{15, 17, 23}, Ends{15, 23, 17},
                    Ends{15, 20, 17}, Ends{15, 17, 20}, Ends{11, 12, 13}, Ends{11, 13, 12}, Ends{9, 12, 13}, Ends{17, 17, 18}, Ends{18, 18, 17 + 2}})
                different_ends_are_a_desync(count, online, evidence, ends.diverges, ends.odd, ends.rest);
        }
        for (const std::uint64_t victory : {17U, 20U, 22U}) false_hash_before_the_win(count, online, victory, 20, false);
        for (const std::uint64_t victory : {12U, 14U}) false_hash_before_the_win(count, online, victory, 10, false);
        // Only a win inside the window of the false hash: a slow receiver meets the sender's own hash in mid-battle otherwise, and
        // LAN rules let both ends of that closed link ask the others to remove the other one.
        for (const std::uint64_t victory : {17U, 20U}) false_hash_before_the_win(count, online, victory, 20, true);
    }
}
// Rows for the next window arrive while an honest peer's current hash is delayed.
void attack_future_rows() {
    auto options = attack_options(); options.deferred = false;
    Rig rig(3, options);
    rig.network.fault = [&](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery action;
        if (from == 1 && to == 0 && !bytes.empty() && bytes.front() == net::desync_combined_kind && bytes[1] == 1) action.reorder_delay = 200;
        return action;
    };
    expect(rig.until([&] { return rig.adapters[0].tick == 10 && rig.monitors[0]->waiting_for_peers() == std::vector<net::PeerIndex>{1}; }, 5'000),
        "only the honest hash is missing");
    Frame frame{net::desync_rows_kind};
    number(frame, 11, 8); number(frame, 12, 8); hashes(frame, 4);
    inject(rig, 2, 0, {frame});
    rig.until([&] { return rig.network.is_cut(0, 1) || rig.network.is_cut(0, 2) || !rig.failed[0].empty(); }, 5'000);
    survivors_finish("future rows", rig);
}
void inject_uncovered_frontier(Rig& rig, std::uint64_t extra) {
    Frame proposal{net::departure_proposal_kind}, ready{net::departure_ready_kind};
    number(proposal, 1, 4); proposal.push_back(1); number(proposal, rig.sessions[0].received_through(1) + extra, 8);
    number(ready, 1, 4);
    inject(rig, 2, 0, {proposal, ready});
}
// A departure vote whose claimed frontier its own recovery frames do not cover.
void attack_uncovered_frontier(std::uint64_t extra) {
    Rig rig(3, attack_options());
    expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), "live play");
    inject_uncovered_frontier(rig, extra);
    survivors_finish("uncovered frontier +" + std::to_string(extra), rig);
}
// #12403: a well-formed departure vote of one seat about another one that is connected and playing, to every other seat. Nobody
// joins it, for every sender and target, by the rules of the online room and of the LAN, in a battle and in a campaign.
void attack_lone_departure_vote() {
    for (const bool online : {true, false}) for (const bool campaign : {false, true}) for (const unsigned count : {3U, 4U})
        for (net::PeerIndex sender = 0; sender < count; ++sender) for (net::PeerIndex target = 0; target < count; ++target) {
            if (sender == target) continue;
            auto options = attack_options();
            options.mesh = online; options.campaign = campaign; options.completeness_timeout = 1'000;
            const auto name = std::string(online ? "online " : "LAN ") + (campaign ? "campaign" : "battle") + ", seat " + std::to_string(sender)
                + " of " + std::to_string(count) + " votes out seat " + std::to_string(target);
            Rig rig(count, options);
            expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), name + ": live play");
            Frame proposal{net::departure_proposal_kind}, ready{net::departure_ready_kind};
            number(proposal, target, 4); proposal.push_back(static_cast<std::uint8_t>(net::DepartureReason::disconnect)); number(proposal, 0, 8);
            number(ready, target, 4);
            for (net::PeerIndex to = 0; to < count; ++to) if (to != sender && to != target) inject(rig, sender, to, {proposal, ready});
            const auto done = [&] {
                return std::all_of(rig.adapters.begin(), rig.adapters.end(), [&](const auto& adapter) { return adapter.tick == options.final_tick; });
            };
            expect(rig.until(done, 20'000), name + ": the match goes on to its end");
            for (net::PeerIndex seat = 0; seat < count; ++seat) {
                expect(rig.failed[seat].empty() && rig.departures[seat].empty(), name + ": seat " + std::to_string(seat) + " plays on with everybody " + rig.failed[seat]);
                expect(rig.adapters[seat].tick_hashes == rig.adapters[0].tick_hashes, name + ": equal hashes");
                expect(!rig.network.sent[{seat, net::departure_proposal_kind}], name + ": nobody joins the vote");
                for (net::PeerIndex other = 0; other < seat; ++other) expect(!rig.network.is_cut(seat, other), name + ": no link is closed");
            }
        }
}

// One seat's departure vote, claiming no more than the receiver holds itself.
std::vector<Frame> planted_vote(const Rig& rig, net::PeerIndex to, net::PeerIndex target) {
    Frame proposal{net::departure_proposal_kind}, ready{net::departure_ready_kind};
    number(proposal, target, 4); proposal.push_back(static_cast<std::uint8_t>(net::DepartureReason::disconnect));
    number(proposal, rig.sessions[to].received_through(target), 8);
    number(ready, target, 4);
    return {proposal, ready};
}
void everybody_finishes(const std::string& name, Rig& rig) {
    for (std::size_t seat = 0; seat < rig.sessions.size(); ++seat) {
        expect(rig.failed[seat].empty() && rig.adapters[seat].tick == rig.setup.final_tick && rig.departures[seat].empty(),
            name + ": seat " + std::to_string(seat) + " finishes with everybody " + rig.failed[seat]);
        expect(rig.adapters[seat].tick_hashes == rig.adapters[0].tick_hashes, name + ": equal hashes");
    }
}
// A seat plants a vote and plays on. Much later the link between the target and another seat breaks briefly: that break is repaired as
// usual, the old vote does not make it a sign. The same again with a vote that is planted twice.
void planted_vote_does_not_outlive_play(unsigned count, net::PeerIndex planter, net::PeerIndex target, net::PeerIndex other, bool twice) {
    Rig rig(count, {});
    const auto name = "planted vote of seat " + std::to_string(planter) + " of " + std::to_string(count) + " about " + std::to_string(target)
        + ", break with " + std::to_string(other) + (twice ? ", planted twice" : "");
    while (rig.now < 15) rig.round();
    for (unsigned time = 0; time < (twice ? 2U : 1U); ++time) {
        for (net::PeerIndex to = 0; to < count; ++to) if (to != planter && to != target) inject(rig, planter, to, planted_vote(rig, to, target));
        for (unsigned round = 0; round < 15; ++round) rig.round(); // more ticks than a voter can have sealed before its vote
    }
    const auto broken_at = rig.now;
    expect(rig.adapters[other].tick < 70, name + ": still in play");
    rig.network.cut(target, other);
    while (rig.now < broken_at + 500) rig.round();
    rig.network.heal(target, other);
    rig.until([&] { return std::all_of(rig.adapters.begin(), rig.adapters.end(), [&](const auto& adapter) { return adapter.tick == rig.setup.final_tick; }); }, 70'000);
    everybody_finishes(name, rig);
    for (net::PeerIndex seat = 0; seat < count; ++seat)
        expect(!rig.network.sent[{seat, net::departure_proposal_kind}], name + ": nobody votes");
}

// A leaving seat closes its links to two of three others and keeps the third one (LAN rules), or sends its quit to those two only
// (online rules). The third seat has no sign of its own; the two votes together are one.
void two_votes_are_a_sign(bool online, net::PeerIndex leaver, net::PeerIndex kept) {
    auto options = attack_options();
    options.monitored = false; options.mesh = online; options.completeness_timeout = 2'000;
    Rig rig(4, options);
    const auto name = std::string(online ? "online, the quit" : "LAN, the close") + " of seat " + std::to_string(leaver)
        + " is kept from seat " + std::to_string(kept);
    std::vector<net::PeerIndex> voters;
    for (net::PeerIndex seat = 0; seat < 4; ++seat) if (seat != leaver && seat != kept) voters.push_back(seat);
    expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), name + ": live play");
    if (online) {
        const auto quit = require(rig.sessions[leaver].submit(quit_command));
        rig.network.fault = [=](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> bytes) {
            eawr::testing::FakeDelivery action;
            if (from == leaver && to == kept && !bytes.empty() && bytes.front() == net::sealed_batch_kind)
                action.drop = require(net::decode_batch(bytes)).tick >= quit.tick;
            return action;
        };
        expect(rig.until([&] { return std::all_of(voters.begin(), voters.end(), [&](const auto seat) {
            return rig.sessions[seat].received_through(leaver) > quit.tick; }); }, 1'000)
            && rig.sessions[kept].received_through(leaver) <= quit.tick, name + ": only two seats have it");
    }
    const auto lost_at = rig.now;
    std::optional<std::uint64_t> joined;
    rig.network.on_send = [&](net::PeerIndex from, net::PeerIndex, std::span<const std::uint8_t> bytes) {
        if (from == kept && !joined && !bytes.empty() && bytes.front() == net::departure_proposal_kind) joined = rig.now;
    };
    for (const auto seat : voters) rig.network.half_open(seat, leaver); // the leaver does not let on
    expect(rig.until([&] {
        return std::all_of(voters.begin(), voters.end(), [&](const auto seat) { return rig.adapters[seat].tick == options.final_tick; })
            && rig.adapters[kept].tick == options.final_tick;
    }, 10'000), name + ": the other three finish");
    expect(joined && *joined < lost_at + options.completeness_timeout / 4, name + ": the third seat follows the two votes, not the silence");
    for (net::PeerIndex seat = 0; seat < 4; ++seat) {
        if (seat == leaver) continue;
        expect(rig.failed[seat].empty() && rig.departures[seat].size() == 1 && rig.departures[seat] == rig.departures[kept]
            && rig.departures[seat].front().key.seat == sim::SeatId{leaver + 1}
            && rig.departures[seat].front().reason == (online ? net::DepartureReason::quit : net::DepartureReason::disconnect),
            name + ": seat " + std::to_string(seat) + " removes the leaver at the same tick " + rig.failed[seat]);
        expect(rig.adapters[seat].tick_hashes == rig.adapters[kept].tick_hashes, name + ": equal hashes");
        expect(!rig.network.is_cut(seat, kept) || seat == kept, name + ": the three stay connected");
    }
}

// Two planted votes are no second voice when one of the voters plays on: what is left is one seat's word again.
void second_vote_after_a_dropped_one() {
    auto options = attack_options(); options.mesh = false;
    Rig rig(4, options);
    const std::string name = "a second vote after a dropped one";
    expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), name + ": live play");
    for (const net::PeerIndex voter : {1U, 2U}) {
        inject(rig, voter, 0, planted_vote(rig, 0, 3));
        for (unsigned round = 0; round < 15 * options.pump_every; ++round) rig.round();
    }
    rig.until([&] { return std::all_of(rig.adapters.begin(), rig.adapters.end(), [&](const auto& adapter) { return adapter.tick == options.final_tick; }); }, 20'000);
    everybody_finishes(name, rig);
    expect(!rig.network.sent[{0, net::departure_proposal_kind}], name + ": seat 0 never votes");
}

// LAN rules, three seats: one pair closes at both ends, so its two seats vote each other out and stop. The third follows the vote about
// the one whose input it misses; it and the other voter finish.
void closed_pair_costs_one_seat(net::PeerIndex a, net::PeerIndex b) {
    auto options = attack_options(); options.monitored = false; options.mesh = false; options.completeness_timeout = 1'000;
    Rig rig(3, options);
    const auto name = "LAN pair " + std::to_string(a) + "-" + std::to_string(b) + " closes";
    expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), name + ": live play");
    rig.network.cut(a, b);
    const net::PeerIndex third = 3U - a - b;
    rig.until([&] { return rig.adapters[third].tick == options.final_tick && (!rig.failed[a].empty() || !rig.failed[b].empty()); }, 20'000);
    expect(rig.failed[a].empty() != rig.failed[b].empty(), name + ": exactly one of the two leaves " + rig.failed[a] + rig.failed[b]);
    const auto left = rig.failed[a].empty() ? b : a, stays = rig.failed[a].empty() ? a : b;
    rig.until([&] { return rig.adapters[stays].tick == options.final_tick; }, 5'000);
    for (const auto seat : {stays, third})
        expect(rig.failed[seat].empty() && rig.adapters[seat].tick == options.final_tick && rig.departures[seat].size() == 1
            && rig.departures[seat].front().key.seat == sim::SeatId{left + 1}, name + ": seat " + std::to_string(seat) + " finishes " + rig.failed[seat]);
    expect(rig.adapters[stays].tick_hashes == rig.adapters[third].tick_hashes && rig.departures[stays] == rig.departures[third], name + ": equal hashes and departure");
}

void departure_votes_between_seats() {
    for (const unsigned count : {3U, 4U}) for (net::PeerIndex planter = 0; planter < count; ++planter)
        for (net::PeerIndex target = 0; target < count; ++target) for (net::PeerIndex other = 0; other < count; ++other)
            if (planter != target && other != target && other != planter)
                planted_vote_does_not_outlive_play(count, planter, target, other, planter == 0);
    for (const bool online : {false, true}) for (net::PeerIndex leaver = 0; leaver < 4; ++leaver)
        for (net::PeerIndex kept = 0; kept < 4; ++kept) if (kept != leaver) two_votes_are_a_sign(online, leaver, kept);
    second_vote_after_a_dropped_one();
    for (const auto& [a, b] : {std::pair{0U, 1U}, std::pair{0U, 2U}, std::pair{1U, 2U}}) closed_pair_costs_one_seat(a, b);
}

// #12403 online: the quitter's path to one seat had gone silent, so that seat misses the quit and still reads the link open. Only one
// other seat votes, which is no sign (two are: two_votes_are_a_sign). It votes when its own link closes, or when it has missed the
// quitter's input for half the completeness time.
void quit_behind_a_silent_link(const bool closes) {
    const std::string name = closes ? "silent link that closes" : "silent link that stays open";
    Options options; options.completeness_timeout = 10'000; options.final_tick = 200;
    Rig rig(3, options);
    while (rig.now < 30) rig.round();
    rig.network.go_silent(1, 2);
    const auto quit = require(rig.sessions[2].submit(quit_command));
    expect(rig.until([&] { return rig.sessions[0].received_through(2) > quit.tick; }, 100)
        && rig.sessions[1].received_through(2) <= quit.tick, name + ": one of two seats has the quit");
    rig.network.cut(0, 2); // the quitter is gone
    rig.setup.stall_seat = 2; rig.setup.stall_from = rig.now;
    const auto gone_at = rig.now;
    for (unsigned round = 0; round < 500; ++round) rig.round();
    expect(!rig.network.sent[{1, net::departure_proposal_kind}], name + ": no vote without an own sign");
    if (closes) rig.network.cut(1, 2);
    expect(rig.until([&] { return rig.adapters[0].tick == 200 && rig.adapters[1].tick == 200; }, 20'000), name + ": the others play on");
    expect(rig.now - gone_at < options.completeness_timeout, name + ": before the waiting vote expires");
    for (const net::PeerIndex seat : {0U, 1U}) {
        expect(rig.failed[seat].empty() && rig.departures[seat].size() == 1 && rig.departures[seat].front().reason == net::DepartureReason::quit
            && rig.departures[seat].front().key.seat == sim::SeatId{3}, name + ": seat " + std::to_string(seat) + " removes the quitter " + rig.failed[seat]);
        expect(rig.sessions[seat].mesh_results().empty() && !rig.sessions[seat].mesh_running(), name + ": no pair-loss incident");
        expect(rig.adapters[seat].tick_hashes == rig.adapters[0].tick_hashes, name + ": equal hashes");
    }
}
// A vote queued behind a delay change must prove its claim with the voter's
// own recovery frames, even if the target keeps supplying input meanwhile.
void attack_queued_frontier(unsigned count, std::uint64_t extra) {
    Options options;
    options.final_tick = 420; options.pump_every = 33; options.completeness_timeout = 30'000;
    options.adaptive = true;
    options.rtt = [](net::PeerIndex, net::PeerIndex) -> std::optional<std::uint32_t> { return 300; };
    Rig rig(count, options);
    bool open{}, proposed{};
    rig.network.on_send = [&](net::PeerIndex from, net::PeerIndex, std::span<const std::uint8_t> bytes) {
        if (from != 0 || bytes.empty()) return;
        if (bytes.front() == net::timing_proposal_kind) open = true;
        if (bytes.front() == net::departure_proposal_kind && bytes.size() >= 5 && bytes[1] == 1) proposed = true;
    };
    const auto name = "queued frontier +" + std::to_string(extra) + " in " + std::to_string(count) + " seats";
    expect(rig.until([&] { return open; }, 60'000), name + ": host opens the delay vote");
    inject_uncovered_frontier(rig, extra);
    rig.until([&] { return rig.adapters[0].tick == options.final_tick || !rig.failed[0].empty(); }, 150'000);
    rig.until([] { return false; }, 2'000);
    expect(!proposed, name + ": receiver never proposes removing the honest target");
    survivors_finish(name, rig);
    if (count == 4) {
        expect(rig.failed[3].empty() && rig.adapters[3].tick == options.final_tick
            && rig.adapters[3].tick_hashes == rig.adapters[0].tick_hashes, name + ": third survivor finishes in agreement");
        expect(!rig.network.is_cut(0, 3) && !rig.network.is_cut(1, 3), name + ": all honest links stay open");
    }
}

// Model an ordered close. Each survivor receives the quitter's in-flight
// messages before seeing its own link close, independently of other links.
void stalled_quit_vote(unsigned count, std::uint64_t stall, std::uint64_t lag, std::uint64_t behind, unsigned at) {
    Options options;
    options.pump_every = 33; options.input_delay = 6; options.final_tick = 70; options.completeness_timeout = 30'000;
    Rig rig(count, options);
    const net::PeerIndex leaver = count - 1, voter = count - 2;
    rig.network.fault = [=](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery action;
        if (from == 0 && to == voter) action.ordered_delay = lag;
        if (from == leaver && to == 0) action.ordered_delay = behind;
        if (from == voter && to == 0 && !bytes.empty() && bytes.front() == net::departure_ready_kind) action.ordered_delay = stall;
        return action;
    };
    const auto name = std::to_string(count) + " seats, READY " + std::to_string(stall) + ", lag " + std::to_string(lag)
        + ", behind " + std::to_string(behind) + ", start " + std::to_string(at);
    while (rig.now < 900 + 11 * at) rig.round();
    static_cast<void>(require(rig.sessions[leaver].submit(quit_command)));
    rig.until([&] {
        bool done = true;
        for (net::PeerIndex seat = 0; seat < leaver; ++seat) {
            if (rig.adapters[seat].tick != options.final_tick && rig.failed[seat].empty()) done = false;
            if (rig.departures[leaver].empty() || rig.network.is_cut(leaver, seat)) continue;
            const auto& inbox = rig.network.inbox[seat];
            if (std::none_of(inbox.begin(), inbox.end(), [&](const auto& entry) { return entry.received.from == leaver; }))
                rig.network.cut(leaver, seat);
        }
        return done;
    }, 150'000);
    for (net::PeerIndex seat = 0; seat < leaver; ++seat) {
        expect(rig.failed[seat].empty() && rig.adapters[seat].tick == options.final_tick,
            name + ": survivor " + std::to_string(seat) + " finishes " + rig.failed[seat]);
        expect(rig.departures[seat].size() == 1 && rig.departures[seat].front().reason == net::DepartureReason::quit
            && rig.departures[seat].front().key.seat == sim::SeatId{leaver + 1}, name + ": original quit executes once");
        expect(rig.adapters[seat].tick_hashes == rig.adapters[0].tick_hashes, name + ": survivor hashes match");
        for (net::PeerIndex other = 0; other < seat; ++other)
            expect(!rig.network.is_cut(seat, other), name + ": honest pair remains connected");
    }
}
// A late proposal can arrive while the sealed quit is retained or after it ages out.
void attack_departed_target(bool retained) {
    auto options = attack_options(); options.monitored = false; options.final_tick = 200;
    Rig rig(4, options);
    while (rig.now < 100) rig.round();
    static_cast<void>(rig.sessions[3].submit(quit_command));
    expect(rig.until([&] {
        return rig.departures[0].size() == 1 && rig.departures[2].size() == 1 && (retained || rig.adapters[0].tick == 60);
    }, 10'000), "seat 3 quit normally");
    Frame proposal{net::departure_proposal_kind};
    number(proposal, 3, 4); proposal.push_back(1); number(proposal, rig.sessions[0].received_through(3), 8);
    inject(rig, 2, 0, {proposal});
    rig.until([&] { return !rig.failed[0].empty() || (rig.adapters[0].tick == 200 && rig.adapters[1].tick == 200); }, 300'000);
    sender_only("departed target", rig);
    expect(rig.network.sent[{0, net::departure_ack_kind}] == (retained ? 1U : 0U)
        && rig.network.sent[{2, net::departure_ack_kind}] <= 1, "settled peers cannot echo retained quit replies");
    expect(rig.adapters[0].tick == 200 && rig.adapters[1].tick == 200 && rig.departures[0].size() == 1
        && !rig.network.is_cut(0, 2), "a late vote about a quit does not reopen it or reject the voter");
}
// Filling one peer's budget must leave the other streams' budgets intact.
void attack_shared_budget() {
    Rig rig(3, attack_options());
    expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), "live play");
    Frame proposal{net::departure_proposal_kind}, junk{net::departure_recovery_kind};
    number(proposal, 1, 4); proposal.push_back(3); number(proposal, 1, 8); number(junk, 1, 4);
    std::vector<Frame> frames(net::departure_frame_limit(10, 2), junk);
    frames.front() = proposal;
    inject(rig, 2, 0, frames);
    for (unsigned i = 0; i < 1'000; ++i) rig.round();
    expect(!rig.network.is_cut(0, 2) && rig.failed[0].empty(), "the filled queue is accepted so far");
    Frame honest{net::departure_proposal_kind};
    number(honest, 2, 4); honest.push_back(3); number(honest, 1, 8);
    inject(rig, 1, 0, {honest});
    for (unsigned i = 0; i < 100; ++i) rig.round();
    sender_only("shared budget", rig);
}
// One recovery vote at the right tick although no hash differs.
void attack_recovery_vote() {
    auto options = attack_options(); options.recovery = true;
    Rig rig(3, options);
    expect(rig.until([&] { return rig.adapters[0].tick == 14; }, 5'000), "live play");
    Frame vote{net::resync_vote_kind};
    number(vote, 1, 8); number(vote, rig.adapters[0].tick, 8); hashes(vote, 2);
    inject(rig, 2, 0, {vote});
    rig.until([&] { return !rig.failed[0].empty() || rig.adapters[0].tick == 60; }, 120'000);
    for (unsigned i = 0; i < 100; ++i) rig.round();
    survivors_finish("recovery vote", rig);
}
int attack(const std::string& name) {
    if (name == "won_battle") ends_of_a_won_battle(); // no test of its own: part of net_mesh_session_contracts, this runs it alone
    else if (name == "early_window_12") attack_early_window(12);
    else if (name == "early_window_20") attack_early_window(20);
    else if (name == "future_rows") attack_future_rows();
    else if (name == "uncovered_frontier") {
        attack_uncovered_frontier(9);
        attack_uncovered_frontier(1); // plausible lead, still unsupported at ready
        for (const unsigned count : {3U, 4U})
            for (const auto extra : {1U, 3U}) attack_queued_frontier(count, extra);
    }
    else if (name == "departed_target") {
        attack_lone_departure_vote();
        departure_votes_between_seats();
        for (const bool closes : {true, false}) quit_behind_a_silent_link(closes);
        attack_departed_target(false);
        attack_departed_target(true);
        ordinary_quit_never_starts_an_incident(3);
        ordinary_quit_never_starts_an_incident(4);
        for (const unsigned count : {3U, 4U})
            for (const auto stall : {0U, 50U, 100U, 200U, 400U})
                for (const auto lag : {0U, 40U, 80U, 120U})
                    for (const auto behind : {0U, 30U, 60U, 90U, 120U})
                        for (unsigned at = 0; at < 3; ++at) stalled_quit_vote(count, stall, lag, behind, at);
    }
    else if (name == "shared_budget") attack_shared_budget();
    else if (name == "recovery_vote") attack_recovery_vote();
    else return 2;
    return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        try { return attack(argv[1]); }
        catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    }
    try {
        const std::vector<std::pair<std::string, std::function<void()>>> repair_cases{
            {"online Start barrier", [] { three_seat_online_start_barrier(); }},
            {"tail overflow", bounded_tail_overflow_uses_departure},
            {"repair during refusal", repaired_link_during_refusal},
            {"repaired tail", repaired_pair_replays_its_own_tail},
            {"late send", [] { late_noticing_send_failure_uses_the_mesh(); }},
            {"monitored late send", [] { late_noticing_send_failure_uses_the_mesh(true); }},
            {"concurrent departure deadline", ordinary_departure_waits_for_the_incident},
            {"settlement deadline", confirmed_departure_keeps_its_timeout},
            {"quit and repair", repaired_pair_preserves_an_ordinary_quit},
            {"timing and repair", repaired_pair_preserves_pending_timing},
            {"settled vote replay", settled_vote_replay_requires_an_exact_vote},
            {"win after a rejection", [] {
                for (const bool online : {false, true}) rejection_after_the_win(3, online, 17, LateLoss::damaged_message, false);
            }},
        };
        for (const auto& [name, run] : repair_cases) {
            std::vector<std::string> reference;
            for (const unsigned workers : {1U, 2U, 4U, 8U}) {
                test_workers = workers; worker_evidence.clear(); run();
                if (workers == 1) reference = worker_evidence;
                else expect(worker_evidence == reference, name + ": tick hashes, outcomes and cutoff ticks match 1 worker at " + std::to_string(workers));
            }
        }
        test_workers = 1; worker_evidence.clear();
        departure_encoding_remains_required_after_setup();
        loaded_room_setup_pumps_before_departure_encoding();
        unsupported_monitor_fails_before_play();
        partitioned_pair_loss();
        no_decider_ends_the_match();
        decider_loss_ends_the_match();
        ordinary_quit_never_starts_an_incident(4);
        ordinary_quit_never_starts_an_incident(3);
        for (const auto count : {3U, 4U})
            for (const auto quit_tick : {128U, 129U})
                for (const auto delay : {250U, 325U, 400U})
                    for (const auto close_ms : {33U, 99U})
                        mesh_quit_during_late_proposal(count, quit_tick, delay, close_ms);
        ordinary_timeout_ends_without_an_invented_departure();
        // No seat is all-open: the largest majority clique decides. A crashed seat (all its pairs gone) in a 4-seat mesh:
        cut_scenario("crash of one of four", 4, {{3, 0}, {3, 1}, {3, 2}}, {0, 1, 2}, {{3, net::mesh_errors::no_majority}});
        // Pairs ab, cd and ea lost among five: {b, c, e} beats {b, d, e} by the lowest seat list; b decides. It does not reach a, but c
        // does: it repeats the removal notice to a (#12145) and also passes the confirmation on once (#12368). a believes it from c
        // because of the seals, so it knows that it was removed.
        cut_scenario("clique of five", 5, {{0, 1}, {2, 3}, {4, 0}}, {1, 2, 4}, {{0, net::mesh_errors::left}, {3, net::mesh_errors::left}});
        // #8807: the host and a peer crash in the same step (every pair of both gone). The online game runs the mesh incident, so
        // one decision removes both seats and their votes are no longer required: the other four finish the match with equal
        // hashes. Without the incident (the LAN path) the same loss waits on votes that never come; the live-driver tests hold
        // that case (simultaneous_double_drop_without_mesh_ends_cleanly).
        cut_scenario("two crashes of six, host and peer 2", 6,
            {{0, 1}, {0, 2}, {0, 3}, {0, 4}, {0, 5}, {2, 1}, {2, 3}, {2, 4}, {2, 5}}, {1, 3, 4, 5},
            {{0, net::mesh_errors::no_majority}, {2, net::mesh_errors::no_majority}});
        for (const auto kind : {net::setup_offer_kind, net::setup_accept_kind, net::setup_refuse_kind, net::setup_start_kind, net::setup_preview_kind})
            three_seat_online_start_barrier({kind});
        // A complete refusal of the running match takes only its sender out of a room of three.
        three_seat_online_start_barrier(require(net::encode_setup_refusal({net::SetupReason::options, {}, "one player's refusal", {}, {}})));
        for (const unsigned count : {2U, 3U}) for (const bool online : {false, true}) {
            for (const std::uint64_t victory : {12U, 17U, 20U}) early_victory(count, online, true, victory);
            early_victory(count, online, false, 17);
        }
        ends_of_a_won_battle();
        damaged_messages_close_only_the_sender();
        local_failures_still_abort();
        pair_loss_proposal_needs_a_decision();
        host_timing_takes_the_per_pair_minimum();
        host_loss_freezes_timing();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    if (failures != 0) return 1;
    std::cout << "mesh session contracts passed\n";
    return 0;
}
