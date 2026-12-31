#include "../support/check.hpp"
#include "lockstep_session_fixtures.hpp"
#include "fake_transport.hpp"
#include "eawr/net/lockstep_session.hpp"
#include "eawr/net/desync_monitor.hpp"
#include "eawr/net/galactic_join.hpp"
#include "eawr/net/galactic_recovery.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/net/session_monitor.hpp"
#include "eawr/net/transport.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <memory>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace lockstep_session_test {
namespace net = eawr::net;
namespace sim = eawr::sim;
namespace tactical = sim::tactical;
using eawr::testing::FakeDelivery;
using eawr::testing::FakeNetwork;
using eawr::testing::FakeTransport;
using sim::math::Fixed;

std::string agreement(std::uint32_t peers, std::uint64_t delay, std::size_t workers, const std::string& fault = {},
    std::optional<eawr::testing::WanProfile> wan = {});
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
class OpaqueAdapter final : public net::SessionAdapter {
public:
    std::uint64_t tick{};
    std::vector<std::uint8_t> history;
    std::vector<sim::SeatCommandKey> installed;
    std::vector<net::SeatInput> executed;
    bool recognize_departures{};
    std::uint64_t checkpoint_at{};
    bool checkpoint_requested() const override { return checkpoint_at != 0 && tick == checkpoint_at; }
    std::uint64_t completed_tick() const override { return tick; }
    std::string state_hash() const override { return eawr::core::sha256_hex(canonical_state()); }
    std::vector<std::uint8_t> canonical_state() const override {
        auto bytes = history;
        bytes.push_back(static_cast<std::uint8_t>(tick));
        return bytes;
    }
    eawr::core::Result<void> validate(const net::SeatInput& input) const override {
        if (input.bytes.size() == 1 && (input.bytes.front() == input.key.seat.value
            || (recognize_departures && input.bytes.front() == 0)))
            return eawr::core::Result<void>::success();
        eawr::core::Diagnostic error;
        error.code = net::session_errors::admission;
        error.message = "opaque provider refused input";
        return eawr::core::Result<void>::failure(std::move(error));
    }
    eawr::core::Result<void> install(std::span<const net::SeatInput> commands) override {
        installed.clear();
        for (const auto& input : commands) {
            expect(installed.empty() || installed.back() < input.key, "core installs canonical seat order");
            installed.push_back(input.key);
            executed.push_back(input);
            history.insert(history.end(), input.bytes.begin(), input.bytes.end());
        }
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<std::vector<std::uint8_t>> canonical_input() const override {
        return eawr::core::Result<std::vector<std::uint8_t>>::success({});
    }
    eawr::core::Result<net::CompletedTick> step() override {
        ++tick;
        return eawr::core::Result<net::CompletedTick>::success({tick, state_hash()});
    }
    bool is_departure(const net::SeatInput& input) const override {
        return recognize_departures && input.bytes.size() == 1 && input.bytes.front() == 0;
    }
};

void damaged_message_in_pair() {
    using Policy = net::UnconfirmedDeparture;
    for (const auto policy : {Policy::connection_loss, Policy::host_continues, Policy::continue_alone}) {
        for (const net::PeerIndex self : {0U, 1U}) {
            const auto other = 1U - self;
            FakeNetwork network(2);
            FakeTransport transport(network, self);
            OpaqueAdapter adapter;
            adapter.recognize_departures = true;
            net::SessionOptions options;
            options.final_tick_count = 10;
            options.unconfirmed_departure = policy;
            auto session = require(net::LockstepSession::create(adapter, transport, {{{1}, true}, {{2}, true}}, options));
            session.enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
            network.inbox[self].push_back({0, {other, {net::session_abort_kind}}});
            // Already queued on the rejected link. This valid input must never take effect.
            network.inbox[self].push_back({0, {other, require(net::encode_batch({other, 0, 0, {}}))}});
            const auto first = session.pump(0);
            expect(transport.link(other) == net::LinkState::closed && session.received_through(other) == 0
                && !session.abort_from() && network.inbox[other].empty(), "damaged abort closes its stream and discards buffered input");
            if (policy == Policy::connection_loss) {
                expect(!first && first.error().code == net::session_errors::stalled && session.connection_lost_peer() == other,
                    "an unconfirmed two-seat loss identifies the sender");
                continue;
            }
            if (policy == Policy::host_continues && self != 0) {
                expect(!first && session.can_continue_alone(), "a guest retains the choice to continue");
                require(session.continue_alone());
            } else expect(static_cast<bool>(first), "a continuing seat survives the damaged message");
            for (unsigned round = 1; round <= 10; ++round) require(session.pump(round));
            expect(adapter.tick == 10 && adapter.executed.size() == 1 && adapter.executed.front().key.seat == sim::SeatId{other + 1},
                "the sender alone departs at the accepted frontier");
        }
    }
}

// A seat whose stream was closed for a damaged message can come back in a campaign: the messages of its return, or of a new person on
// the seat, reach the recovery over the new stream. Nothing else of that stream does, and nothing of the old one.
void rejected_seat_returns_by_recovery() {
    FakeNetwork network(3);
    FakeTransport transport(network, 0);
    OpaqueAdapter adapter;
    adapter.recognize_departures = true;
    net::SessionOptions options;
    options.final_tick_count = 100;
    auto session = require(net::LockstepSession::create(adapter, transport, {{{1}, true}, {{2}, true}, {{3}, true}}, options));
    session.enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
    std::vector<net::Received> recovered;
    session.set_galactic_recovery_handler([&](net::Received frame) { recovered.push_back(std::move(frame)); });
    transport.reopen(1); // the first connection
    const auto say = [&](std::vector<std::uint8_t> bytes) { network.inbox[0].push_back({0, {1, std::move(bytes)}}); };
    say({net::session_abort_kind}); say({net::gc_recovery_request_kind, 1});
    require(session.pump(0));
    expect(transport.link(1) == net::LinkState::closed && recovered.empty(), "what is left of the closed stream stays unread");
    transport.reopen(1);
    say({net::gc_recovery_request_kind, 2}); say({net::gc_seat_answer_kind, 3}); say({net::session_abort_kind});
    require(session.pump(1));
    expect(recovered.size() == 2 && recovered[0].frame.back() == 2 && recovered[1].frame.back() == 3 && !session.failure(),
        "the new stream brings the recovery's messages and nothing for the session");
}

void checkpoint_barrier_contracts() {
    for (const unsigned failure_mode : {0U, 1U, 2U}) {
        FakeNetwork network(2);
        std::array<OpaqueAdapter, 2> adapters;
        std::array<unsigned, 2> commits{}, refusals{};
        std::array<std::uint64_t, 2> captures{};
        std::vector<std::unique_ptr<FakeTransport>> transports;
        std::vector<net::LockstepSession> sessions;
        const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}};
        network.fault = [](auto from, auto, std::span<const std::uint8_t> bytes) {
            FakeDelivery value;
            if (from == 1 && bytes.front() == net::checkpoint_drain_kind) value.ordered_delay = 4;
            return value;
        };
        for (unsigned peer = 0; peer < 2; ++peer) {
            adapters[peer].checkpoint_at = 5;
            net::SessionOptions options; options.final_tick_count = 25; options.completeness_timeout_ms = 500;
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
            net::CheckpointCallbacks callbacks;
            callbacks.capture = [&, peer](const auto& sequences) -> eawr::core::Result<net::CheckpointProof> {
                captures[peer] = adapters[peer].tick;
                expect(sequences.size() == 2, "save drain retains both producers' accepted sequence maxima");
                if (failure_mode == 2 && peer == 1) {
                    eawr::core::Diagnostic error; error.code = net::session_errors::simulation; error.message = "synthetic capture failure";
                    return eawr::core::Result<net::CheckpointProof>::failure(error);
                }
                const auto digest = eawr::core::sha256(adapters[peer].canonical_state());
                net::CheckpointProof proof{digest, digest, digest};
                if (failure_mode == 1 && peer == 1) proof[0][0] ^= 1;
                return eawr::core::Result<net::CheckpointProof>::success(proof);
            };
            callbacks.commit = [&, peer] { ++commits[peer]; return eawr::core::Result<void>::success(); };
            callbacks.refused = [&, peer](auto) { ++refusals[peer]; };
            sessions.back().enable_checkpoint_barrier(std::move(callbacks));
            require(sessions.back().submit([peer](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success(
                {static_cast<std::uint8_t>(peer + 1)}); }));
        }
        bool observed_hold{};
        for (std::uint64_t round = 0; round < 400; ++round) {
            network.round = round;
            for (unsigned peer = 0; peer < 2; ++peer) {
                require(sessions[peer].pump(round));
                if (sessions[peer].checkpoint_pending()) {
                    observed_hold = true;
                    expect(!sessions[peer].submit([peer](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success(
                        {static_cast<std::uint8_t>(peer + 1)}); }), "save barrier stops new admission while pumping transport");
                }
            }
            if (adapters[0].tick == 25 && adapters[1].tick == 25) break;
        }
        expect(observed_hold && adapters[0].tick == 25 && adapters[1].tick == 25,
            "capture agreement and capture refusal both release without freezing play");
        expect(adapters[0].state_hash() == adapters[1].state_hash() && adapters[0].executed.size() == 2,
            "save barrier retains every accepted command and peer state");
        expect(captures[0] == captures[1] && captures[0] >= 5, "both peers capture one agreed completed barrier");
        expect(commits[0] == (failure_mode == 0 ? 1U : 0U) && commits[1] == commits[0],
            "history commits only after matching all-peer capture proofs");
        expect(refusals[0] == (failure_mode == 0 ? 0U : 1U) && refusals[1] == refusals[0],
            "capture mismatch or failure reports a failed save on every peer");
    }
}

// A control that names a LATER barrier sits in the early queue until that barrier begins: replaying the queue at an earlier
// barrier must neither fail the session nor consume it (it used to be refused as "overlapping save epochs").
void checkpoint_early_queue_keeps_later_barriers(const bool flood = false) {
    FakeNetwork network(2);
    std::array<OpaqueAdapter, 2> adapters;
    std::array<unsigned, 2> commits{}, refusals{};
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}};
    for (unsigned peer = 0; peer < 2; ++peer) {
        adapters[peer].checkpoint_at = 5;
        net::SessionOptions options; options.final_tick_count = 25; options.completeness_timeout_ms = 500;
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
        net::CheckpointCallbacks callbacks;
        callbacks.capture = [&, peer](const auto&) {
            const auto digest = eawr::core::sha256(adapters[peer].canonical_state());
            return eawr::core::Result<net::CheckpointProof>::success({digest, digest, digest});
        };
        callbacks.commit = [&, peer] { ++commits[peer]; return eawr::core::Result<void>::success(); };
        callbacks.refused = [&, peer](auto) { ++refusals[peer]; };
        sessions.back().enable_checkpoint_barrier(std::move(callbacks));
    }
    // The host's drain control for a second barrier (epoch 7) reaches peer 1 before peer 1 has begun the first (epoch 5).
    // A drain control is the kind byte, then the epoch and a second value (7, as before) as two 8-byte little-endian words. The frame is
    // built at its full size so the byte writes below stay inside it (a push_back-built copy makes GCC warn about an overflow).
    const auto drain_frame = [](const std::uint64_t epoch) {
        std::vector<std::uint8_t> frame(1 + 2 * sizeof(std::uint64_t), 0);
        frame[0] = net::checkpoint_drain_kind;
        for (unsigned i = 0; i < 8; ++i) {
            frame[1 + i] = static_cast<std::uint8_t>(epoch >> (8 * i));
            frame[9 + i] = static_cast<std::uint8_t>(std::uint64_t{7} >> (8 * i));
        }
        return frame;
    };
    network.deliver(0, 1, drain_frame(7));
    // A full early queue (stacked later barriers) is not a violation either: the nearest barriers' controls are kept.
    if (flood) for (unsigned i = 0; i < 24; ++i)
        network.deliver(0, 1, drain_frame(6 + i % 3)); // epochs 6..8, all inside the sealed horizon
    for (std::uint64_t round = 0; round < 400 && !(adapters[0].tick == 25 && adapters[1].tick == 25); ++round) {
        network.round = round;
        for (unsigned peer = 0; peer < 2; ++peer) require(sessions[peer].pump(round));
    }
    expect(adapters[0].tick == 25 && adapters[1].tick == 25 && commits[0] == 1 && commits[1] == 1 && refusals[0] == 0 && refusals[1] == 0,
        std::string("a later barrier's control in the early queue neither fails the session nor the earlier barrier")
        + (flood ? " (queue flooded)" : ""));
}

// The host refuses a barrier (its completeness timeout) before a lagging non-host peer has begun it, so the refusal waits in
// that peer's early queue. Flooding the queue with nearer controls must never evict it: a peer that loses the host's refusal
// would sit in the barrier with no timeout of its own.
void checkpoint_host_refusal_survives_a_full_early_queue() {
    FakeNetwork network(2);
    std::array<OpaqueAdapter, 2> adapters;
    std::array<unsigned, 2> commits{}, refusals{};
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}};
    for (unsigned peer = 0; peer < 2; ++peer) {
        adapters[peer].checkpoint_at = 6;
        net::SessionOptions options; options.input_delay = 8; options.final_tick_count = 40; options.completeness_timeout_ms = peer == 0 ? 500 : 5000; // only the host decides on its deadline
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
        net::CheckpointCallbacks callbacks;
        callbacks.capture = [&, peer](const auto&) {
            const auto digest = eawr::core::sha256(adapters[peer].canonical_state());
            return eawr::core::Result<net::CheckpointProof>::success({digest, digest, digest});
        };
        callbacks.commit = [&, peer] { ++commits[peer]; return eawr::core::Result<void>::success(); };
        callbacks.refused = [&, peer](auto) { ++refusals[peer]; };
        sessions.back().enable_checkpoint_barrier(std::move(callbacks));
    }
    // Peer 1 seals its first batches and then stalls; the host runs ahead to the trigger tick, waits for the lagging peer's
    // drain, and refuses the barrier when its completeness deadline passes.
    std::uint64_t round = 0;
    for (; round < 3; ++round) { network.round = round; require(sessions[1].pump(round)); }
    for (; round < 2000 && refusals[0] == 0; ++round) { network.round = round; require(sessions[0].pump(round)); }
    expect(refusals[0] == 1 && !sessions[0].checkpoint_pending(), "the host refused the barrier its peer never joined");
    // Flood the lagging peer's inbox with nearer ordinary controls behind the host's drain and refusal: more than the queue holds.
    for (unsigned i = 0; i < 40; ++i) {
        std::vector<std::uint8_t> frame{net::checkpoint_drain_kind};
        for (const auto value : {std::uint64_t{1 + i % 5}, std::uint64_t{100 + i}}) for (unsigned byte = 0; byte < 8; ++byte)
            frame.push_back(static_cast<std::uint8_t>(value >> (8 * byte)));
        network.deliver(0, 1, frame);
    }
    for (; round < 6000 && !(adapters[0].tick == 40 && adapters[1].tick == 40); ++round) {
        network.round = round;
        for (unsigned peer = 0; peer < 2; ++peer) require(sessions[peer].pump(round));
    }
    expect(adapters[0].tick == 40 && adapters[1].tick == 40 && !sessions[1].checkpoint_pending(),
        "the lagging peer leaves the barrier and finishes the match: the host's refusal was never evicted");
    expect(refusals[0] == 1 && refusals[1] == 1 && commits[0] == 0 && commits[1] == 0,
        "the barrier is refused on both peers and nothing is committed");
}

// The early save queue is sized from the protocol and never evicts: a peer that loses any control of a barrier the host decided
// would wait in it with no timeout of its own. A lagging non-host peer holds, from the host, at most input_horizon() x 4 = 72
// controls (delay 8): with the queue exactly at that bound (the host's own drain for the barrier among them, plus its refusal on
// the refuse path) the peer still leaves the barrier on both the accept and the refuse path; one sender beyond the bound is a
// protocol violation refused as malformed, loudly.
void checkpoint_early_queue_at_the_bound(const bool accept, const unsigned synthetic, const bool violation) {
    FakeNetwork network(2);
    std::array<OpaqueAdapter, 2> adapters;
    std::array<unsigned, 2> commits{}, refusals{};
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}};
    for (unsigned peer = 0; peer < 2; ++peer) {
        adapters[peer].checkpoint_at = 6;
        net::SessionOptions options; options.input_delay = 8; options.final_tick_count = 40; options.completeness_timeout_ms = peer == 0 ? 500 : 5000; // only the host decides on its deadline
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
        net::CheckpointCallbacks callbacks;
        callbacks.capture = [&, peer](const auto&) {
            const auto digest = eawr::core::sha256(adapters[peer].canonical_state());
            return eawr::core::Result<net::CheckpointProof>::success({digest, digest, digest});
        };
        callbacks.commit = [&, peer] { ++commits[peer]; return eawr::core::Result<void>::success(); };
        callbacks.refused = [&, peer](auto) { ++refusals[peer]; };
        sessions.back().enable_checkpoint_barrier(std::move(callbacks));
    }
    const std::string mode = std::string(accept ? "accept" : "refuse") + (violation ? " beyond the bound" : " at the bound");
    std::uint64_t round = 0;
    for (; round < 3; ++round) { network.round = round; require(sessions[1].pump(round)); }
    // The host runs ahead to the trigger tick and begins the barrier (its drain waits in the lagging peer's queue). On the refuse
    // path it then times out and refuses; on the accept path the lagging peer resumes at once.
    for (; round < 2000 && !sessions[0].checkpoint_pending() && refusals[0] == 0; ++round) { network.round = round; require(sessions[0].pump(round)); }
    expect(sessions[0].checkpoint_pending(), "the host began the barrier (" + mode + ")");
    if (!accept) for (; round < 2000 && refusals[0] == 0; ++round) { network.round = round; require(sessions[0].pump(round)); }
    // Fill the lagging peer's queue from the host with distinct drain controls of the barrier before the trigger tick.
    for (unsigned i = 0; i < synthetic; ++i) {
        std::vector<std::uint8_t> frame{net::checkpoint_drain_kind};
        for (const auto value : {std::uint64_t{5}, std::uint64_t{100 + i}}) for (unsigned byte = 0; byte < 8; ++byte)
            frame.push_back(static_cast<std::uint8_t>(value >> (8 * byte)));
        network.deliver(0, 1, frame);
    }
    std::string failure;
    for (; round < 6000 && failure.empty() && !(adapters[0].tick == 40 && adapters[1].tick == 40); ++round) {
        network.round = round;
        for (unsigned peer = 0; peer < 2; ++peer) {
            const auto pumped = sessions[peer].pump(round);
            if (!pumped && failure.empty()) failure = pumped.error().code;
        }
    }
    if (violation) {
        expect(failure == net::session_errors::malformed, "a sender beyond the bound is refused as malformed (" + mode + "): " + failure);
        return;
    }
    expect(failure.empty() && adapters[0].tick == 40 && adapters[1].tick == 40 && !sessions[1].checkpoint_pending(),
        "the lagging peer leaves the barrier and the match finishes (" + mode + "): " + failure);
    expect(accept ? (commits[0] == 1 && commits[1] == 1 && refusals[0] == 0 && refusals[1] == 0)
                  : (commits[0] == 0 && commits[1] == 0 && refusals[0] == 1 && refusals[1] == 1),
        "both peers reach the same outcome (" + mode + ")");
}

void checkpoint_release_contracts() {
    // Delayed release, closed host before capture, dropped release, closed host
    // after proofs, and ordinary release all use the same real session pump.
    for (const unsigned mode : {0U, 1U, 2U, 3U, 4U}) {
        FakeNetwork network(2);
        std::array<OpaqueAdapter, 2> adapters;
        std::array<unsigned, 2> commits{}, refusals{}, captures{};
        std::array<std::uint64_t, 2> boundaries{};
        std::vector<std::unique_ptr<FakeTransport>> transports;
        std::vector<net::LockstepSession> sessions;
        const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}};
        network.fault = [mode](auto from, auto, std::span<const std::uint8_t> bytes) {
            FakeDelivery delivery;
            if (from == 0 && bytes.front() == net::checkpoint_release_kind && bytes.back() == 1) {
                if (mode == 0 || mode == 3) delivery.ordered_delay = 1000;
                if (mode == 2) delivery.drop = true;
            }
            return delivery;
        };
        for (unsigned peer = 0; peer < 2; ++peer) {
            adapters[peer].checkpoint_at = 5;
            net::SessionOptions options;
            options.input_delay = 3; options.final_tick_count = 8; options.completeness_timeout_ms = 500;
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
            net::CheckpointCallbacks callbacks;
            callbacks.capture = [&, peer](const auto&) {
                ++captures[peer];
                const auto digest = eawr::core::sha256(adapters[peer].canonical_state());
                return eawr::core::Result<net::CheckpointProof>::success({digest, digest, digest});
            };
            callbacks.commit = [&, peer] {
                ++commits[peer]; boundaries[peer] = adapters[peer].tick;
                return eawr::core::Result<void>::success();
            };
            callbacks.refused = [&, peer](auto) { ++refusals[peer]; };
            sessions.back().enable_checkpoint_barrier(std::move(callbacks));
        }
        bool held_past_timeout{}, ended{};
        std::uint64_t failed_tick{};
        for (std::uint64_t round = 0; round < 1200; ++round) {
            network.round = round;
            if (mode != 1 && !commits[0]) require(sessions[0].pump(round));
            // Pre-match loss must occur after the sealed trigger, before capture.
            if (mode == 1) {
                require(sessions[0].pump(round));
                if (sessions[1].checkpoint_pending()) network.open[0] = false;
            }
            if (mode == 3 && commits[0]) network.open[0] = false;
            const auto result = sessions[1].pump(round);
            if (!result) {
                ended = true; failed_tick = adapters[1].tick;
                expect((mode == 1 || mode == 3) && result.error().code == net::session_errors::stalled
                    && result.error().message.find("save barrier unresolved: host connection lost") != std::string::npos,
                    "host stream loss ends the session through the normal named connection-loss route");
                break;
            }
            if (round == 750) {
                held_past_timeout = commits[0] == 1 && commits[1] == 0 && sessions[1].checkpoint_pending();
                expect(refusals[0] == 0 && refusals[1] == 0, "delayed release cannot roll history back locally");
            }
            if (commits[1]) break;
        }
        if (mode == 2) {
            expect(held_past_timeout && captures[0] == 1 && captures[1] == 1 && commits[0] == 1 && commits[1] == 0,
                "dropped terminal release holds matching proofs without a local history decision");
            network.round = 121'200;
            const auto expired = sessions[1].pump(network.round);
            ended = !expired; failed_tick = adapters[1].tick;
            expect(!expired && expired.error().code == net::session_errors::stalled
                && expired.error().message.find("save barrier unresolved: host connection lost") != std::string::npos,
                "a dropped release ends participation after the bounded decision window");
        }
        if (mode == 1 || mode == 2 || mode == 3) {
            expect(ended && sessions[1].failure().has_value() && sessions[1].connection_lost_peer() == 0U
                && commits[1] == 0 && refusals[1] == 0,
                "unresolved save fails the session without committing or refusing the barrier");
            expect(!sessions[1].pump(121'201) && adapters[1].tick == failed_tick,
                "session failure is terminal and never advances or rewinds simulation");
            if (mode == 1) expect(captures[1] == 0, "pre-match host loss regression occurs before capture");
        } else {
            expect((mode != 0 || held_past_timeout) && commits[0] == 1 && commits[1] == 1,
                "normal and delayed host releases commit on both peers");
            expect(boundaries[0] == 8 && boundaries[1] == boundaries[0] && refusals[0] == 0 && refusals[1] == 0,
                "successful release preserves the same history boundary");
        }
    }
}

// #8954: a capture takes as long as the save is big, and it blocks its peer's pump. Simulated time: a capture moves the clock on by
// its cost, sends the busy notices the notifier thread would send, and lets the other peer pump unless that one captures too.
struct SlowCapture {
    const char* name{};
    std::array<std::uint64_t, 2> cost{}; // milliseconds per peer; the completeness timeout is 500
    std::uint64_t cutoff_delay{};        // the guest hears the cutoff this late, so it starts its capture this late
    bool lose_proof{};                   // the guest's proof never arrives
    bool chatter{};                      // and the guest keeps sending busy notices all the same
    bool agreed{true};
    std::uint64_t cap{300'000};
};
void checkpoint_slow_capture(const SlowCapture& plan) {
    const std::string label = std::string("slow capture, ") + plan.name + ": ";
    FakeNetwork network(2);
    std::array<OpaqueAdapter, 2> adapters;
    std::array<unsigned, 2> commits{}, refusals{};
    std::array<bool, 2> capturing{};
    std::uint64_t now{}, cutoff_sent{}, capture_started{}, capture_ended{}, refused_at{};
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}};
    network.fault = [&](auto from, auto, std::span<const std::uint8_t> bytes) {
        FakeDelivery value;
        // The leader has run to its own drain and waits when the guest's drain arrives: it knows the cutoff and could capture at once.
        if (from == 1 && bytes.front() == net::checkpoint_drain_kind) value.ordered_delay = 20;
        if (from == 0 && bytes.front() == net::checkpoint_cutoff_kind) { cutoff_sent = now; value.ordered_delay = plan.cutoff_delay; }
        if (from == 1 && bytes.front() == net::checkpoint_proof_kind) value.drop = plan.lose_proof;
        return value;
    };
    const auto notice = [&](const net::PeerIndex from) {
        std::vector<std::uint8_t> frame(9, 0); frame.front() = net::busy_notice_kind;
        network.deliver(from, 1U - from, frame);
    };
    for (unsigned peer = 0; peer < 2; ++peer) {
        adapters[peer].checkpoint_at = 5;
        net::SessionOptions options; options.final_tick_count = 25; options.completeness_timeout_ms = 500;
        options.busy_notice_ms = 0; options.busy_wait_cap_ms = plan.cap; // the notices come from this test
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
        net::CheckpointCallbacks callbacks;
        callbacks.capture = [&, peer](const auto&) {
            const auto began = now;
            if (peer == 0) capture_started = now;
            capturing[peer] = true;
            while (now - began < plan.cost[peer]) {
                now += 10; network.round = now;
                if (now % 100 < 10) for (net::PeerIndex busy = 0; busy < 2; ++busy) if (capturing[busy]) notice(busy);
                if (!capturing[1U - peer]) require(sessions[1U - peer].pump(now));
            }
            capturing[peer] = false;
            if (peer == 0) capture_ended = now;
            const auto digest = eawr::core::sha256(adapters[peer].canonical_state());
            return eawr::core::Result<net::CheckpointProof>::success({digest, digest, digest});
        };
        callbacks.commit = [&, peer] { ++commits[peer]; return eawr::core::Result<void>::success(); };
        callbacks.refused = [&, peer](auto) { ++refusals[peer]; if (peer == 0) refused_at = now; };
        sessions.back().enable_checkpoint_barrier(std::move(callbacks));
    }
    for (unsigned round = 0; round < 10'000 && !(adapters[0].tick == 25 && adapters[1].tick == 25); ++round) {
        ++now;
        if (plan.chatter && now % 100 == 0 && sessions[0].checkpoint_pending()) notice(1);
        for (unsigned peer = 0; peer < 2; ++peer) { network.round = now; require(sessions[peer].pump(now)); }
    }
    expect(adapters[0].tick == 25 && adapters[1].tick == 25 && adapters[0].state_hash() == adapters[1].state_hash(),
        label + "the match goes on after the barrier with equal states");
    expect(cutoff_sent != 0 && cutoff_sent < capture_started,
        label + "the leader lets the cutoff out before it captures, so the captures overlap");
    expect(commits[0] == (plan.agreed ? 1U : 0U) && commits[1] == commits[0] && refusals[0] == (plan.agreed ? 0U : 1U)
        && refusals[1] == refusals[0], label + (plan.agreed ? "both peers save" : "both peers refuse the save"));
    if (plan.agreed) return;
    const auto waited = refused_at - capture_ended;
    const auto limit = plan.chatter ? plan.cap : 500U;
    expect(waited >= limit && waited < limit + 100, label + "the leader gives up at the limit, counted from the end of its own capture: "
        + std::to_string(waited));
}
void checkpoint_slow_captures() {
    checkpoint_slow_capture({.name = "both longer than the timeout", .cost = {800, 800}});
    checkpoint_slow_capture({.name = "the guest starts late and takes ten timeouts", .cost = {800, 5000}, .cutoff_delay = 900});
    checkpoint_slow_capture({.name = "the leader takes longer than the guest's decision limit", .cost = {130'000, 800}});
    checkpoint_slow_capture({.name = "the guest takes longer than its own decision limit", .cost = {800, 130'000}, .cutoff_delay = 900});
    checkpoint_slow_capture({.name = "a silent guest", .cost = {800, 800}, .lose_proof = true, .agreed = false});
    checkpoint_slow_capture({.name = "a guest busy for ever", .cost = {800, 800}, .lose_proof = true, .chatter = true, .agreed = false, .cap = 3000});
}
// The shipped limits (30 s, 120 s, 300 s) and three players: the slow last one keeps the leader waiting. Neither it nor the other
// one, who is done long before, ends its own match, whatever the leader decides.
struct SlowThird {
    const char* name{};
    std::array<std::uint64_t, 3> cost{}; // milliseconds of capture per peer
    std::map<std::uint64_t, std::uint64_t> steps{}; // the slow player's completed tick -> how long its next step takes (the trigger is 5)
    std::uint64_t cutoff_delay{};
    unsigned players{3};
    bool slow_leader{}; // the steps are the leader's, not the last player's
    bool agreed{true};
};
void checkpoint_slow_third(const SlowThird& plan) {
    const std::string label = std::to_string(plan.players) + " players, " + plan.name + ": ";
    const unsigned slow = plan.slow_leader ? 0U : plan.players - 1;
    FakeNetwork network(plan.players);
    std::vector<OpaqueAdapter> adapters(plan.players);
    std::array<unsigned, 3> commits{}, refusals{};
    std::array<bool, 3> capturing{};
    std::array<std::uint64_t, 3> capture_started{}, capture_ended{};
    std::array<std::string, 3> ended;
    std::uint64_t now{}, refused_at{};
    auto steps = plan.steps;
    bool stepping{}, waited_for_step{};
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}, {{3}, true}};
    seats.resize(plan.players);
    network.fault = [&](auto from, auto, std::span<const std::uint8_t> bytes) {
        FakeDelivery value;
        if (from == 0 && bytes.front() == net::checkpoint_cutoff_kind) value.ordered_delay = plan.cutoff_delay;
        return value;
    };
    const auto pump = [&](const unsigned peer) {
        if (!ended[peer].empty()) return;
        if (const auto pumped = sessions[peer].pump(now); !pumped)
            ended[peer] = "ended at " + std::to_string(now) + " ms: " + pumped.error().message;
    };
    const auto advance = [&] { // a stretch in which at least one peer is busy and says so once a second
        now += 50; network.round = now;
        if (now % 1000 >= 50) return;
        std::vector<std::uint8_t> frame(9, 0); frame.front() = net::busy_notice_kind;
        for (net::PeerIndex busy = 0; busy < plan.players; ++busy)
            if (capturing[busy] || (busy == slow && stepping))
                for (net::PeerIndex to = 0; to < plan.players; ++to) if (to != busy) network.deliver(busy, to, frame);
    };
    for (unsigned peer = 0; peer < plan.players; ++peer) {
        adapters[peer].checkpoint_at = 5;
        net::SessionOptions options; options.final_tick_count = 25;
        options.busy_notice_ms = 0; // the notices come from this test
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
        net::CheckpointCallbacks callbacks;
        callbacks.capture = [&, peer](const auto&) {
            const auto began = now;
            capturing[peer] = true; capture_started[peer] = now;
            while (now - began < plan.cost[peer]) {
                advance();
                for (unsigned other = 0; other < plan.players; ++other) if (!capturing[other]) pump(other);
            }
            capturing[peer] = false; capture_ended[peer] = now;
            const auto digest = eawr::core::sha256(adapters[peer].canonical_state());
            return eawr::core::Result<net::CheckpointProof>::success({digest, digest, digest});
        };
        callbacks.commit = [&, peer] { ++commits[peer]; return eawr::core::Result<void>::success(); };
        callbacks.refused = [&, peer](auto) { ++refusals[peer]; if (peer == 0) refused_at = now; };
        sessions.back().enable_checkpoint_barrier(std::move(callbacks));
    }
    const auto done = [&] { return std::all_of(adapters.begin(), adapters.end(), [](const auto& row) { return row.tick == 25; }); };
    for (unsigned round = 0; round < 20'000 && !done(); ++round) {
        if (const auto step = steps.find(adapters[slow].tick); step != steps.end()) {
            stepping = true;
            const auto until = now + step->second;
            while (now < until) {
                advance();
                for (unsigned other = 0; other < plan.players; ++other) if (other != slow) pump(other);
                waited_for_step = waited_for_step || sessions[plan.slow_leader ? 1 : 0].checkpoint_pending();
            }
            stepping = false; steps.erase(step);
        }
        ++now; network.round = now;
        // The slow player first: it starts its capture before the leader, so the leader can finish its own meanwhile.
        for (unsigned peer = plan.players; peer-- > 0;) pump(peer);
    }
    for (unsigned peer = 0; peer < plan.players; ++peer) {
        const auto who = label + "player " + std::to_string(peer);
        expect(ended[peer].empty(), who + " stays in the match; " + ended[peer]);
        expect(adapters[peer].tick == 25 && adapters[peer].state_hash() == adapters[0].state_hash(), who + " plays on with the same state");
        expect(commits[peer] == (plan.agreed ? 1U : 0U) && refusals[peer] == (plan.agreed ? 0U : 1U), who + " has the agreed outcome");
    }
    expect(plan.steps.empty() || waited_for_step, label + "another player waits in the barrier during the slow player's step");
    for (unsigned peer = 1; plan.slow_leader && peer < plan.players; ++peer)
        expect(capture_ended[peer] != 0 && capture_ended[peer] < capture_started[0], label + "the leader captures after all the others are done");
    if (plan.agreed) return;
    expect(capture_ended[0] != 0 && capture_ended[0] < refused_at && refused_at < capture_ended[2], label + "the leader gives up while the third captures");
    const auto waited = refused_at - capture_ended[0];
    expect(waited >= 300'000 && waited < 301'000, label + "at the cap, counted from the end of its own capture: " + std::to_string(waited));
}
void checkpoint_slow_thirds() {
    checkpoint_slow_third({.name = "a capture of 130 s", .cost = {0, 0, 130'000}});
    checkpoint_slow_third({.name = "a step of 130 s before the trigger", .steps = {{4, 130'000}}, .cutoff_delay = 200});
    // The slow player knows the cutoff and still has ticks to run up to it: its own work must not count against the leader.
    checkpoint_slow_third({.name = "a step of 130 s before the cutoff", .steps = {{5, 2'000}, {6, 130'000}}});
    checkpoint_slow_third({.name = "three steps of 65 s before the cutoff", .steps = {{5, 65'000}, {6, 65'000}, {7, 65'000}}});
    checkpoint_slow_third({.name = "a step of 130 s before the cutoff", .steps = {{5, 2'000}, {6, 130'000}}, .players = 2});
    // The leader captures last and then has every answer: its own capture must not count in its wait for the next input.
    for (const unsigned players : {2U, 3U})
        checkpoint_slow_third({.name = "a leader that captures last, for 40 s", .cost = {40'000, 0, 0},
            .steps = {{5, 2'000}, {6, 20'000}}, .players = players, .slow_leader = true});
    checkpoint_slow_third({.name = "a capture beyond the cap after a long one of the leader", .cost = {100'000, 0, 500'000}, .agreed = false});
}
// The notices of the tests above for real: the session's own helper sends them while the capture holds the pump thread.
void checkpoint_capture_sends_busy_notices() {
    FakeNetwork network(2);
    std::array<OpaqueAdapter, 2> adapters;
    std::array<unsigned, 2> commits{};
    std::atomic<bool> capturing{};
    std::atomic<unsigned> notices{};
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    network.before_send = [&](auto from, auto, std::span<const std::uint8_t> bytes) {
        if (from == 1 && capturing && bytes.front() == net::busy_notice_kind) ++notices;
    };
    const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}};
    for (unsigned peer = 0; peer < 2; ++peer) {
        adapters[peer].checkpoint_at = 5;
        net::SessionOptions options; options.final_tick_count = 25; options.busy_notice_ms = 5;
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
        net::CheckpointCallbacks callbacks;
        callbacks.capture = [&, peer](const auto&) {
            if (peer == 1) {
                capturing = true;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                while (notices == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                capturing = false;
            }
            const auto digest = eawr::core::sha256(adapters[peer].canonical_state());
            return eawr::core::Result<net::CheckpointProof>::success({digest, digest, digest});
        };
        callbacks.commit = [&, peer] { ++commits[peer]; return eawr::core::Result<void>::success(); };
        sessions.back().enable_checkpoint_barrier(std::move(callbacks));
    }
    for (std::uint64_t round = 0; round < 400 && !(adapters[0].tick == 25 && adapters[1].tick == 25); ++round) {
        network.round = round;
        for (auto& session : sessions) require(session.pump(round));
    }
    expect(notices > 0, "a peer inside its save capture tells the others that it is busy");
    expect(commits[0] == 1 && commits[1] == 1 && adapters[0].tick == 25 && adapters[1].tick == 25, "and the save is agreed");
}

void chained_departures() {
    FakeNetwork network(4);
    std::array<OpaqueAdapter, 4> adapters;
    std::array<DepartureGate, 4> gates;
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    const std::vector<net::PeerSeat> roster{{{1}, true}, {{2}, true}, {{3}, true}, {{4}, true}};
    for (unsigned peer = 0; peer < 4; ++peer) {
        adapters[peer].recognize_departures = true;
        gates[peer].final_tick = 30;
        net::SessionOptions options; options.final_tick_count = 30; options.completeness_timeout_ms = 100;
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), roster, options, &gates[peer])));
        sessions.back().enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
    }
    std::uint64_t round{};
    auto cycle = [&] {
        network.round = round;
        for (unsigned peer = 0; peer < 4; ++peer)
            if (network.open[peer]) require(sessions[peer].pump(round));
        ++round;
    };
    for (unsigned i = 0; i < 4; ++i) cycle();
    network.open[0] = false;
    for (unsigned i = 0; i < 8; ++i) cycle();
    for (unsigned peer = 1; peer < 4; ++peer)
        expect(gates[peer].settled.size() == 1 && adapters[peer].tick == 0 && adapters[peer].executed.empty(),
            "first departure settles while its cutoff remains unapplied");
    network.open[1] = false;
    for (unsigned i = 0; i < 8; ++i) cycle();
    for (unsigned peer = 2; peer < 4; ++peer) {
        expect(gates[peer].settled.size() == 2 && gates[peer].settled[0].first == 0 && gates[peer].settled[1].first == 1,
            "second departure settles without the agreed but unapplied voter");
        gates[peer].allowed = true;
    }
    for (unsigned i = 0; i < 150; ++i) cycle();
    expect(adapters[2].tick == 30 && adapters[3].tick == 30 && adapters[2].state_hash() == adapters[3].state_hash(),
        "chained departures complete with equal survivor hashes beyond the agreement timeout");
    expect(adapters[2].executed == adapters[3].executed && adapters[2].executed.size() == 2
        && adapters[2].executed[0].key.seat == sim::SeatId{1} && adapters[2].executed[1].key.seat == sim::SeatId{2},
        "both synthetic departures execute once in canonical order");
}

// Hot join (#11147): the seat table grows by a vacant row at any moment of a departure agreement, also at different moments on two
// peers. The match plays exactly as without it, and the frontiers of the survivors stay equal.
void vacant_seat_during_departures() {
    const auto play = [](const std::optional<unsigned> grow_at, const unsigned lag) {
        FakeNetwork network(4);
        std::array<OpaqueAdapter, 4> adapters;
        std::vector<std::unique_ptr<FakeTransport>> transports;
        std::vector<net::LockstepSession> sessions;
        for (unsigned peer = 0; peer < 4; ++peer) {
            adapters[peer].recognize_departures = true;
            net::SessionOptions options; options.final_tick_count = 60; options.completeness_timeout_ms = 100;
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), {{{1}, true}, {{2}, true}, {{3}, true}, {{4}, true}}, options)));
            sessions.back().enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
        }
        const std::uint64_t since = 7;
        for (unsigned round = 0; round < 200; ++round) {
            network.round = round;
            if (round == 10) network.open[0] = false;
            if (round == 14) network.open[1] = false;
            if (grow_at && round == *grow_at) {
                expect(!sessions[2].add_vacant_seat({{9}, true}, since), "a seat without a transport peer is refused");
                network.inbox.emplace_back(); network.open.push_back(false);
                for (auto& row : network.frontier) row.push_back(0);
                network.frontier.emplace_back(5);
            }
            for (unsigned peer = 0; peer < 4; ++peer) {
                if (grow_at && round == *grow_at + (peer == 3 ? lag : 0U)) {
                    expect(!sessions[peer].add_vacant_seat({{2}, true}, since), "a seat that is in the table is refused");
                    expect(static_cast<bool>(sessions[peer].add_vacant_seat({{9}, true}, since)), "the running match takes a vacant seat");
                    expect(sessions[peer].seat_count() == 5, "one row more");
                }
                if (network.open[peer]) require(sessions[peer].pump(round));
            }
        }
        expect(adapters[2].tick == 60 && adapters[3].tick == 60 && adapters[2].executed == adapters[3].executed, "both survivors finish the same match");
        const auto left = require(sessions[2].recovery_frontier()), right = require(sessions[3].recovery_frontier());
        expect(left.peers.size() == (grow_at ? 5U : 4U) && left.peers.size() == right.peers.size(), "both tables have the row");
        for (std::size_t peer = 0; peer < std::min(left.peers.size(), right.peers.size()); ++peer)
            expect(left.peers[peer].next_seal == right.peers[peer].next_seal && left.peers[peer].departed == right.peers[peer].departed
                && left.peers[peer].producer_sequence == right.peers[peer].producer_sequence, "the survivors name one frontier");
        if (grow_at) expect(left.peers[4].departed && left.peers[4].next_seal == since && !left.peers[4].producer_sequence, "the row is a departed one");
        return adapters[2].state_hash();
    };
    const auto plain = play({}, 0);
    for (unsigned at = 5; at < 30; ++at) for (const unsigned lag : {0U, 1U, 5U})
        expect(play(at, lag) == plain, "a vacant seat changes nothing in the match (round " + std::to_string(at) + ", lag " + std::to_string(lag) + ")");
}

void target_timing_controls() {
    for (const auto kind : {net::timing_proposal_kind, net::timing_ready_kind}) for (const bool settled : {false, true}) {
        FakeNetwork network(3);
        std::array<OpaqueAdapter, 3> adapters;
        std::array<DepartureGate, 3> gates;
        std::vector<std::unique_ptr<FakeTransport>> transports;
        std::vector<net::LockstepSession> sessions;
        const std::vector<net::PeerSeat> roster{{{1}, true}, {{2}, true}, {{3}, true}};
        for (unsigned peer = 0; peer < 3; ++peer) {
            adapters[peer].recognize_departures = true;
            gates[peer].final_tick = 40;
            net::SessionOptions options; options.input_delay = 4; options.final_tick_count = 40;
            options.non_lan = true; options.adaptive_timing = net::AdaptiveTiming{0, true, {}};
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), roster, options, &gates[peer])));
            sessions.back().enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
        }
        std::uint64_t round{};
        auto cycle = [&] {
            network.round = round;
            for (unsigned peer = 0; peer < 3; ++peer)
                if (network.open[peer]) require(sessions[peer].pump(round));
            ++round;
        };
        for (unsigned i = 0; i < 4; ++i) cycle();
        network.open[0] = false;
        cycle(); // Both survivors propose; neither has received the other's vote.
        if (settled) for (unsigned i = 0; i < 8; ++i) cycle();
        expect(gates[2].settled.size() == (settled ? 1U : 0U), "target control exercises both sides of local settle");
        std::array<std::uint8_t, 17> control{};
        control[0] = kind; control[1] = 25; control[9] = 8;
        network.deliver(0, 2, control);
        for (unsigned i = 0; i < 8; ++i) cycle();
        expect(gates[2].settled.size() == 1 && adapters[2].tick == 0 && sessions[2].input_delay() == 4,
            "target timing control is dropped independently of acknowledgement drain order");
        gates[1].allowed = gates[2].allowed = true;
        for (unsigned i = 0; i < 80; ++i) cycle();
        expect(adapters[1].tick == 40 && adapters[2].tick == 40 && adapters[1].state_hash() == adapters[2].state_hash()
            && sessions[2].input_delay() == 4, "dropped target timing cannot introduce an unvoted delay change");
    }
}

void final_tick_departure_ack() {
    FakeNetwork network(3);
    std::array<OpaqueAdapter, 3> adapters;
    std::array<DepartureGate, 3> gates;
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    const std::vector<net::PeerSeat> roster{{{1}, true}, {{2}, true}, {{3}, true}};
    for (unsigned peer = 0; peer < 3; ++peer) {
        gates[peer].allowed = true; gates[peer].final_tick = 1;
        net::SessionOptions options; options.final_tick_count = 1;
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), roster, options, &gates[peer])));
        sessions.back().enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
    }
    for (std::uint64_t round = 0; round < 4; ++round) {
        network.round = round;
        for (auto& session : sessions) require(session.pump(round));
    }
    expect(adapters[2].tick == 1, "late departure vote arrives after the final simulation tick");
    unsigned acknowledgements{};
    network.before_send = [&](auto, auto, auto frame) { if (frame.front() == net::departure_ack_kind) ++acknowledgements; };
    const std::array<std::uint8_t, 14> proposal{net::departure_proposal_kind, 0, 0, 0, 0, 1};
    const std::array<std::uint8_t, 5> ready{net::departure_ready_kind};
    const std::array<std::uint8_t, 13> ack{net::departure_ack_kind};
    network.deliver(1, 2, proposal); network.deliver(1, 2, ready); network.deliver(1, 2, ack);
    network.round = 4;
    require(sessions[2].pump(4));
    require(sessions[2].pump(1000));
    expect(adapters[2].tick == 1 && gates[2].settled.empty() && acknowledgements == 0,
        "receive-path acknowledgements cannot finalize a departure beyond the final-tick return");
}

void deferred_departure_refusals() {
    for (const auto fault : {0U, 1U, 2U, 3U}) {
        FakeNetwork network(4);
        std::array<OpaqueAdapter, 4> adapters;
        std::array<DepartureGate, 4> gates;
        std::vector<std::unique_ptr<FakeTransport>> transports;
        std::vector<net::LockstepSession> sessions;
        const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}, {{3}, true}, {{4}, true}};
        for (unsigned peer = 0; peer < 4; ++peer) {
            adapters[peer].recognize_departures = true; gates[peer].final_tick = 30;
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            net::SessionOptions options; options.final_tick_count = 30; options.completeness_timeout_ms = 100;
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options, &gates[peer])));
            sessions.back().enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
        }
        network.fault = [fault](auto from, auto to, auto bytes) {
            FakeDelivery delivery;
            delivery.drop = from == 1 && to == 3 && bytes.front() == net::departure_ack_kind;
            if (fault == 0 && from == 2 && to == 3 && bytes.front() == net::departure_ack_kind) delivery.drop = true;
            return delivery;
        };
        for (unsigned round = 0; round < 16; ++round) {
            network.round = round;
            if (round == 4) network.open[0] = false;
            for (unsigned peer = 0; peer < 4; ++peer) if (network.open[peer]) require(sessions[peer].pump(round));
        }
        const auto original = adapters[3].state_hash();
        std::vector<std::uint8_t> frame{net::departure_proposal_kind, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0};
        if (fault == 2) { frame.resize(net::max_batch_bytes / 2 + 1, 0); frame[0] = net::departure_recovery_kind; }
        const auto count = fault == 0 ? 1U : fault == 1 ? 1025U : fault == 2 ? 2U : 0U;
        for (unsigned index = 0; index < count; ++index) network.deliver(2, 3, frame);
        if (fault == 3) network.open[1] = false;
        network.round = 17;
        auto result = sessions[3].pump(17);
        if (fault == 1) {
            for (unsigned round = 18; round < 22 && result; ++round) {
                network.round = round; result = sessions[3].pump(round);
            }
        }
        if (fault == 3) {
            expect(static_cast<bool>(result), "second loss waits for the original voter proof");
            const auto expired = sessions[3].pump(116);
            expect(!expired && expired.error().code == net::departure_errors::timeout,
                "a voter lost without its first acknowledgement causes bounded agreement refusal");
        } else {
            expect(result && transports[3]->link(2) == net::LinkState::closed && transports[3]->link(1) == net::LinkState::open,
                "deferred controls enforce sender proof, horizon frame budget and byte budget");
        }
        expect(adapters[3].tick == 0 && adapters[3].state_hash() == original, "deferred refusal preserves the simulation prefix");
    }
}

void adaptive_settled_departure(bool delayed_host_ack, bool delayed_other_ack) {
    const std::uint32_t count = delayed_other_ack ? 4U : 3U;
    FakeNetwork network(count);
    std::vector<OpaqueAdapter> adapters(count);
    std::vector<std::unique_ptr<FakeTransport>> transports;
    Monitor monitor;
    monitor.allowed = true;
    monitor.final_tick = 240;
    std::vector<net::LockstepSession> sessions;
    std::vector<std::vector<std::string>> hashes(count);
    std::vector<std::uint64_t> submitted(count, 1000);
    std::vector<unsigned> samples(count), departures(count);
    std::vector<std::uint64_t> cutoffs;
    std::vector<net::PeerSeat> roster;
    for (net::PeerIndex peer = 0; peer < count; ++peer) roster.push_back({sim::SeatId{peer + 1}, true});
    for (net::PeerIndex peer = 0; peer < count; ++peer) {
        adapters[peer].recognize_departures = true;
        net::SessionOptions options;
        options.input_delay = 4;
        options.final_tick_count = 240;
        options.completeness_timeout_ms = 10'000;
        options.non_lan = true;
        options.adaptive_timing = net::AdaptiveTiming{0, true, [&, peer](auto remote) {
            expect(peer == 0, "settled-departure policy samples only on the host");
            ++samples[remote];
            return std::optional<std::uint64_t>{remote == 2 ? 5000U : 330U};
        }};
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), roster, options,
            peer == 0 ? &monitor : nullptr)));
        sessions.back().enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
    }
    network.before_send = [&](auto, auto, auto bytes) {
        if (bytes.front() != net::departure_ack_kind) return;
        std::uint64_t cutoff{};
        for (unsigned i = 0; i < 8; ++i) cutoff |= static_cast<std::uint64_t>(bytes[5 + i]) << (8 * i);
        cutoffs.push_back(cutoff);
    };
    network.fault = [delayed_host_ack, delayed_other_ack](auto from, auto to, auto bytes) {
        FakeDelivery delivery;
        if (to == 1 && bytes.front() == net::departure_ack_kind) {
            if (from == 0 && delayed_host_ack) delivery.ordered_delay = 12;
            if (from == 3 && delayed_other_ack) delivery.ordered_delay = 20;
        }
        return delivery;
    };
    std::uint64_t round{};
    auto cycle = [&](bool include_target) {
        network.round = round;
        for (net::PeerIndex peer = 0; peer < count; ++peer) {
            if (!include_target && peer == 2) continue;
            const auto tick = adapters[peer].tick;
            if (tick < 210 && submitted[peer] != tick) {
                require(sessions[peer].submit([](auto key) {
                    return eawr::core::Result<std::vector<std::uint8_t>>::success({static_cast<std::uint8_t>(key.seat.value)});
                }));
                submitted[peer] = tick;
            }
            const auto pumped = require(sessions[peer].pump(round));
            if (pumped.completed) hashes[peer].push_back(pumped.completed->state_sha256);
            for (const auto& event : pumped.departure_events) {
                expect(event.key.tick == 133 && event.key.seat == sim::SeatId{3}, "settled departure preserves its cutoff");
                ++departures[peer];
            }
        }
        ++round;
    };
    while (round < 300 && adapters[0].tick < 123) cycle(true);
    expect(adapters[0].tick == 123, "settled-departure case reaches pre-cadence tick");
    monitor.allowed = false;
    // Seal the host's window while holding its execution; other peers reach 128
    // and seal through 132, the greatest batch reachable at the host's tick 123.
    while (round < 350 && (adapters[1].tick < 128 || adapters[2].tick < 128)) cycle(true);
    cycle(true);
    network.open[2] = false;
    for (unsigned i = 0; i < 8; ++i) cycle(false);
    expect(adapters[0].tick == 123 && cutoffs.size() == (count - 1) * (count - 2)
        && std::all_of(cutoffs.begin(), cutoffs.end(), [](auto cutoff) { return cutoff == 133; })
        && departures[0] == 0, "departure settles above the next cadence boundary before applying");
    if (!delayed_host_ack && !delayed_other_ack) {
        std::array<std::uint8_t, 17> late{};
        late[0] = net::timing_proposal_kind; late[1] = 165; late[9] = 8;
        network.deliver(2, 0, late);
        late[0] = net::timing_ready_kind;
        network.deliver(2, 1, late);
    }
    monitor.allowed = true;
    while (round < 1000 && std::any_of(adapters.begin(), adapters.end(), [&](const auto& adapter) {
        return &adapter != &adapters[2] && adapter.tick < 240;
    })) cycle(false);
    expect(samples[1] > 0 && samples[2] == 0, "agreed-but-unapplied departure contributes no RTT sample");
    for (net::PeerIndex peer = 0; peer < count; ++peer) {
        if (peer == 2) continue;
        expect(adapters[peer].tick == 240 && sessions[peer].input_delay() == 8,
            "survivors continue through agreed timing and departure without the removed voter");
        expect(departures[peer] == 1, "settled departure applies exactly once on every survivor");
        expect(hashes[0] == hashes[peer] && adapters[0].executed == adapters[peer].executed,
            "settled departure and timing preserve every survivor hash and accepted command");
    }
    expect(adapters[0].executed.size() == (count - 1) * 210 + 130,
        "recovery preserves all in-flight target commands and the synthetic quit");
}

class StatsTransport final : public net::MessageTransport {
public:
    StatsTransport(FakeNetwork& network, net::PeerIndex peer) : delegate_(network, peer) {}
    eawr::core::Result<void> send(net::PeerIndex peer, std::span<const std::uint8_t> bytes) override { return delegate_.send(peer, bytes); }
    std::optional<net::Received> poll() override { return delegate_.poll(); }
    net::LinkState link(net::PeerIndex peer) const override { return delegate_.link(peer); }
    net::PeerIndex self() const override { return delegate_.self(); }
    std::uint32_t peer_count() const override { return delegate_.peer_count(); }
    std::optional<net::LinkStats> link_stats(net::PeerIndex) const override { ++reads; return stats; }
    std::optional<net::LinkStats> stats{net::LinkStats{std::chrono::microseconds{330'000}, std::chrono::microseconds{330'000}, {}, 1, 0.0}};
    mutable unsigned reads{};
private:
    FakeTransport delegate_;
};

struct AdaptiveOpaque {
    FakeNetwork network;
    std::vector<OpaqueAdapter> adapters;
    std::vector<StatsTransport> transports;
    std::vector<net::LockstepSession> sessions;
    explicit AdaptiveOpaque(std::uint64_t timeout = 1000, bool override_provider = true,
        std::function<eawr::core::Result<void>(std::uint64_t, std::span<const std::uint8_t>)> retain = {},
        std::uint64_t initial_delay = 4, unsigned peers = 2, bool hold_on_expiry = false, std::uint32_t max_deferrals = 4,
        bool responsive = false)
        : network(peers), adapters(peers) {
        net::SessionOptions options;
        options.input_delay = initial_delay;
        options.final_tick_count = responsive ? 1200 : 500;
        options.non_lan = true;
        options.retain_timing_event = std::move(retain);
        options.completeness_timeout_ms = timeout;
        options.adaptive_timing = net::AdaptiveTiming{0, true, [](auto) { return std::optional<std::uint64_t>{330}; }};
        if (!override_provider) options.adaptive_timing->rtt_ms = {};
        options.adaptive_timing->hold_on_expiry = hold_on_expiry;
        options.adaptive_timing->max_deferrals = max_deferrals;
        options.adaptive_timing->responsive = responsive;
        transports.reserve(peers);
        std::vector<net::PeerSeat> roster;
        for (unsigned peer = 0; peer < peers; ++peer) {
            transports.emplace_back(network, peer);
            roster.push_back({sim::SeatId{peer + 1}, true});
        }
        for (unsigned peer = 0; peer < peers; ++peer)
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], transports[peer],
                roster, options)));
    }
};

void late_proposal_during_quit(unsigned count, unsigned delay_ms, bool departure_first, unsigned quitter,
    bool intervening_ready = false) {
    AdaptiveOpaque match(1000, true, {}, 4, count);
    auto& network = match.network;
    const auto quit = [](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); };
    for (unsigned peer = 0; peer < count; ++peer) {
        match.adapters[peer].recognize_departures = true;
        match.sessions[peer].enable_departures(quit);
    }
    bool delayed{}, voted{}, sealed{}, departure_started{};
    network.fault = [&](auto from, auto to, auto bytes) {
        FakeDelivery delivery;
        if (from == 0 && to == 1 && bytes.front() == net::timing_proposal_kind) {
            delayed = true;
            delivery.ordered_delay = delay_ms;
        }
        // Either another vote reaches seat 1 first or it sees the closure
        // before any timing frames. The host can recover the sealed quit.
        if (bytes.front() == net::timing_ready_kind) {
            if (from == quitter) voted = true;
            if (departure_first && from != 0 && to == 1) delivery.ordered_delay = delay_ms + 10;
            // In four seats a survivor's READY can arrive between closure and the host proposal.
            if (intervening_ready && from == 2 && to == 1) delivery.ordered_delay = delay_ms / 2;
        }
        if (from == quitter && bytes.front() == net::sealed_batch_kind && !require(net::decode_batch(bytes)).commands.empty())
            sealed = true;
        if (from == 1 && bytes.front() == net::departure_proposal_kind) departure_started = true;
        return delivery;
    };
    std::optional<sim::SeatCommandKey> key;
    std::vector<unsigned> departures(count);
    std::vector<bool> activated(count);
    for (network.round = 0; network.round < 1200; ++network.round) {
        if (voted && !key) key = require(match.sessions[quitter].submit(quit));
        // The host's ordered stream delivers its final batch to seat 1 with
        // the proposal. Closing earlier would simulate an unannounced loss.
        if (sealed && (quitter != 0 || network.round >= network.frontier[0][1])) network.open[quitter] = false;
        for (unsigned peer = 0; peer < count; ++peer) {
            if ((peer == quitter && sealed) || match.adapters[peer].tick == 500) continue;
            const auto result = match.sessions[peer].pump(network.round);
            if (!result) {
                std::cerr << "late proposal seats=" << count << " delay=" << delay_ms << " peer=" << peer
                          << " departure_first=" << departure_first << " " << result.error().message << '\n';
                expect(false, "a late proposal crossing a quit must not end a survivor's match");
                return;
            }
            if (match.adapters[peer].tick == 166) activated[peer] = match.sessions[peer].input_delay() == 8;
            for (const auto& event : result.value().departure_events) {
                expect(event.key == key && event.reason == net::DepartureReason::quit, "only the sealed quitter leaves");
                ++departures[peer];
            }
        }
    }
    expect(delayed && voted && sealed && (!departure_first || departure_started), "late proposal races a voted quit");
    const auto& survivor = match.adapters[quitter == 0 ? 1 : 0];
    for (unsigned peer = 0; peer < count; ++peer) {
        if (peer == quitter) continue;
        expect(departures[peer] == 1 && match.adapters[peer].tick == 500 && activated[peer],
            "each survivor applies the agreed delay and finishes with exactly one departure");
        expect(match.adapters[peer].executed == survivor.executed
            && match.adapters[peer].state_hash() == survivor.state_hash(), "survivors agree after the quit");
    }
}

void input_wait_and_receipt_diagnostics() {
    class ObservedTransport final : public net::MessageTransport {
    public:
        explicit ObservedTransport(FakeNetwork& network) : delegate(network, 0) {}
        FakeTransport delegate;
        bool queued{};
        eawr::core::Result<void> send(net::PeerIndex to, std::span<const std::uint8_t> bytes) override { return delegate.send(to, bytes); }
        std::optional<net::Received> poll() override {
            auto frame = delegate.poll();
            if (frame) frame->received_at = std::chrono::steady_clock::now() - std::chrono::milliseconds(10);
            return frame;
        }
        net::LinkState link(net::PeerIndex peer) const override { return delegate.link(peer); }
        net::PeerIndex self() const override { return 0; }
        std::uint32_t peer_count() const override { return 2; }
        std::size_t queued_received(net::PeerIndex) const override { return queued ? 1 : 0; }
    };
    FakeNetwork network(2);
    std::array<OpaqueAdapter, 2> adapters;
    ObservedTransport local(network);
    FakeTransport remote(network, 1);
    Monitor monitor; monitor.allowed = true; monitor.final_tick = 100;
    const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}};
    auto first = require(net::LockstepSession::create(adapters[0], local, seats, {}, &monitor));
    auto second = require(net::LockstepSession::create(adapters[1], remote, seats));
    require(first.pump(0));
    expect(first.wait_kind(true, false) == net::SessionWaitKind::batch, "missing input without a decoded backlog is a peer-batch wait");
    local.queued = true;
    expect(first.wait_kind(true, false) == net::SessionWaitKind::queued, "a decoded backlog is a separate consumption wait");
    local.queued = false;
    expect(first.wait_kind(false, false) == net::SessionWaitKind::none, "cadence holds are not network stalls");
    monitor.missing_voters = {1};
    expect(first.wait_kind(true, false) == net::SessionWaitKind::hash, "hash-voter barriers have their own cause");
    expect(first.wait_kind(true, true) == net::SessionWaitKind::hash,
        "a tick opening a hash exchange starts its wait at the completed boundary");
    monitor.missing_voters.clear();
    network.round = 1; require(second.pump(1));
    network.round = 2; const auto pumped = require(first.pump(2));
    expect(first.wait_kind(true, pumped.completed.has_value()) == net::SessionWaitKind::none, "a completed tick is not a stall");
    const auto& receipt = first.input_receipts(1);
    expect(receipt.samples > 0 && receipt.max_us >= 10'000 && receipt.total_us >= receipt.samples * 10'000,
        "each accepted sealed batch retains its local receive-to-consume age outside canonical state");
}

// #4263: a seat that stood still itself (a suspended process) must not name a healthy peer on its first pump. The frames that
// are on their way get one full deadline; a peer that stays silent is still lost, however often this seat stands still.
void own_standstill_is_not_a_peers_silence() {
    enum class Case { late, silent, silent_and_suspended_again };
    for (const auto mode : {Case::late, Case::silent, Case::silent_and_suspended_again}) {
        FakeNetwork network(3);
        std::array<OpaqueAdapter, 3> adapters;
        std::vector<std::unique_ptr<FakeTransport>> transports;
        std::vector<net::LockstepSession> sessions;
        const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}, {{3}, true}};
        bool held{};
        network.fault = [&](auto from, auto to, std::span<const std::uint8_t>) {
            FakeDelivery delivery;
            if (held && from == 1 && to == 2) {
                delivery.ordered_delay = 45'100;
                delivery.drop = mode != Case::late;
            }
            return delivery;
        };
        for (unsigned peer = 0; peer < 3; ++peer) {
            net::SessionOptions options; options.final_tick_count = 60;
            if (peer != 2) options.completeness_timeout_ms = 100'000'000; // only the suspended seat's own deadline is under test
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
        }
        std::uint64_t now{};
        const auto round = [&] {
            network.round = ++now;
            for (auto& session : sessions) require(session.pump(now));
        };
        while (adapters[2].tick < 10) round();
        held = true;
        for (unsigned i = 0; i < 50; ++i) round();
        const auto stuck = adapters[2].tick;
        expect(stuck < 60 && sessions[2].wait_kind(true, false) == net::SessionWaitKind::batch, "the seat waits for a late batch when it is suspended");
        now += 45'000; network.round = now;
        const auto resumed = now;
        expect(sessions[2].pump(now).has_value() && adapters[2].tick == stuck, "the first pump after the standstill blames nobody");
        if (mode == Case::late) {
            held = false;
            for (unsigned i = 0; i < 1'000 && adapters[2].tick < 60; ++i) round();
            expect(adapters[0].tick == 60 && adapters[1].tick == 60 && adapters[2].tick == 60
                && adapters[2].state_hash() == adapters[0].state_hash() && adapters[2].state_hash() == adapters[1].state_hash(),
                "the late batch arrives and every seat finishes with the same state");
            continue;
        }
        if (mode == Case::silent) {
            while (now < resumed + 29'999) { now += 1'000; now = std::min(now, resumed + 29'999); network.round = now; require(sessions[2].pump(now)); }
            ++now;
        } else now += 45'000;
        network.round = now;
        const auto lost = sessions[2].pump(now);
        expect(!lost && lost.error().code == net::session_errors::stalled && sessions[2].connection_lost_peer() == 1U,
            mode == Case::silent ? "a silent peer is lost one deadline after the standstill" : "a second standstill on the same tick grants no further deadline");
    }
}

void responsive_campaign_timing() {
    std::vector<std::pair<std::uint64_t, std::vector<std::uint8_t>>> retained;
    AdaptiveOpaque match(1000, false, [&](auto tick, auto bytes) {
        retained.emplace_back(tick, std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
        return eawr::core::Result<void>::success();
    }, 3, 2, true, 4, true);
    std::array<std::vector<std::uint64_t>, 2> changes;
    for (std::uint64_t round = 0; round < 4000 && (match.adapters[0].tick < 1200 || match.adapters[1].tick < 1200); ++round) {
        match.network.round = round;
        for (unsigned peer = 0; peer < 2; ++peer) {
            if (match.adapters[peer].tick >= 80) match.transports[peer].stats->smoothed_rtt = std::chrono::microseconds{0};
            const auto delay = match.sessions[peer].input_delay();
            const auto tick = match.adapters[peer].tick;
            require(match.sessions[peer].pump(round));
            if (delay != match.sessions[peer].input_delay()) changes[peer].push_back(tick);
            if (tick >= 80 && tick < 1024) expect(match.sessions[peer].input_delay() == 8,
                "a recovered link retains the larger lead for four slow policy samples");
        }
    }
    expect(changes[0] == std::vector<std::uint64_t>{45, 1061} && changes[1] == changes[0],
        "campaign raises on the first fast policy pass and lowers slowly at identical voted boundaries");
    expect(retained.size() == 4 && retained[0] == retained[1] && retained[2] == retained[3],
        "both peers retain identical immutable timing controls for each activation");
    expect(match.adapters[0].state_hash() == match.adapters[1].state_hash(), "responsive peers retain identical canonical hashes");
}

std::vector<std::uint8_t> timing_frame(std::uint8_t kind, std::uint64_t tick, std::uint64_t delay) {
    std::vector<std::uint8_t> bytes{kind};
    for (const auto value : {tick, delay}) for (unsigned i = 0; i < 8; ++i)
        bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    return bytes;
}

void adaptive_transition_proposal() {
    FakeNetwork network(2);
    std::array<OpaqueAdapter, 2> adapters;
    std::array<FakeTransport, 2> transports{{FakeTransport(network, 0), FakeTransport(network, 1)}};
    Monitor gate;
    gate.allowed = true;
    gate.final_tick = 900;
    std::vector<net::LockstepSession> sessions;
    std::array<std::vector<std::string>, 2> hashes;
    std::array<std::vector<std::pair<std::uint64_t, std::uint64_t>>, 2> changes;
    net::SessionOptions options;
    options.input_delay = 20;
    options.final_tick_count = 900;
    options.non_lan = true;
    options.adaptive_timing = net::AdaptiveTiming{0, true, [&](auto) {
        return std::optional<std::uint64_t>{adapters[0].tick < 700 ? 0U : 330U};
    }};
    for (unsigned peer = 0; peer < 2; ++peer)
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], transports[peer],
            {{sim::SeatId{1}, true}, {sim::SeatId{2}, true}}, options, peer == 1 ? &gate : nullptr)));
    std::uint64_t round{};
    auto cycle = [&] {
        network.round = round;
        for (unsigned peer = 0; peer < 2; ++peer) {
            const auto tick = adapters[peer].tick;
            const auto delay = sessions[peer].input_delay();
            const auto result = require(sessions[peer].pump(round));
            if (result.completed) hashes[peer].push_back(result.completed->state_sha256);
            if (sessions[peer].input_delay() != delay) changes[peer].push_back({tick, sessions[peer].input_delay()});
        }
        ++round;
    };
    while (round < 1000 && adapters[1].tick < 764) cycle();
    expect(adapters[0].tick == 764 && adapters[1].tick == 764, "transition case reaches the retained old-delay window");
    gate.allowed = false;
    while (round < 1050 && adapters[0].tick < 769) cycle();
    cycle(); // Host's new proposal arrives while receiver is still below retain_until=767.
    expect(adapters[1].tick == 764 && sessions[1].input_horizon() == net::sealed_input_horizon(20),
        "lagging receiver accepts a later activation while retaining the prior envelope");
    gate.allowed = true;
    while (round < 1400 && (adapters[0].tick < 900 || adapters[1].tick < 900)) cycle();
    expect(adapters[0].tick == 900 && adapters[1].tick == 900 && hashes[0] == hashes[1],
        "successive timing events agree despite retention-boundary receive skew");
    expect(changes[0] == std::vector<std::pair<std::uint64_t, std::uint64_t>>{{725, 4}, {805, 8}}
        && changes[1] == changes[0], "later event activates beyond the prior transition on both peers");
}

void adaptive_wire_and_gate() {
    {
        FakeNetwork network(3);
        OpaqueAdapter adapter;
        FakeTransport transport(network, 1);
        net::SessionOptions options;
        options.input_delay = 4;
        options.final_tick_count = 500;
        options.non_lan = true;
        options.adaptive_timing = net::AdaptiveTiming{};
        auto session = require(net::LockstepSession::create(adapter, transport,
            {{sim::SeatId{1}, true}, {sim::SeatId{2}, true}, {sim::SeatId{3}, true}}, options));
        session.enable_departures([](auto key) {
            return eawr::core::Result<std::vector<std::uint8_t>>::success({static_cast<std::uint8_t>(key.seat.value)});
        });
        network.open[2] = false;
        require(session.pump(0)); // Peer 0's vote is absent, so departure remains open.
        network.deliver(0, 1, timing_frame(net::timing_proposal_kind, 40, 8));
        network.round = 1;
        const auto result = session.pump(1);
        expect(result && transport.link(0) == net::LinkState::closed
            && adapter.tick == 0 && session.input_delay() == 4, "timing proposal before departure ack closes the sender");
    }
    for (const auto kind : {net::timing_proposal_kind, net::timing_ready_kind}) {
        AdaptiveOpaque match;
        std::vector<std::uint8_t> oversized(net::max_batch_bytes + 6);
        oversized.front() = kind;
        match.network.deliver(1, 0, oversized);
        match.network.round = 1;
        const auto result = match.sessions[0].pump(1);
        expect(!result && result.error().code == net::timing_errors::malformed,
            "oversized timing envelope uses reserved timing diagnostic");
    }
    for (const bool departures : {false, true}) for (const bool ready : {false, true}) {
        AdaptiveOpaque match(1000, true, {}, 4, departures && ready ? 3U : 2U);
        if (departures) for (unsigned peer = 0; peer < match.sessions.size(); peer += 2) {
            match.adapters[peer].recognize_departures = ready;
            match.sessions[peer].enable_departures([ready](auto key) {
                return eawr::core::Result<std::vector<std::uint8_t>>::success({static_cast<std::uint8_t>(ready ? 0 : key.seat.value)});
            });
        }
        match.network.fault = [ready](auto from, auto to, auto bytes) {
            FakeDelivery delivery;
            delivery.drop = !ready && from == 1 && to == 0 && bytes.front() == net::timing_ready_kind;
            return delivery;
        };
        std::uint64_t round{};
        for (; round < 200 && match.adapters[0].tick < 140; ++round) {
            match.network.round = round;
            for (auto& session : match.sessions) require(session.pump(round));
        }
        expect(match.adapters[0].tick == 140, "failed-voter case reaches pending timing agreement");
        match.network.open[1] = false;
        match.network.round = round;
        const auto result = match.sessions[0].pump(round);
        if (departures && ready) {
            expect(static_cast<bool>(result), "retained timing opens a vote between two survivors");
            std::array<bool, 3> departed{};
            for (unsigned attempt = 0; attempt < 32 && !(departed[0] && departed[2]); ++attempt) {
                match.network.round = ++round;
                for (const auto peer : {0U, 2U}) {
                    const auto pumped = require(match.sessions[peer].pump(round));
                    for (const auto& event : pumped.departure_events)
                        if (event.key.seat == sim::SeatId{2}) departed[peer] = true;
                }
            }
            expect(departed[0] && departed[2] && match.sessions[0].input_delay() == 4
                && match.sessions[2].input_delay() == 4, "retained timing permits the agreed voter departure");
            match.network.round = ++round;
            for (const auto peer : {0U, 2U})
                expect(static_cast<bool>(match.sessions[peer].pump(round)), "retained event survives subsequent departure pumping");
            continue;
        }
        if (departures) {
            // #10791: a sole survivor's departure no longer waits for a vote nobody can cast. The departure rules answer
            // at once (here: a lost connection), and the unagreed delay is still never applied.
            expect(!result && result.error().code == net::session_errors::stalled,
                "a sole survivor's departure rules decide instead of the vote clock");
            expect(match.adapters[0].tick == 140 && match.sessions[0].input_delay() == 4,
                "missing timing proof never steps or applies the proposed delay");
            const auto repeated = match.sessions[0].pump(round + 1);
            expect(!repeated && repeated.error().code == net::session_errors::stalled, "the departure refusal is latched");
            continue;
        }
        expect(!result && result.error().code == net::timing_errors::agreement,
            "closed timing voter fails before and after readiness, including departure overlap");
        expect(match.adapters[0].tick == 140 && match.sessions[0].input_delay() == 4,
            "failed timing voter never advances or applies the proposed delay");
        const auto repeated = match.sessions[0].pump(round + 1);
        expect(!repeated && repeated.error().code == net::timing_errors::agreement, "failed timing voter diagnostic is latched");
    }
    {
        AdaptiveOpaque match(1000, false, {}, 2);
        match.transports[0].stats = net::LinkStats{{}, {}, {}, 1, 0.0};
        std::array<std::optional<std::uint64_t>, 2> applied;
        for (std::uint64_t round = 0; round < 140; ++round) {
            match.network.round = round;
            for (unsigned peer = 0; peer < 2; ++peer) {
                const auto tick = match.adapters[peer].tick;
                const auto delay = match.sessions[peer].input_delay();
                require(match.sessions[peer].pump(round));
                if (delay != match.sessions[peer].input_delay()) applied[peer] = tick;
            }
        }
        expect(applied[0] == 85 && applied[1] == applied[0] && match.sessions[0].input_delay() == 4,
            "initial platform R=1 evaluates at 64 and applies low-ping R=2/A=4 at the agreed future tick");
    }
    {
        AdaptiveOpaque match;
        net::SessionOptions lan;
        lan.adaptive_timing = net::AdaptiveTiming{};
        const auto result = net::LockstepSession::create(match.adapters[0], match.transports[0],
            {{sim::SeatId{1}, true}, {sim::SeatId{2}, true}}, lan);
        expect(!result && result.error().code == net::timing_errors::options, "LAN policy excludes adaptive timing");
        const auto increase = timing_frame(net::timing_proposal_kind, 165, 8);
        expect(!match.sessions[0].replay_timing_control(increase), "replay cannot apply a future timing event early");
        match.adapters[0].tick = 165;
        require(match.sessions[0].replay_timing_control(increase));
        require(match.sessions[0].replay_timing_control(increase));
        expect(match.sessions[0].input_delay() == 8, "immutable catch-up control applies once at original tick");
        expect(!match.sessions[0].replay_timing_control(timing_frame(net::timing_proposal_kind, 165, 6)),
            "catch-up rejects contradictory control at the same tick");
        match.adapters[0].tick = 293;
        require(match.sessions[0].replay_timing_control(timing_frame(net::timing_proposal_kind, 293, 4)));
        expect(match.sessions[0].input_delay() == 4 && match.sessions[0].input_horizon() == net::sealed_input_horizon(8),
            "catch-up decrease preserves the immutable transition horizon");
        match.adapters[0].tick = 311;
        expect(match.sessions[0].input_horizon() == net::sealed_input_horizon(4), "catch-up transition drains at original boundary");
    }
    {
        AdaptiveOpaque match(1000, false);
        unsigned proposals{};
        match.network.before_send = [&](auto, auto, auto bytes) { if (bytes.front() == net::timing_proposal_kind) ++proposals; };
        match.adapters[0].tick = 165;
        require(match.sessions[0].replay_timing_control(timing_frame(net::timing_proposal_kind, 165, 8)));
        match.transports[0].stats = net::LinkStats{{}, {}, {}, 1, 0.0};
        match.adapters[0].tick = 200;
        require(match.sessions[0].pump(1));
        expect(proposals == 0, "catch-up does not invent an off-cadence host policy pass");
        match.adapters[0].tick = 256;
        require(match.sessions[0].pump(2));
        expect(proposals == 1, "catch-up host resumes on the original global policy boundary");
    }
    {
        unsigned retained{};
        AdaptiveOpaque match(1000, true, [&](auto, auto) {
            ++retained;
            eawr::core::Diagnostic error;
            error.code = "EAWR-TEST-RETENTION";
            error.message = "synthetic retention failure";
            return eawr::core::Result<void>::failure(std::move(error));
        });
        bool failed{};
        for (std::uint64_t round = 0; round < 200 && !failed; ++round) {
            match.network.round = round;
            for (auto& session : match.sessions) {
                const auto result = session.pump(round);
                if (!result) {
                    expect(result.error().code == "EAWR-TEST-RETENTION", "retention failure prevents publishing timing change");
                    failed = true;
                    break;
                }
            }
        }
        expect(failed && retained == 1 && match.sessions[0].input_delay() == 4, "failed retention keeps active delay intact");
    }
    for (const bool measured : {false, true}) {
        AdaptiveOpaque match(1000, false);
        if (!measured) match.transports[0].stats.reset();
        for (std::uint64_t round = 0; round < 650; ++round) {
            match.network.round = round;
            for (auto& session : match.sessions) require(session.pump(round));
        }
        expect(match.sessions[0].input_delay() == (measured ? 8U : 4U)
            && match.sessions[1].input_delay() == match.sessions[0].input_delay(), "transport stats drive host policy; unknown RTT defers it");
        expect(match.transports[0].reads > 0 && match.transports[1].reads == 0, "only host samples real transport stats");
    }
    for (const std::string fault : {"unauthorized", "truncated", "delay", "horizon", "conflict"}) {
        AdaptiveOpaque match;
        auto frame = timing_frame(net::timing_proposal_kind, fault == "horizon" ? 5U : 40U, fault == "delay" ? 2U : 8U);
        if (fault == "truncated") frame.pop_back();
        const auto target = fault == "unauthorized" ? 0U : 1U;
        match.network.deliver(1 - target, target, frame);
        if (fault == "conflict") match.network.deliver(0, 1, timing_frame(net::timing_ready_kind, 40, 6));
        match.network.round = 1;
        const auto result = match.sessions[target].pump(1);
        expect(!result && result.error().code == (fault == "truncated" || fault == "delay"
            ? net::timing_errors::malformed : net::timing_errors::agreement), "adaptive wire refusal: " + fault);
    }
    for (const bool expire : {false, true}) {
        AdaptiveOpaque match(expire ? 100 : 1000);
        match.network.fault = [](auto from, auto to, auto frame) {
            FakeDelivery delivery;
            delivery.drop = from == 1 && to == 0 && frame[0] == net::timing_ready_kind;
            return delivery;
        };
        bool failed{};
        for (std::uint64_t round = 0; round < 350; ++round) {
            match.network.round = round;
            for (unsigned peer = 0; peer < 2; ++peer) {
                const auto result = match.sessions[peer].pump(round);
                if (!result) {
                    expect(expire && result.error().code == net::timing_errors::timeout, "missing timing vote expires explicitly");
                    failed = true;
                    break;
                }
            }
            if (failed) break;
            if (!expire && match.adapters[0].tick == 165 && round > 230) break;
        }
        expect(match.adapters[0].tick == 165 && match.sessions[0].input_delay() == 4,
            "missing readiness holds the exact event tick without applying delay");
        if (expire) expect(failed, "silent timing voter fails closed");
        else {
            match.network.fault = {};
            match.network.deliver(1, 0, timing_frame(net::timing_ready_kind, 165, 8));
            for (std::uint64_t round = match.network.round + 1; round < 900; ++round) {
                match.network.round = round;
                for (auto& session : match.sessions) require(session.pump(round));
                if (match.adapters[0].tick == 500 && match.adapters[1].tick == 500) break;
            }
            expect(match.adapters[0].tick == 500 && match.adapters[1].tick == 500
                && match.sessions[0].input_delay() == 8 && match.sessions[1].input_delay() == 8,
                "delayed readiness resumes both peers losslessly");
        }
    }
}

// A timing vote that outlives its deadline while every voter stream is open keeps the current delay and keeps
// waiting (hold_on_expiry), then completes when the vote arrives; a closed voter stream still fails closed.
void adaptive_hold_on_expiry() {
    enum class Case { release, closed, connecting, no_holds };
    for (const auto mode : {Case::release, Case::closed, Case::connecting, Case::no_holds}) {
        AdaptiveOpaque match(100, true, {}, 4, 2, true, mode == Case::no_holds ? 0U : 4U);
        bool released{};
        match.network.fault = [&released](auto from, auto to, auto bytes) {
            FakeDelivery delivery;
            delivery.drop = !released && from == 1 && to == 0 && bytes.front() == net::timing_ready_kind;
            return delivery;
        };
        bool failed{};
        std::string code;
        std::uint64_t round{};
        // The vote clock starts when the agreement opens, ahead of the event tick, so it expires before the input
        // wait at the event tick does: that window is where a late vote used to end the match.
        for (; round < 450 && !failed && (mode != Case::release || match.sessions[0].timing_deferrals() == 0); ++round) {
            match.network.round = round;
            if (mode == Case::closed && round == 300) match.network.open[1] = false;
            if (mode == Case::connecting && round == 150) match.network.connecting_peer = 1;
            for (auto& session : match.sessions) {
                const auto pumped = session.pump(round);
                if (!pumped) { failed = true; code = pumped.error().code; }
            }
        }
        if (mode == Case::closed) {
            expect(failed, "a closed timing voter stream still fails closed with hold_on_expiry");
            continue;
        }
        if (mode == Case::connecting) {
            expect(failed && code == net::timing_errors::timeout && match.sessions[0].timing_deferrals() == 0,
                "a voter stream that is still connecting is not open: the expired vote fails closed, never held");
            continue;
        }
        if (mode == Case::no_holds) {
            expect(failed && code == net::timing_errors::timeout && match.sessions[0].timing_deferrals() == 0,
                "the hold is bounded by max_deferrals: with none left the expired vote fails closed");
            continue;
        }
        expect(!failed && match.sessions[0].timing_deferrals() >= 1,
            "an expired timing vote on an open stream is counted, not fatal");
        expect(match.sessions[0].input_delay() == 4, "the held vote keeps the current delay");
        released = true;
        match.network.deliver(1, 0, timing_frame(net::timing_ready_kind, 165, 8));
        for (std::uint64_t later = round; later < 1500; ++later) {
            match.network.round = later;
            for (auto& session : match.sessions) require(session.pump(later));
            if (match.adapters[0].tick == 500 && match.adapters[1].tick == 500) break;
        }
        expect(match.adapters[0].tick == 500 && match.adapters[1].tick == 500
            && match.sessions[0].input_delay() == 8 && match.sessions[1].input_delay() == 8,
            "the held vote completes and applies the proposed delay on both peers");
    }
}

// A joiner that leaves while a delay change is being agreed never casts its vote. The departure waits for that vote and
// the vote for the departed seat, so the host must settle it: at once, by the departure rules, never by the vote clock.
void adaptive_leave_before_the_vote() {
    enum class Case { campaign, skirmish, announced };
    // Responsive (galactic) proposals start at tick 8, fixed-cadence (skirmish) ones at tick 128 with this delay.
    for (const bool responsive : {true, false}) for (const auto mode : {Case::campaign, Case::skirmish, Case::announced})
    for (const bool stalled_at_change : {false, true}) {
        // A held peer seals nothing more, so an announced leave is only staged while it still runs.
        if (mode == Case::announced && stalled_at_change) continue;
        FakeNetwork network(2);
        std::array<OpaqueAdapter, 2> adapters;
        std::vector<std::unique_ptr<FakeTransport>> transports;
        std::vector<net::LockstepSession> sessions;
        const std::vector<net::PeerSeat> roster{{{1}, true}, {{2}, true}};
        for (unsigned peer = 0; peer < 2; ++peer) {
            adapters[peer].recognize_departures = true;
            net::SessionOptions options;
            options.input_delay = 4; options.final_tick_count = 400; options.completeness_timeout_ms = 500;
            options.non_lan = true;
            options.adaptive_timing = net::AdaptiveTiming{0, true, [](auto) { return std::optional<std::uint64_t>{330}; }, true};
            options.adaptive_timing->responsive = responsive;
            if (mode == Case::campaign) options.unconfirmed_departure = net::UnconfirmedDeparture::continue_alone;
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), roster, options)));
            sessions.back().enable_departures([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); });
        }
        network.fault = [](auto from, auto, auto bytes) {
            FakeDelivery delivery;
            delivery.drop = from == 1 && bytes.front() == net::timing_ready_kind;
            return delivery;
        };
        const std::uint64_t proposed_at = responsive ? 8 : 128;
        std::uint64_t round{};
        auto cycle = [&] {
            network.round = round;
            for (auto& session : sessions) require(session.pump(round));
            ++round;
        };
        while (round < 1000 && adapters[0].tick < proposed_at + 3) cycle();
        // Either just after the proposal, or with the host already holding at the tick where the change would apply.
        if (stalled_at_change) for (unsigned i = 0; i < 60; ++i) cycle();
        const std::string label = std::string("leave before the vote, ") + (responsive ? "responsive" : "fixed cadence")
            + " mode " + std::to_string(static_cast<int>(mode)) + (stalled_at_change ? " held: " : ": ");
        expect(adapters[0].tick >= proposed_at + 3 && sessions[0].transition_pending() && sessions[0].input_delay() == 4,
            label + "the host has a delay change waiting for the joiner's vote");
        if (mode == Case::announced) {
            require(sessions[1].submit([](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({0}); }));
            cycle();
        }
        network.open[1] = false;
        unsigned departures{};
        std::optional<std::string> failed;
        const auto left_at = round;
        for (; round < left_at + 1200 && !failed && adapters[0].tick < 400; ++round) {
            network.round = round;
            const auto pumped = sessions[0].pump(round);
            if (!pumped) failed = pumped.error().code;
            else departures += static_cast<unsigned>(pumped.value().departure_events.size());
        }
        if (mode == Case::skirmish) {
            // MP-34/36: an unannounced loss with no other survivor is a lost connection, as later in the match.
            expect(failed == std::string(net::session_errors::stalled) && round - left_at < 100,
                label + "the departure rules end the match at once (" + failed.value_or("no failure") + ")");
            continue;
        }
        expect(!failed && departures == 1 && adapters[0].tick == 400,
            label + "the survivor goes on alone (" + failed.value_or("no failure") + ", tick " + std::to_string(adapters[0].tick) + ")");
        expect(!sessions[0].transition_pending(), label + "no agreement is left waiting");
    }
}

// An adaptive session offers a recovery frontier that carries the delay in force: never while a change is pending
// or its old-delay horizon is still immutable, and the delay it names is always the session's own.
void adaptive_frontier_carries_the_delay() {
    AdaptiveOpaque match(1000, true, {}, 4, 2);
    std::uint64_t refused{}, offered_before{}, offered_after{};
    for (std::uint64_t round = 0; round < 450; ++round) {
        match.network.round = round;
        for (auto& session : match.sessions) require(session.pump(round));
        const auto frontier = match.sessions[0].recovery_frontier();
        if (!frontier) { ++refused; continue; }
        expect(frontier.value().input_delay == match.sessions[0].input_delay(), "the frontier names the delay in force");
        (match.sessions[0].input_delay() == 4 ? offered_before : offered_after) += 1;
    }
    expect(match.sessions[0].input_delay() == 8, "the host's proposal was agreed and applied");
    expect(offered_before > 0 && offered_after > 0, "a frontier is offered both before and after the change");
    expect(refused > 0, "no frontier is offered while the change is pending or its old horizon is immutable");
}

void mode_neutral_eight_peer_observer() {
    FakeNetwork network(8);
    std::vector<net::PeerSeat> roster;
    for (std::uint32_t peer = 0; peer < 8; ++peer) roster.push_back({sim::SeatId{8 - peer}, peer != 7});
    std::vector<OpaqueAdapter> providers(8);
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    std::array<unsigned, 8> seals{}, receives{};
    net::SessionOptions options;
    options.input_delay = 6;
    options.final_tick_count = 20;
    for (net::PeerIndex peer = 0; peer < 8; ++peer) {
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(providers[peer], *transports.back(), roster, options)));
        // Observe opposite ends of the roster; the uninstrumented peers provide
        // an independent state/hash comparison and empty batches emit no stages.
        if (peer == 0 || peer == 7) sessions.back().set_stage_observer(
            [&, peer](std::string_view stage, const net::SeatInput& input, std::uint64_t completed) {
                expect(input.key.tick == 6 && input.key.sequence == 0 && completed <= 6,
                    "stage observation retains stamped command key and completed frame");
                if (stage == "seal") ++seals[peer];
                else if (stage == "receive") ++receives[peer];
                else expect(false, "only sealed or received commands emit core stages");
            });
        const auto submitted = sessions.back().submit([](sim::SeatCommandKey key) {
            return eawr::core::Result<std::vector<std::uint8_t>>::success({static_cast<std::uint8_t>(key.seat.value)});
        });
        expect(static_cast<bool>(submitted) == (peer != 7), "observer remains in lockstep but cannot submit");
    }
    for (std::uint64_t round = 0; round < 80; ++round) {
        network.round = round;
        for (auto& session : sessions) require(session.pump(round));
    }
    for (const auto& provider : providers) {
        expect(provider.tick == 20 && provider.history == std::vector<std::uint8_t>({2, 3, 4, 5, 6, 7, 8}),
            "eight mode-neutral providers agree with reversed seat roster and observer");
        expect(provider.state_hash() == providers[0].state_hash(), "provider-supplied final hashes agree");
    }
    expect(seals[0] == 1 && receives[0] == 6 && seals[7] == 0 && receives[7] == 7,
        "stage hooks observe each command once, including on a non-submitting peer");
}

// An adapter that hashes like the live viewer: step() returns only the cheap world part and state_hash()
// adds the script part, which is what a Lua-only divergence changes.
class SplitHashAdapter final : public net::SessionAdapter {
public:
    std::uint64_t tick{};
    std::uint8_t script{};
    std::uint64_t diverge_after{~0ULL};
    mutable std::size_t full_hashes{};
    std::uint64_t completed_tick() const override { return tick; }
    std::string world_hash() const { return eawr::core::sha256_hex(std::vector<std::uint8_t>{static_cast<std::uint8_t>(tick)}); }
    std::string state_hash() const override {
        ++full_hashes;
        return eawr::core::sha256_hex(std::vector<std::uint8_t>{static_cast<std::uint8_t>(tick), script});
    }
    std::vector<std::uint8_t> canonical_state() const override { return {static_cast<std::uint8_t>(tick), script}; }
    eawr::core::Result<void> validate(const net::SeatInput&) const override { return eawr::core::Result<void>::success(); }
    eawr::core::Result<void> install(std::span<const net::SeatInput>) override { return eawr::core::Result<void>::success(); }
    eawr::core::Result<std::vector<std::uint8_t>> canonical_input() const override {
        return eawr::core::Result<std::vector<std::uint8_t>>::success({});
    }
    eawr::core::Result<net::CompletedTick> step() override {
        ++tick;
        if (tick > diverge_after) script = 1;
        return eawr::core::Result<net::CompletedTick>::success({tick, world_hash(), true});
    }
    bool is_departure(const net::SeatInput&) const override { return false; }
};

void script_hash_only_on_exchange_ticks() {
    for (const std::uint64_t diverge_after : {~0ULL, 7ULL, 11ULL}) {
        FakeNetwork network(2);
        std::array<SplitHashAdapter, 2> adapters;
        adapters[1].diverge_after = diverge_after;
        std::vector<std::unique_ptr<FakeTransport>> transports;
        std::vector<std::unique_ptr<net::DesyncMonitor>> monitors;
        std::vector<net::LockstepSession> sessions;
        const std::vector<net::PeerSeat> roster{{{1}, true}, {{2}, true}};
        for (unsigned peer = 0; peer < 2; ++peer) {
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            net::DesyncOptions monitor_options; monitor_options.exchange_every = 5;
            monitor_options.deferred_compare = false; // Counts hashes up to the barrier freeze at tick 10.
            monitors.push_back(std::make_unique<net::DesyncMonitor>(*transports.back(), monitor_options));
            net::SessionOptions options; options.final_tick_count = 12;
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), roster, options, monitors.back().get())));
        }
        for (std::uint64_t round = 0; round < 200; ++round) {
            network.round = round;
            for (unsigned peer = 0; peer < 2; ++peer) require(sessions[peer].pump(round));
        }
        // Tick 0 and the exchange ticks 5, 10 and the end tick 12 hash the scripts; nothing else does.
        // A divergence caught at tick 10 freezes both peers before tick 12.
        const std::size_t hashed = diverge_after == 7 ? 3 : 4;
        expect(adapters[0].full_hashes == hashed && adapters[1].full_hashes == hashed,
            "script hash is computed only at tick zero, exchange ticks and the end tick");
        if (diverge_after == ~0ULL) {
            expect(!monitors[0]->report() && !monitors[1]->report(), "equal script state raises no desync report");
        } else {
            expect(monitors[0]->report() && monitors[1]->report(), "script-only divergence is detected at the next exchange");
            const auto expected = diverge_after < 10 ? 10U : 12U;
            expect(monitors[0]->report()->first_divergent_tick == expected, "script-only divergence is reported at the exchange row");
        }
    }
}
}
using namespace lockstep_session_test;

void restored_boundary_contract() {
    using namespace lockstep_session_test;
    for (const auto peers : {2U, 3U}) {
        eawr::testing::FakeNetwork network(peers);
        std::vector<OpaqueAdapter> adapters(peers);
        std::vector<std::unique_ptr<eawr::testing::FakeTransport>> transports;
        std::vector<std::unique_ptr<net::DesyncMonitor>> monitors;
        std::vector<net::LockstepSession> sessions;
        std::vector<net::PeerSeat> roster;
        for (unsigned peer = 0; peer < peers; ++peer) roster.push_back({sim::SeatId{peer + 1}, true});
        constexpr std::uint64_t boundary = 137;
        for (unsigned peer = 0; peer < peers; ++peer) {
            adapters[peer].tick = boundary;
            transports.push_back(std::make_unique<eawr::testing::FakeTransport>(network, peer));
            net::DesyncOptions hashing; hashing.initial_tick = boundary; hashing.exchange_every = 5;
            monitors.push_back(std::make_unique<net::DesyncMonitor>(*transports.back(), hashing));
            net::SessionOptions options; options.initial_tick = boundary; options.final_tick_count = boundary + 12;
            for (unsigned seat = 1; seat <= peers; ++seat) options.producer_sequences[sim::SeatId{seat}] = 41 + seat;
            sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), roster,
                options, monitors.back().get())));
            const auto key = require(sessions.back().submit([](auto stamp) {
                return eawr::core::Result<std::vector<std::uint8_t>>::success({static_cast<std::uint8_t>(stamp.seat.value)});
            }));
            expect(key.tick == boundary + 3 && key.sequence == 43 + peer, "resume advances past inclusive saved producer maximum and preserves lead");
            expect(key.sequence > options.producer_sequences.at(roster[peer].seat), "resumed input never reuses saved producer maximum");
            expect(sessions.back().next_seal() == boundary, "resume starts sealing at completed N");
        }
        for (std::uint64_t round = 0; round < 300; ++round) {
            network.round = round;
            for (unsigned peer = 0; peer < peers; ++peer) require(sessions[peer].pump(round));
        }
        for (unsigned peer = 0; peer < peers; ++peer) {
            expect(adapters[peer].tick == boundary + 12, "resume reaches absolute final horizon");
            expect(adapters[peer].state_hash() == adapters[0].state_hash(), "resumed peers preserve identical state");
            expect(monitors[peer]->setup_agreed() && monitors[peer]->agreed_end(), "initial restored hash and final barrier agree");
        }
    }
}

void restored_sequence_edges() {
    using namespace lockstep_session_test;
    for (const unsigned mode : {0U, 1U, 2U}) {
        eawr::testing::FakeNetwork network(2);
        eawr::testing::FakeTransport transport(network, 0);
        OpaqueAdapter adapter; adapter.tick = 7;
        net::SessionOptions options; options.initial_tick = 7; options.final_tick_count = 30;
        if (mode == 1) options.producer_sequences[sim::SeatId{1}] = 0;
        if (mode == 2) options.producer_sequences[sim::SeatId{1}] = std::numeric_limits<std::uint64_t>::max();
        auto session = require(net::LockstepSession::create(adapter, transport, {{{1}, true}, {{2}, true}}, options));
        const auto key = session.submit([](auto) {
            return eawr::core::Result<std::vector<std::uint8_t>>::success({1});
        });
        if (mode == 2) expect(!key && key.error().code == net::session_errors::admission, "exhausted producer refuses without wrapping");
        else expect(key && key.value().sequence == (mode == 1 ? 1U : 0U), "saved maximum zero differs from an absent producer");
    }
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host(network, 0), guest(network, 1);
    OpaqueAdapter adapter; adapter.tick = 7;
    net::SessionOptions options; options.initial_tick = 7; options.final_tick_count = 30;
    options.producer_sequences[sim::SeatId{1}] = 0;
    auto session = require(net::LockstepSession::create(adapter, guest, {{{1}, true}, {{2}, true}}, options));
    const auto frame = require(net::encode_batch({0, 7, 7, {{{7, {1}, 0}, {1}}}}));
    require(host.send(1, frame)); network.round = 1;
    const auto accepted = session.pump(network.round);
    expect(!accepted && accepted.error().code == net::session_errors::admission, "remote input cannot replay inclusive saved maximum zero");
}

int main() {
    try {
        restored_sequence_edges();
        restored_boundary_contract();
        script_hash_only_on_exchange_ticks();
        object_turn_only_command_log();
        damaged_message_in_pair();
        rejected_seat_returns_by_recovery();
        command_coordinates_are_exact();
        checkpoint_barrier_contracts();
        checkpoint_early_queue_keeps_later_barriers();
        checkpoint_early_queue_keeps_later_barriers(true);
        checkpoint_host_refusal_survives_a_full_early_queue();
        checkpoint_early_queue_at_the_bound(true, 71, false);
        checkpoint_early_queue_at_the_bound(false, 70, false);
        checkpoint_early_queue_at_the_bound(true, 80, true);
        checkpoint_release_contracts();
        checkpoint_slow_captures();
        checkpoint_slow_thirds();
        checkpoint_capture_sends_busy_notices();
        chained_departures();
        vacant_seat_during_departures();
        target_timing_controls();
        final_tick_departure_ack();
        deferred_departure_refusals();
        std::string chained_reference;
        std::string settling_reference;
        std::string triple_reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const auto hash = chained_tactical_departures(workers);
            if (workers == 1) chained_reference = hash;
            expect(hash == chained_reference, "chained tactical departures agree on 1/2/4/8 workers");
            std::cout << "chained departure workers=" << workers << " hash=" << hash << '\n';
            const auto settling_hash = chained_tactical_departures(workers, true);
            if (workers == 1) settling_reference = settling_hash;
            expect(settling_hash == settling_reference, "settle-window departures agree on 1/2/4/8 workers");
            std::cout << "settle-window departure workers=" << workers << " hash=" << settling_hash << '\n';
            const auto triple_hash = triple_tactical_departures(workers);
            if (workers == 1) triple_reference = triple_hash;
            expect(triple_hash == triple_reference, "three-loss settle windows agree on 1/2/4/8 workers");
            std::cout << "three-loss departure workers=" << workers << " hash=" << triple_hash << '\n';
        }
        for (const bool double_loss : {false, true}) {
            std::string reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                const auto hash = retained_timing_departure(workers, true, !double_loss, double_loss);
                if (workers == 1) reference = hash;
                expect(hash == reference, "timing retention races agree on 1/2/4/8 workers");
                std::cout << "timing race double=" << double_loss << " workers=" << workers << " hash=" << hash << '\n';
            }
        }
        for (const bool host_leaves : {false, true}) {
            std::string reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                const auto hash = retained_timing_departure(workers, host_leaves);
                if (workers == 1) reference = hash;
                expect(hash == reference, "retained timing departure agrees on 1/2/4/8 workers");
                std::cout << "retained timing departure host=" << host_leaves << " workers=" << workers << " hash=" << hash << '\n';
            }
        }
        std::string expiry_reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const auto hash = retained_timing_departure(workers, true, true, false, true);
            if (workers == 1) expiry_reference = hash;
            expect(hash == expiry_reference, "all-survivor timing expiry refusal agrees on 1/2/4/8 workers");
            std::cout << "timing expiry workers=" << workers << " hash=" << hash << '\n';
        }
        for (const bool double_loss : {false, true}) {
            std::string reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                const auto hash = maximum_roster_departures(workers, double_loss);
                if (workers == 1) reference = hash;
                expect(hash == reference, "nine-peer maximum-delay departures agree on 1/2/4/8 workers");
                std::cout << "maximum-roster double=" << double_loss << " workers=" << workers << " hash=" << hash << '\n';
            }
        }
        adaptive_policy_and_refusals();
        responsive_campaign_timing();
        input_wait_and_receipt_diagnostics();
        own_standstill_is_not_a_peers_silence();
        adaptive_wire_and_gate();
        adaptive_hold_on_expiry();
        adaptive_leave_before_the_vote();
        adaptive_frontier_carries_the_delay();
        adaptive_high_rtt_recovers();
        adaptive_save_load_sweep();
        for (const auto count : {2U, 3U, 4U}) for (const auto delay : {250U, 325U, 400U}) {
            late_proposal_during_quit(count, delay, false, count - 1);
            late_proposal_during_quit(count, delay, false, 0);
            if (count > 2) late_proposal_during_quit(count, delay, true, count - 1);
            if (count == 4) late_proposal_during_quit(count, delay, true, count - 1, true);
        }
        adaptive_settled_departure();
        adaptive_settled_departure(true);
        adaptive_settled_departure(false, true);
        adaptive_transition_proposal();
        for (const auto peers : {2U, 3U}) {
            std::string reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                const auto hash = adaptive_agreement(workers, peers, true);
                if (workers == 1) reference = hash;
                expect(hash == reference, "adaptive match deterministic on 1/2/4/8 workers");
            }
            expect(adaptive_agreement(1, peers, false) == reference, "timing delivery skew preserves gameplay hashes");
        }
        for (const auto delay : {1U, 3U, 5U}) {
            std::string reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                const auto hash = lan_click_latency(delay, workers, 0);
                if (workers == 1) reference = hash;
                expect(hash == reference, "LAN click contract equals across 1/2/4/8 workers");
                expect(lan_click_latency(delay, workers, 1) == reference,
                    "LAN delayed drain preserves click latency and the same state across workers");
                expect(lan_click_latency(delay, workers, 2) == reference,
                    "LAN delayed input construction preserves click latency and the same state across workers");
            }
        }
        for (const auto peers : {2U, 4U}) {
            for (const auto delay : {1U, 3U, 6U}) {
                std::string reference;
                for (const auto workers : {1U, 2U, 4U, 8U}) {
                    const auto hash = agreement(peers, delay, workers);
                    if (workers == 1) reference = hash;
                    expect(hash == reference, "session core agrees across 1/2/4/8 simulation workers");
                }
            }
        }
        for (const std::string fault : {"duplicate", "late_duplicate", "late"}) agreement(2, 3, 4, fault);
        const auto wan_reference = agreement(2, 3, 1);
        for (const auto& profile : eawr::testing::wan_profiles)
            for (const auto workers : {1U, 2U, 4U, 8U})
                expect(agreement(2, 3, workers, {}, profile) == wan_reference,
                    std::string(profile.name) + " retains baseline hash on every worker count");
        allied_last_human_is_named_winner();
        ai_slot_does_not_hold_one_human_match();
        partially_delivered_quit();
        departures_need_an_own_sign();
        departure_wire_refusals();
        monitored_maximum_lead();
        monitor_send_close_race();
        monitored_silent_peer();
        monitored_departures();
        agreed_departures();
        missing_and_faults();
        strict_codec_and_admission();
        batch_digest_window();
        monitor_quit_and_options();
        mode_neutral_eight_peer_observer();
    } catch (const std::exception& error) { expect(false, error.what()); }
    if (failures == 0) std::cout << "LAN session contracts passed\n";
    return failures == 0 ? 0 : 1;
}
