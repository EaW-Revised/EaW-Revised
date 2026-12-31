// Pair-loss agreement over the N-peer room mesh (docs/net-online-npeer.md, section 3; test plan rows "Pair-loss agreement"
// and "Mesh policy"). Every seat runs its own MeshIncident over a PairNetwork, so it sees only the reports its own open pairs
// deliver; nothing here is a global view except the assertions.

#include "../support/check.hpp"
#include "../support/result_require.hpp"
#include "mesh_seal_support.hpp"
#include "pair_network.hpp"
#include "eawr/net/gns_transport.hpp"
#include "eawr/net/mesh_incident.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace net = eawr::net;
using eawr::testing::PairNetwork;
using eawr::testing::PairTransport;
using eawr::testing::match_of;
using eawr::testing::pair_key;
using eawr::testing::seal_of;
using Bytes = std::vector<std::uint8_t>;
using Time = std::chrono::milliseconds;
using Kind = net::MeshIncidentResult::Kind;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(bool value, const std::string& message) {
    if (!value) local_checker.check_before_print(value, message, std::cerr, "FAIL: ");
}
using eawr::testing::result_code_colon::require;
constexpr net::MeshSeats seats_of(std::initializer_list<unsigned> seats) {
    net::MeshSeats mask{};
    for (const auto seat : seats) mask = static_cast<net::MeshSeats>(mask | (1U << seat));
    return mask;
}

net::MeshIncidentOptions options(std::chrono::milliseconds grace = std::chrono::seconds(2)) {
    net::MeshIncidentOptions value;
    value.repair_grace = grace;
    return value;
}

// What one modified game may do to the frames it sends: change them, or keep them back (none).
using Tamper = std::function<std::optional<Bytes>(net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame)>;
class SeatTransport final : public net::MessageTransport {
public:
    SeatTransport(PairTransport& link, const Tamper& tamper) : link_(&link), tamper_(&tamper) {}
    eawr::core::Result<void> send(net::PeerIndex to, std::span<const std::uint8_t> frame) override {
        if (!*tamper_) return link_->send(to, frame);
        const auto changed = (*tamper_)(self(), to, frame);
        return changed ? link_->send(to, *changed) : eawr::core::Result<void>::success();
    }
    std::optional<net::Received> poll() override { return link_->poll(); }
    net::LinkState link(net::PeerIndex peer) const override { return link_->link(peer); }
    net::PeerIndex self() const override { return link_->self(); }
    std::uint32_t peer_count() const override { return link_->peer_count(); }
private:
    PairTransport* link_{};
    const Tamper* tamper_{};
};

struct Rig {
    // `sealed`: the pair keys every online room has. Without them the decider's own word counts.
    explicit Rig(unsigned count, net::MeshIncidentOptions settings = options(), bool settle = true, bool sealed = true)
        : network(count), auto_settle(settle), results(count), stopped(count), errors(count) {
        const auto all = static_cast<net::MeshSeats>((1U << count) - 1U);
        for (net::PeerIndex seat = 0; seat < count; ++seat) {
            transports.push_back(std::make_unique<PairTransport>(network, seat));
            outgoing.push_back(std::make_unique<SeatTransport>(*transports.back(), *tamper));
            if (sealed) settings.seal = seal_of(seat);
            incidents.push_back(std::make_unique<net::MeshIncident>(*outgoing.back(), all, settings));
        }
    }
    void step(std::uint64_t dt) {
        now += dt;
        network.round = now;
        for (net::PeerIndex seat = 0; seat < incidents.size(); ++seat) {
            if (stopped[seat]) continue;
            while (auto frame = transports[seat]->poll()) {
                if (frame->frame.empty() || frame->frame.front() < net::mesh_report_kind || frame->frame.front() > net::mesh_confirm_kind) continue;
                if (auto received = incidents[seat]->receive(*frame, Time(static_cast<std::int64_t>(now))); !received) fault(seat, received.error().code);
            }
            if (auto serviced = incidents[seat]->service(Time(static_cast<std::int64_t>(now))); !serviced) fault(seat, serviced.error().code);
            while (auto result = incidents[seat]->take_result()) {
                results[seat].push_back(*result);
                if (result->kind == Kind::leave) stopped[seat] = true;
                else if (result->kind == Kind::departure && auto_settle) incidents[seat]->settled();
            }
        }
    }
    // No test here may swallow a protocol or transport error: the session turns every service error into a failed match.
    void fault(net::PeerIndex seat, const std::string& code) {
        errors[seat] = code;
        expect(false, "seat " + std::to_string(seat) + " returned an error from the incident driver: " + code);
    }
    void run(std::uint64_t ms, std::uint64_t dt = 100) {
        const auto end = now + ms;
        while (now < end) step(dt);
    }
    // Run until a predicate holds or the budget is spent.
    template<class F> bool until(F predicate, std::uint64_t budget_ms, std::uint64_t dt = 100) {
        const auto end = now + budget_ms;
        while (now < end) {
            if (predicate()) return true;
            step(dt);
        }
        return predicate();
    }
    [[nodiscard]] std::size_t count(Kind kind) const {
        std::size_t total{};
        for (const auto& seat : results) for (const auto& result : seat) if (result.kind == kind) ++total;
        return total;
    }
    PairNetwork network;
    bool auto_settle{};
    std::uint64_t now{};
    std::unique_ptr<Tamper> tamper{std::make_unique<Tamper>()};
    std::vector<std::unique_ptr<PairTransport>> transports;
    std::vector<std::unique_ptr<SeatTransport>> outgoing;
    std::vector<std::unique_ptr<net::MeshIncident>> incidents;
    std::vector<std::vector<net::MeshIncidentResult>> results;
    std::vector<bool> stopped;
    std::vector<std::string> errors;
};

std::uint64_t sent_by(const Rig& rig, net::PeerIndex seat, std::uint8_t kind) {
    const auto found = rig.network.sent.find({seat, kind});
    return found == rig.network.sent.end() ? 0 : found->second;
}

net::MeshLinkReport sample_report() {
    net::MeshLinkReport report;
    report.incident = 7; report.revision = 9; report.open = seats_of({0, 2, 5}); report.relay_failed = seats_of({1, 8});
    for (std::size_t seat = 0; seat < report.rtt_ms.size(); ++seat) report.rtt_ms[seat] = static_cast<std::uint32_t>(10 * seat + 3);
    return report;
}
net::MeshLossDecision sample_decision() {
    net::MeshLossDecision decision;
    decision.incident = 3; decision.decider = 2; decision.active = seats_of({0, 1, 2, 3}); decision.reported = decision.active;
    decision.survivors = seats_of({0, 2, 3});
    decision.rule = net::MeshLossRule::all_open; decision.outcome = net::MeshLossOutcome::departure;
    for (net::PeerIndex seat = 0; seat < 4; ++seat) {
        auto& row = decision.reports[seat];
        row.incident = 3; row.revision = seat + 1;
        row.open = static_cast<net::MeshSeats>(decision.active & ~(1U << seat) & ~(seat == 1 ? 1U : seat == 0 ? 2U : 0U));
        row.relay_failed = static_cast<net::MeshSeats>(decision.active & ~(1U << seat) & ~row.open);
    }
    return decision;
}

void wire_roundtrip_and_refusals() {
    const auto report = sample_report();
    constexpr auto everyone = seats_of({0, 1, 2, 3, 4, 5, 6, 7, 8});
    auto frame = require(net::encode_mesh_report(report, 4321, everyone));
    expect(frame.size() == 67 && frame.front() == net::mesh_report_kind, "link report has a fixed 67-byte layout");
    const auto decoded = require(net::decode_mesh_report(frame));
    expect(decoded.report == report && decoded.elapsed_ms == 4321 && decoded.active == everyone,
        "link report roundtrips with the sender's elapsed time and active set");
    auto bad = frame; bad.pop_back();
    expect(!net::decode_mesh_report(bad), "truncated link report is refused");
    bad = frame; bad.push_back(0);
    expect(!net::decode_mesh_report(bad), "trailing link report bytes are refused");
    bad = frame; bad[17] = 0xff; bad[18] = 0xff; // open mask outside nine seats
    expect(!net::decode_mesh_report(bad), "open mask beyond nine seats is refused");
    auto overlap = report; overlap.open = seats_of({1}); overlap.relay_failed = seats_of({1});
    expect(!net::encode_mesh_report(overlap, 0, everyone), "a pair cannot be both open and failed");
    expect(!net::encode_mesh_report(report, 11 * 60 * 1000, everyone), "an implausible elapsed time is refused");
    expect(!net::encode_mesh_report(report, 0, seats_of({0, 1, 2})), "a row about a seat outside the sender's active set is refused");
    expect(!net::encode_mesh_report(report, 0, static_cast<net::MeshSeats>(everyone | 0x200)), "an active set beyond nine seats is refused");
    bad = frame; bad[21] = 0xff; bad[22] = 0xff; // active mask beyond nine seats
    expect(!net::decode_mesh_report(bad), "an active mask beyond nine seats is refused");
    bad = frame; bad[21] = 0x01; bad[22] = 0x00; // rows about seats the active mask lacks
    expect(!net::decode_mesh_report(bad), "a report whose rows leave its own active set is refused");
    expect(net::decode_mesh_report(frame).value().report.rtt_ms[8] == 83, "round trips survive the wire");
    expect(net::decode_mesh_report(require(net::encode_mesh_report(report, 0, everyone, seats_of({3})))).value().released
        == seats_of({3}), "the chosen seats survive the wire");
    expect(!net::encode_mesh_report(report, 0, seats_of({0, 1, 2, 5, 8}), seats_of({4})), "a chosen seat outside the active set is refused");
    expect(net::decode_mesh_report(require(net::encode_mesh_report(report, 0, everyone, 0, seats_of({3})))).value().ejected
        == seats_of({3}), "the host's removed seats survive the wire");
    expect(!net::encode_mesh_report(report, 0, seats_of({0, 1, 2, 5, 8}), 0, seats_of({4})), "a removed seat outside the active set is refused");

    const auto decision = sample_decision();
    auto proposal = require(net::encode_mesh_proposal(decision));
    expect(require(net::decode_mesh_proposal(proposal)) == decision, "proposal roundtrips");
    bad = proposal; bad.pop_back();
    expect(!net::decode_mesh_proposal(bad), "truncated proposal is refused");
    bad = proposal; bad.push_back(1);
    expect(!net::decode_mesh_proposal(bad), "trailing proposal bytes are refused");
    bad = proposal; bad[1 + 8 + 1 + 6 + 1] = 2; // rule
    expect(!net::decode_mesh_proposal(bad), "an unknown rule is refused");
    bad = proposal; bad[1 + 8] = 9; // decider outside the nine seats
    expect(!net::decode_mesh_proposal(bad), "a decider beyond nine seats is refused");

    net::MeshPledge pledge{decision, seats_of({0, 2}), {}};
    const auto bare = require(net::encode_mesh_pledge(pledge));
    pledge.seals[0].emplace().fill(5); pledge.seals[3].emplace().fill(6);
    const auto pledged = require(net::encode_mesh_pledge(pledge));
    const auto echoed = require(net::decode_mesh_pledge(pledged));
    expect(pledged.front() == net::mesh_pledge_kind && bare.size() == proposal.size() + 4 && pledged.size() == bare.size() + 64
        && echoed.decision == decision && echoed.present == pledge.present && echoed.seals == pledge.seals,
        "a pledge echoes the exact snapshot with the seats it hears and its seals");
    expect(!net::decode_mesh_pledge(proposal) && !net::decode_mesh_proposal(pledged), "a proposal is never read as a pledge, nor the reverse");
    bad = proposal; bad.front() = net::mesh_pledge_kind;
    expect(!net::decode_mesh_pledge(bad), "a pledge of the form without seals is refused");
    bad = pledged; bad.pop_back();
    expect(!net::decode_mesh_pledge(bad), "a pledge with a truncated seal is refused");
    bad = pledged; bad.push_back(0);
    expect(!net::decode_mesh_pledge(bad), "bytes after a pledge's seals are refused");
    bad = pledged; bad[proposal.size()] = 0x10; // seat 4 is not in the match
    expect(!net::decode_mesh_pledge(bad), "a heard seat outside the active set is refused");
    bad = bare; bad[proposal.size() + 2] = 0x10;
    expect(!net::decode_mesh_pledge(bad), "a seal for a seat outside the active set is refused");
    pledge.present = seats_of({4});
    expect(!net::encode_mesh_pledge(pledge), "no pledge names a seat outside the active set");

    net::MeshLossConfirmation confirmation{decision, decision.active, decision.survivors, {}};
    confirmation.present[2] = seats_of({0, 2, 3});
    auto confirm = require(net::encode_mesh_confirmation(confirmation));
    expect(require(net::decode_mesh_confirmation(confirm)).confirmation == confirmation, "confirmation roundtrips");
    bad = confirm; bad.pop_back();
    expect(!net::decode_mesh_confirmation(bad), "truncated confirmation is refused");
    net::MeshSealRows seals{};
    seals[2][1].emplace().fill(9); seals[0][3].emplace().fill(8);
    const auto sealed = require(net::encode_mesh_confirmation(confirmation, seals));
    const auto unsealed = require(net::decode_mesh_confirmation(sealed));
    expect(sealed.size() == confirm.size() + 64 && unsealed.confirmation == confirmation && unsealed.seals == seals, "the seals roundtrip with their confirmation");
    bad = sealed; bad.pop_back();
    expect(!net::decode_mesh_confirmation(bad), "a truncated seal is refused");
    bad = sealed; bad.push_back(0);
    expect(!net::decode_mesh_confirmation(bad), "bytes after the seals are refused");
    bad = confirm; bad[confirm.size() - 2] = 8; // the last mask belongs to seat 3 and names seat 3
    expect(!net::decode_mesh_confirmation(bad), "a seal of a seat for itself is refused");
    bad = confirm; bad.resize(proposal.size() + 4);
    expect(!net::decode_mesh_confirmation(bad), "a confirmation of the form without lists and seals is refused");
    auto wrong = seals; wrong[1][1].emplace().fill(9);
    expect(!net::encode_mesh_confirmation(confirmation, wrong), "no seat seals for itself");
    auto fewer = confirmation; fewer.pledges = seats_of({1, 2, 3}); fewer.present = {};
    expect(!net::encode_mesh_confirmation(fewer, seals), "a seat that did not pledge has no seals");
    fewer.present[0] = seats_of({0});
    expect(!net::encode_mesh_confirmation(fewer), "a seat that did not pledge has no list");
    // The sizes the design names: nine seats, all of them pledged.
    net::MeshLossConfirmation nine;
    nine.proposal.incident = 1; nine.proposal.active = nine.proposal.reported = nine.proposal.survivors = nine.pledges = nine.survivors = everyone;
    net::MeshSealRows all{};
    for (net::PeerIndex by = 0; by < net::max_match_seats; ++by) {
        nine.proposal.reports[by].incident = nine.proposal.reports[by].revision = 1;
        nine.proposal.reports[by].open = static_cast<net::MeshSeats>(everyone & ~net::mesh_seat(by));
        for (net::PeerIndex to = 0; to < net::max_match_seats; ++to) if (to != by) all[by][to].emplace().fill(1);
    }
    expect(require(net::encode_mesh_confirmation(nine, all)).size() == 2'471, "a full nine-seat confirmation is 2,471 bytes");
    expect(require(net::encode_mesh_pledge({nine.proposal, everyone, all[0]})).size() == 387, "a nine-seat pledge is 387 bytes");
}

void partitioned_reports() {
    // Seats a<b<c<d: pairs ab, ac, bc lost. d is the only all-open seat and decides; a never computes its own.
    Rig rig(4);
    rig.network.cut(0, 1); rig.network.cut(0, 2); rig.network.cut(1, 2);
    expect(rig.until([&] { return rig.count(Kind::departure) == 2 && rig.count(Kind::leave) == 2; }, 30'000),
        "partitioned reports end with two survivors and two seats that leave");
    for (const auto seat : {0U, 3U}) {
        expect(rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure, "a survivor holds one departure result");
        const auto& result = rig.results[seat].front();
        expect(result.survivors == seats_of({0, 3}) && result.removed == seats_of({1, 2}) && result.incident == 1,
            "survivors {a, d}; b and c leave");
    }
    expect(rig.results[0].front().lost[1] == seats_of({0, 2}) && rig.results[0].front().lost[2] == seats_of({0, 1})
        && rig.results[0].front().lost[0] == seats_of({1, 2}) && rig.results[0].front().lost[3] == 0,
        "the result names the seats each one could not reach");
    expect(rig.results[0].front().survivors == rig.results[3].front().survivors && rig.results[0].front().removed == rig.results[3].front().removed
        && rig.results[0].front().lost == rig.results[3].front().lost, "a and d hold the same decision");
    for (const auto seat : {1U, 2U}) {
        expect(rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::leave
            && rig.results[seat].front().code == net::mesh_errors::left, "a removed seat leaves with the pair-loss reason");
    }
    expect(sent_by(rig, 0, net::mesh_proposal_kind) == 0 && sent_by(rig, 1, net::mesh_proposal_kind) == 0
        && sent_by(rig, 2, net::mesh_proposal_kind) == 0 && sent_by(rig, 3, net::mesh_proposal_kind) >= 1,
        "only the all-open seat announces; a never computes its own decision");
    expect(sent_by(rig, 0, net::mesh_pledge_kind) >= 1 && sent_by(rig, 3, net::mesh_confirm_kind) >= 1, "a pledges to d and d freezes a confirmation");
    for (const auto& error : rig.errors) expect(error.empty(), "no seat reported a protocol error: " + error);
    expect(rig.incidents[0]->incident() == 2 && rig.incidents[3]->incident() == 2 && rig.incidents[0]->active() == seats_of({0, 3}),
        "the incident ID advances only after the agreed settlement, to the same value on both survivors");
}

void no_decider() {
    auto single = options();
    single.rounds = 1;
    Rig rig(4, single);
    rig.network.cut(0, 1); rig.network.cut(2, 3);
    rig.run(40'000);
    expect(rig.count(Kind::leave) == 4 && rig.count(Kind::departure) == 0 && rig.count(Kind::restored) == 0,
        "pairs ab and cd lost: every seat leaves at the deadline");
    for (const auto& seat : rig.results) expect(seat.size() == 1 && seat.front().code == net::mesh_errors::no_majority, "typed 'nobody could decide' reason");
    for (net::PeerIndex seat = 0; seat < 4; ++seat) expect(sent_by(rig, seat, net::mesh_proposal_kind) == 0, "nobody announces without a decider");
}

// Hot join PR E: a dropped player has the room's hold to come back. While the room holds the lost seat the survivors do not end the
// match for lack of a decision (the pair is not evidenced as failed, so nobody can decide), and the returner, which has no open
// link and no refusal, waits too, up to its own hold. When the room lets the seat go, the survivors end as before.
void waits_while_the_room_holds_the_seat() {
    bool room_holds = true;
    auto held = options();
    held.rounds = 1;
    held.relay_failed = [](net::PeerIndex) { return false; }; // the relay path has not failed on any pair: nobody can decide
    held.relay_holds = [&](net::PeerIndex seat) { return room_holds && seat == 2; };
    held.relay_released = [&](net::PeerIndex seat) { return !room_holds && seat == 2; };
    held.repair_open = [&] { return room_holds; };
    held.return_hold = std::chrono::seconds(40);
    Rig rig(3, held);
    rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(35'000);
    expect(rig.count(Kind::leave) == 0 && rig.count(Kind::departure) == 0,
        "past the first window (rounds 1) nobody leaves while the room holds the seat");
    rig.run(30'000);
    expect(rig.results[2].size() == 1 && rig.results[2].front().kind == Kind::leave && rig.results[2].front().code == net::mesh_errors::no_majority
        && rig.results[0].empty() && rig.results[1].empty(),
        "the returner's own wait ends at its hold; the survivors keep waiting for the room");
    room_holds = false;
    rig.run(40'000);
    expect(rig.results[0].size() == 1 && rig.results[1].size() == 1 && rig.results[0].front().kind == Kind::departure
        && rig.results[1].front().kind == Kind::departure && rig.results[0].front().removed == seats_of({2})
        && rig.results[1].front().removed == seats_of({2}),
        "once the room lets the seat go the survivors remove it and play on");
    // The same loss without a room hold ends at the first window, as before.
    auto released = options();
    released.rounds = 1;
    released.relay_failed = [](net::PeerIndex) { return false; };
    released.relay_holds = [](net::PeerIndex) { return false; };
    released.repair_open = [] { return false; };
    Rig plain(3, released);
    plain.network.cut(0, 2); plain.network.cut(1, 2);
    plain.run(40'000);
    expect(plain.count(Kind::leave) == 3, "no room hold: the unchanged rounds end the incident");
    // A seat that comes back inside the hold restores the incident without anybody leaving.
    bool again = true;
    auto back = options();
    back.rounds = 1;
    back.relay_failed = [](net::PeerIndex) { return false; };
    back.relay_holds = [&](net::PeerIndex seat) { return again && seat == 2; };
    back.repair_open = [&] { return again; };
    Rig restored(3, back);
    restored.network.cut(0, 2); restored.network.cut(1, 2);
    restored.run(25'000);
    restored.network.heal(0, 2); restored.network.heal(1, 2);
    expect(restored.until([&] { return restored.count(Kind::restored) == 3; }, 30'000), "a return inside the hold restores the incident");
    expect(restored.count(Kind::leave) == 0, "nobody left while the room held the seat");
}

// A return after a window's deadline: the extension is decided once, when the window ends, so a seat that comes back while the
// others wait for the next window gets it, whatever the room shows by then.
void return_after_a_window_expired() {
    bool held = true;
    auto o = options(); o.rounds = 1; // first deadline 12 s, next window at 22.5 s
    o.relay_failed = [](net::PeerIndex) { return false; };
    o.relay_holds = [&](net::PeerIndex seat) { return held && seat == 2; };
    o.repair_open = [&] { return held; };
    Rig rig(3, o);
    rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(15'000);
    held = false; // the room shows the returner attached again
    rig.network.heal(0, 2); rig.network.heal(1, 2);
    rig.run(20'000);
    expect(rig.count(Kind::leave) == 0 && rig.count(Kind::restored) == 3, "a return restores the match");
    // Back just before the window ends: every pair is open again but the restoration is not agreed yet.
    auto late = options(); late.rounds = 1;
    late.relay_failed = [](net::PeerIndex) { return false; };
    late.relay_holds = [](net::PeerIndex) { return true; }; // attached again counts as not released
    late.repair_open = [] { return true; };
    Rig close_call(3, late);
    close_call.network.cut(0, 2); close_call.network.cut(1, 2);
    close_call.run(11'800);
    close_call.network.heal(0, 2); close_call.network.heal(1, 2);
    close_call.run(40'000);
    expect(close_call.count(Kind::leave) == 0 && close_call.count(Kind::restored) == 3,
        "a return at the very end of a window restores the match in the next one");
}

// The room releases the lost seat while the repair attempts still run (no pair has reported failed): whenever that happens in a
// window, the survivors remove the seat and play on.
void room_release_removes_the_seat() {
    for (const auto release_at : {5'000U, 11'800U, 12'800U, 25'000U, 41'900U, 75'000U}) {
        bool released = false;
        auto o = options(); o.rounds = 1;
        o.relay_failed = [](net::PeerIndex) { return false; };
        o.relay_holds = [&](net::PeerIndex seat) { return !(released && seat == 2); };
        o.relay_released = [&](net::PeerIndex seat) { return released && seat == 2; };
        o.repair_open = [&] { return !released; };
        Rig rig(3, o);
        rig.network.cut(0, 2); rig.network.cut(1, 2);
        rig.run(release_at);
        expect(rig.results[0].empty() && rig.results[1].empty(),
            "the survivors wait while the room keeps the seat (release at " + std::to_string(release_at) + ")");
        released = true;
        rig.run(80'000);
        for (const unsigned seat : {0U, 1U})
            expect(rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure
                && rig.results[seat].front().removed == seats_of({2}),
                "seat " + std::to_string(seat) + " removes the released seat and plays on (release at " + std::to_string(release_at) + ")");
    }
    // Waiting is only for a return that is still possible: a split whose pairs have failed ends at the agreed deadline even
    // though the room keeps every seat.
    auto o = options(); o.rounds = 1;
    o.relay_failed = [](net::PeerIndex) { return true; };
    o.relay_holds = [](net::PeerIndex) { return true; };
    o.repair_open = [] { return true; };
    Rig split(4, o);
    for (const unsigned left : {0U, 1U}) for (const unsigned right : {2U, 3U}) split.network.cut(left, right);
    split.run(40'000);
    for (const unsigned seat : {0U, 1U, 2U, 3U})
        expect(!split.results[seat].empty(), "two against two with failed pairs is not waited for: seat " + std::to_string(seat) + " has its result");
}

// A return that lasts only long enough for the restoration to be proposed: the seat that drops again before it agreed is not
// removed for that while the room keeps its seat, only when the room releases it.
void restoration_the_returner_never_agreed() {
    bool released = false;
    auto o = options(); o.rounds = 1;
    o.relay_failed = [](net::PeerIndex) { return false; };
    o.relay_holds = [&](net::PeerIndex seat) { return !(released && seat == 2); };
    o.relay_released = [&](net::PeerIndex seat) { return released && seat == 2; };
    o.repair_open = [&] { return !released; };
    Rig rig(3, o);
    rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(300);
    rig.network.heal(0, 2); rig.network.heal(1, 2);
    rig.run(1'400);
    rig.network.go_silent(0, 2); rig.network.go_silent(1, 2);
    rig.run(14'000);
    rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(30'000);
    expect(rig.results[0].empty() && rig.results[1].empty(), "an unagreed restoration removes nobody while the room keeps the seat");
    released = true;
    rig.run(80'000);
    for (const unsigned seat : {0U, 1U})
        expect(rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure
            && rig.results[seat].front().removed == seats_of({2}),
            "seat " + std::to_string(seat) + " removes the seat once the room releases it");
}

// #10288: a seat that was cut off while the others removed it never saw the confirmation. When its pairs come back the survivors
// tell it (they keep the confirmation for the removed seat), so it leaves as removed and is offered the Rejoin, instead of
// waiting on until the window ends without a decision.
void removed_while_cut_off_learns_when_the_pairs_return() {
    bool released = false;
    auto o = options(); o.rounds = 1;
    o.relay_failed = [](net::PeerIndex) { return false; };
    o.relay_holds = [&](net::PeerIndex seat) { return !(released && seat == 2); };
    o.relay_released = [&](net::PeerIndex seat) { return released && seat == 2; };
    o.repair_open = [] { return true; }; // the cut-off seat cannot see the room's release
    Rig rig(3, o);
    rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(5'000);
    released = true;
    rig.run(40'000);
    for (const unsigned seat : {0U, 1U})
        expect(rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure && rig.results[seat].front().removed == seats_of({2}),
            "seat " + std::to_string(seat) + " removed the cut-off seat");
    expect(rig.results[2].empty() && !rig.stopped[2], "the cut-off seat is still waiting and has learned nothing");
    rig.network.heal(0, 2); rig.network.heal(1, 2);
    expect(rig.until([&] { return rig.stopped[2]; }, 5'000), "the returned pairs tell the removed seat");
    expect(rig.results[2].size() == 1 && rig.results[2].front().kind == Kind::leave && rig.results[2].front().code == std::string(net::mesh_errors::left),
        "the removed seat leaves as removed (not with no decision)");
    expect(!rig.stopped[0] && !rig.stopped[1], "the survivors play on");
}

net::MeshIncidentOptions waiting_room() {
    auto o = options(); o.rounds = 1;
    o.relay_failed = [](net::PeerIndex) { return false; };
    o.relay_holds = [](net::PeerIndex) { return true; };
    o.repair_open = [] { return true; };
    o.drop_after = std::chrono::seconds(2);
    return o;
}
// #12145: the seat that decided the removal is gone. Another survivor delivers its notice, and the removed seat believes the decider's seal.
void another_survivor_delivers_the_notice() {
    for (const bool sealed : {true, false}) {
        Rig rig(3, waiting_room(), true, sealed); // control: without the keys only the decider's own word counts
        rig.network.cut(0, 2); rig.network.cut(1, 2);
        expect(rig.until([&] { return rig.count(Kind::departure) == 2; }, 30'000), "both survivors removed the seat");
        rig.stopped[0] = true; rig.network.cut(0, 1); // the decider leaves the game
        rig.run(1'000);
        rig.network.heal(1, 2);
        const bool told = rig.until([&] { return rig.stopped[2]; }, 5'000);
        expect(told == sealed, sealed ? "the last survivor tells the removed seat" : "without the decider's seal nobody else can tell it");
        if (sealed) expect(rig.results[2].size() == 1 && rig.results[2].front().kind == Kind::leave && rig.results[2].front().code == net::mesh_errors::left,
            "it leaves as removed");
    }
}
// What a seal of this pledge or confirmation covers: the frame without the (empty) masks of its seals.
Bytes statement(const net::MeshLossDecision& decision, net::MeshSeats present) {
    auto bytes = require(net::encode_mesh_pledge({decision, present, {}}));
    bytes.resize(bytes.size() - 2);
    return bytes;
}
Bytes statement(const net::MeshLossConfirmation& confirmation) {
    auto bytes = require(net::encode_mesh_confirmation(confirmation));
    bytes.resize(bytes.size() - 2 * static_cast<std::size_t>(std::popcount(confirmation.pledges)));
    return bytes;
}
// The decider's own seals of a confirmation, as only it can make them.
net::MeshSeals decider_seals(const net::MeshLossConfirmation& confirmation) {
    net::MeshSeals seals{};
    const auto decider = confirmation.proposal.decider;
    for (net::PeerIndex to = 0; to < net::max_match_seats; ++to)
        if (to != decider && (confirmation.proposal.active & net::mesh_seat(to)))
            seals[to] = net::mesh_seal(pair_key(decider, to), match_of(), decider, to, confirmation.proposal.incident, statement(confirmation));
    return seals;
}
bool told_to_leave(const Rig& rig, net::PeerIndex seat) {
    return std::any_of(rig.results[seat].begin(), rig.results[seat].end(),
        [](const auto& result) { return result.kind == Kind::leave && result.code == net::mesh_errors::left; });
}
// Nobody was told to leave and no other seat plays on without `seat`.
bool keeps_its_place(const Rig& rig, net::PeerIndex seat, net::PeerIndex modified) {
    if (told_to_leave(rig, seat)) return false;
    for (net::PeerIndex other = 0; other < rig.results.size(); ++other)
        for (const auto& result : rig.results[other])
            if (other != modified && result.kind == Kind::departure && (result.removed & net::mesh_seat(seat))) return false;
    return true;
}
std::string named(std::string_view what, unsigned count, net::PeerIndex modified, net::PeerIndex victim) {
    return std::string(what) + " (" + std::to_string(count) + " seats, seat " + std::to_string(modified) + " against " + std::to_string(victim) + ")";
}

// #12145, #12368: one seat alone, with its own keys and everything it was sent, cannot make a seat that was cut off leave.
void one_seat_alone_removes_nobody() {
    // Five seats: 3 and 4 are lost, 0 decides, 1 is the modified one and 3 the one it is after. All of 0, 1 and 2 are needed.
    Bytes genuine;
    const auto remove_two = [&](Rig& rig) {
        rig.network.on_send = [&](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) {
            if (from == 0 && to == 1 && frame.front() == net::mesh_confirm_kind) genuine.assign(frame.begin(), frame.end());
        };
        rig.network.isolate(3); rig.network.isolate(4);
        expect(rig.until([&] { return rig.count(Kind::departure) == 3; }, 30'000), "the three others removed both seats");
        for (const unsigned seat : {0U, 1U, 2U, 4U}) rig.stopped[seat] = true; // from here on only what the modified seat sends
        rig.network.heal(1, 3);
    };
    Rig rig(5, waiting_room());
    remove_two(rig);
    const auto notice = require(net::decode_mesh_confirmation(genuine));
    const auto& real = notice.confirmation;
    expect(real.proposal.decider == 0 && real.survivors == seats_of({0, 1, 2}) && real.pledges == seats_of({0, 1, 2})
        && notice.seals[0][3] && notice.seals[1][3] && notice.seals[2][3] && notice.seals[2][4], "three seats sealed the notice for both removed seats");
    const auto refused = [&](const net::MeshLossConfirmation& confirmation, const net::MeshSealRows& seals, const std::string& what) {
        rig.network.deliver(1, 3, require(net::encode_mesh_confirmation(confirmation, seals)));
        rig.run(500);
        expect(!rig.stopped[3] && rig.results[3].empty() && rig.errors[3].empty(), what + " removes nobody");
    };
    refused(real, {}, "a notice without seals");
    for (const net::PeerIndex by : {0U, 2U}) {
        const auto who = by == 0 ? std::string("the decider's") : std::string("a pledging seat's");
        const auto covered = by == 0 ? statement(real) : statement(real.proposal, real.present[by]);
        const auto with = [&](const std::optional<net::MeshSeal>& seal) { auto rows = notice.seals; rows[by][3] = seal; return rows; };
        auto flipped = *notice.seals[by][3]; flipped[31] ^= 1;
        refused(real, with(std::nullopt), "a notice without " + who + " seal");
        refused(real, with(flipped), who + " seal with one bit changed");
        refused(real, with(notice.seals[by][4]), who + " seal for another seat");
        refused(real, with(net::mesh_seal(pair_key(1, 3), match_of(), by, 3, 1, covered)), who + " seal made with the modified seat's own key");
        refused(real, with(net::mesh_seal(pair_key(by, 3), match_of(8), by, 3, 1, covered)), who + " seal of another match");
        refused(real, with(net::mesh_seal(pair_key(by, 3), match_of(), 3, by, 1, covered)), who + " seal with the two seats swapped");
        refused(real, with(net::mesh_seal(pair_key(by, 3), match_of(), by, 3, 2, covered)), who + " seal of another incident");
    }
    auto changed = real;
    ++changed.proposal.reports[0].revision; // still a well-formed notice that the selection rule accepts
    refused(changed, notice.seals, "a changed proposal under the real seals");
    changed = real; changed.present[2] = seats_of({2});
    refused(changed, notice.seals, "a changed list under the real seals");
    // The counter moved on (the seat came back and dropped again): the notice of the first removal is worth nothing.
    Rig later(5, waiting_room());
    for (auto& incident : later.incidents) expect(incident->restore_counter(2), "the second incident");
    const auto first = genuine;
    remove_two(later);
    later.network.deliver(1, 3, first);
    later.run(500);
    expect(!later.stopped[3] && later.results[3].empty(), "an old notice removes nobody");
    // The same path takes the genuine ones, so nothing above was refused for another reason.
    later.network.deliver(1, 3, genuine);
    rig.network.deliver(1, 3, first);
    for (auto* played : {&rig, &later}) expect(played->until([&] { return played->stopped[3]; }, 1'000)
        && told_to_leave(*played, 3), "the genuine notice is believed from the same seat");
}

// #12368: a confirmation in which one seat invents the reports and the pledges that remove another one. Every seat is connected.
std::optional<net::MeshLossConfirmation> invented(unsigned count, net::PeerIndex modified, net::PeerIndex victim) {
    const auto all = static_cast<net::MeshSeats>((1U << count) - 1U);
    net::MeshLossPolicy policy(modified, all, 1, Time(0), std::chrono::seconds(40));
    for (net::PeerIndex seat = 0; seat < count; ++seat) {
        net::MeshLinkReport row;
        row.incident = 1; row.revision = 1;
        row.relay_failed = seat == modified ? net::MeshSeats{} : seat == victim
            ? static_cast<net::MeshSeats>(all & ~net::mesh_seat(victim) & ~net::mesh_seat(modified)) : net::mesh_seat(victim);
        row.open = static_cast<net::MeshSeats>(all & ~net::mesh_seat(seat) & ~row.relay_failed);
        policy.report(seat, row, std::chrono::seconds(30));
    }
    const auto decision = policy.decide(std::chrono::seconds(32));
    if (!decision || (decision->survivors & net::mesh_seat(victim))) return std::nullopt; // with three seats the rule may name the third one
    return net::MeshLossConfirmation{*decision, all, decision->survivors, {}};
}
void invented_confirmations_remove_nobody() {
    unsigned tried = 0;
    for (unsigned count = 3; count <= 9; ++count)
        for (net::PeerIndex modified = 0; modified < count; ++modified)
            for (net::PeerIndex victim = 0; victim < count; ++victim) {
                if (victim == modified) continue;
                const auto forged = invented(count, modified, victim);
                if (!forged) continue;
                ++tried;
                const auto all = forged->proposal.active;
                const auto begin = [&](Rig& rig) {
                    net::MeshLinkReport row;
                    row.incident = 1; row.revision = 1; row.open = static_cast<net::MeshSeats>(all & ~net::mesh_seat(modified));
                    for (net::PeerIndex to = 0; to < count; ++to)
                        if (to != modified) rig.network.deliver(modified, to, require(net::encode_mesh_report(row, 0, all)));
                    rig.run(200);
                };
                // `key`: what the modified seat seals the others' invented pledges with.
                const auto send = [&](Rig& rig, const std::function<std::optional<net::MeshSeal>(net::PeerIndex, const Bytes&)>& key) {
                    net::MeshSealRows rows{};
                    rows[modified] = decider_seals(*forged);
                    for (net::PeerIndex by = 0; by < count; ++by)
                        if (by != modified && by != victim) rows[by][victim] = key(by, statement(forged->proposal, forged->present[by]));
                    rig.network.deliver(modified, victim, require(net::encode_mesh_confirmation(*forged, rows)));
                    rig.run(100);
                };
                const auto genuine = [&](net::PeerIndex by, const Bytes& covered) -> std::optional<net::MeshSeal> {
                    return net::mesh_seal(pair_key(by, victim), match_of(), by, victim, 1, covered);
                };
                Rig rig(count);
                begin(rig);
                send(rig, [](net::PeerIndex, const Bytes&) { return std::nullopt; });
                send(rig, [&](net::PeerIndex by, const Bytes& covered) {
                    return net::mesh_seal(pair_key(modified, victim), match_of(), by, victim, 1, covered); });
                send(rig, [&](net::PeerIndex by, const Bytes& covered) {
                    return net::mesh_seal(pair_key(modified, by), match_of(), by, victim, 1, covered); });
                send(rig, [&](net::PeerIndex by, const Bytes& covered) {
                    return net::mesh_seal(pair_key(by, victim), match_of(8), by, victim, 1, covered); });
                send(rig, [&](net::PeerIndex by, const Bytes& covered) {
                    return net::mesh_seal(pair_key(by, victim), match_of(), victim, by, 1, covered); });
                send(rig, [&](net::PeerIndex by, const Bytes& covered) { auto other = covered; other.back() ^= 1; return genuine(by, other); });
                expect(rig.incidents[victim]->running() && rig.incidents[victim]->incident() == 1, named("the forgeries arrive in the running incident", count, modified, victim));
                expect(rig.until([&] { return rig.count(Kind::restored) == count; }, 15'000) && rig.count(Kind::leave) == 0 && rig.count(Kind::departure) == 0,
                    named("invented reports and pledges change nothing", count, modified, victim));
                // The same confirmation is believed with the seals the others never made, and without keys at all.
                Rig sealed(count);
                begin(sealed); send(sealed, genuine);
                expect(told_to_leave(sealed, victim), named("control: only the missing seals refuse it", count, modified, victim));
                Rig bare(count, options(), true, false);
                begin(bare); send(bare, genuine);
                expect(told_to_leave(bare, victim), named("control: without keys it removes the seat", count, modified, victim));
            }
    expect(tried > 200, "nearly every pair of seats was tried: " + std::to_string(tried));
}

// The highest seat is really lost, and `decider` is the lowest seat that reaches everybody.
void lose_the_last(Rig& rig, unsigned count, net::PeerIndex decider) {
    if (decider == 0) rig.network.cut(count - 2, count - 1);
    for (net::PeerIndex seat = 0; seat < decider; ++seat) rig.network.cut(seat, count - 1);
}
template<class F> void every_modified_decider(F run) {
    for (unsigned count = 4; count <= 9; ++count)
        for (net::PeerIndex decider = 0; decider + 2 < count; ++decider)
            for (net::PeerIndex victim = 0; victim + 1 < count; ++victim)
                if (victim != decider) run(count, decider, victim);
}
// #12368: the decider leaves out the pledge of a seat that agreed, or never shows it the proposal. The others really pledged.
void left_out_pledges_remove_nobody() {
    enum class Way { drop, drop_and_change_lists, hide_the_proposal };
    const auto play = [](unsigned count, net::PeerIndex decider, net::PeerIndex victim, Way way, bool sealed) {
        auto rig = std::make_unique<Rig>(count, options(), true, sealed);
        const auto leave_out = [=](net::MeshConfirmationFrame frame) {
            auto& value = frame.confirmation;
            value.pledges &= static_cast<net::MeshSeats>(~net::mesh_seat(victim));
            value.survivors &= static_cast<net::MeshSeats>(~net::mesh_seat(victim));
            value.present[victim] = 0; frame.seals[victim] = {};
            if (way == Way::drop_and_change_lists) for (auto& list : value.present) list &= static_cast<net::MeshSeats>(~net::mesh_seat(victim));
            value.present[decider] = net::mesh_seat(decider);
            if (sealed) frame.seals[decider] = decider_seals(value);
            return require(net::encode_mesh_confirmation(value, frame.seals));
        };
        auto pledges = std::make_shared<std::array<std::optional<net::MeshPledge>, net::max_match_seats>>();
        *rig->tamper = [=](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) -> std::optional<Bytes> {
            if (from != decider && to == decider && frame.front() == net::mesh_pledge_kind) (*pledges)[from] = require(net::decode_mesh_pledge(frame));
            if (from == decider && to == victim && way == Way::hide_the_proposal && frame.front() == net::mesh_proposal_kind) return std::nullopt;
            if (from == decider && way != Way::hide_the_proposal && frame.front() == net::mesh_confirm_kind)
                return leave_out(require(net::decode_mesh_confirmation(frame)));
            return Bytes(frame.begin(), frame.end());
        };
        lose_the_last(*rig, count, decider);
        if (way == Way::hide_the_proposal) {
            rig->run(12'300); // past the cutoff
            net::MeshConfirmationFrame frame;
            auto& value = frame.confirmation;
            for (net::PeerIndex seat = 0; seat < count; ++seat) {
                const auto& pledge = (*pledges)[seat];
                if (!pledge) continue;
                value.proposal = pledge->decision; value.pledges = static_cast<net::MeshSeats>(value.pledges | net::mesh_seat(seat));
                value.present[seat] = pledge->present; frame.seals[seat] = pledge->seals; frame.seals[seat][seat].reset();
            }
            expect(std::popcount(value.pledges) + 2 == static_cast<int>(count), named("all but the two pledged", count, decider, victim));
            value.pledges = static_cast<net::MeshSeats>(value.pledges | net::mesh_seat(decider));
            value.survivors = value.proposal.survivors;
            const auto forged = leave_out(std::move(frame));
            for (net::PeerIndex to = 0; to < count; ++to) if (to != decider) rig->network.deliver(decider, to, forged);
        }
        rig->run(25'000);
        return rig;
    };
    every_modified_decider([&](unsigned count, net::PeerIndex decider, net::PeerIndex victim) {
        for (const auto way : {Way::drop, Way::drop_and_change_lists, Way::hide_the_proposal}) {
            const auto rig = play(count, decider, victim, way, true);
            expect(keeps_its_place(*rig, victim, decider), named("a left-out pledge removes nobody, way " + std::to_string(static_cast<int>(way)), count, decider, victim));
            for (net::PeerIndex seat = 0; seat < count; ++seat) expect(rig->errors[seat].empty(), "no protocol error");
        }
        expect(told_to_leave(*play(count, decider, victim, Way::drop_and_change_lists, false), victim),
            named("control: without keys the left-out pledge removes the seat", count, decider, victim));
    });
}

// #12368: the decider confirms honestly to everybody but one seat. The others pass it on, so that seat does not leave without a decision.
void a_withheld_confirmation_is_passed_on() {
    for (const bool restored : {true, false})
        every_modified_decider([&](unsigned count, net::PeerIndex decider, net::PeerIndex victim) {
            if (restored && decider != 0) return; // the lowest seat decides a restoration
            const auto play = [&](bool sealed) {
                auto rig = std::make_unique<Rig>(count, options(), true, sealed);
                *rig->tamper = [=](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) -> std::optional<Bytes> {
                    if (from == decider && to == victim && frame.front() == net::mesh_confirm_kind) return std::nullopt;
                    return Bytes(frame.begin(), frame.end());
                };
                lose_the_last(*rig, count, decider);
                if (restored) { rig->run(500); rig->network.heal(count - 2, count - 1); }
                rig->run(26'000);
                return rig;
            };
            const auto kind = restored ? Kind::restored : Kind::departure;
            const auto rig = play(true);
            expect(rig->results[victim].size() == 1 && rig->results[victim].front().kind == kind && rig->count(kind) == (restored ? count : count - 1),
                named("the withheld confirmation still arrives", count, decider, victim));
            const auto bare = play(false);
            expect(bare->results[victim].empty() || bare->results[victim].front().kind != kind, named("control: without keys nobody passes it on", count, decider, victim));
        });
}

// #12368: a seat that does not decide tells one other seat something else than the rest, so that one cannot agree to the honest proposal.
void different_reports_remove_nobody() {
    for (unsigned count = 4; count <= 9; ++count)
        for (net::PeerIndex modified = 1; modified + 1 < count; ++modified)
            for (net::PeerIndex victim = 1; victim + 1 < count; ++victim) {
                if (victim == modified) continue;
                const auto play = [&](bool lists) {
                    auto rig = std::make_unique<Rig>(count, options(), true, lists);
                    *rig->tamper = [=](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) -> std::optional<Bytes> {
                        if (from == modified && to == victim && frame.front() == net::mesh_report_kind) {
                            auto told = require(net::decode_mesh_report(frame));
                            const auto last = net::mesh_seat(count - 1);
                            if (!(told.active & last)) return Bytes(frame.begin(), frame.end());
                            told.report.revision += 1'000;
                            const bool open = (told.report.open & last) != 0;
                            told.report.open = static_cast<net::MeshSeats>(open ? told.report.open & ~last : told.report.open | last);
                            told.report.relay_failed = static_cast<net::MeshSeats>(open ? told.report.relay_failed | last : told.report.relay_failed & ~last);
                            return require(net::encode_mesh_report(told.report, told.elapsed_ms, told.active, told.released, told.ejected));
                        }
                        if (!lists && frame.front() == net::mesh_pledge_kind) // the rule before the lists: a missing pledge is reason enough
                            return require(net::encode_mesh_pledge({require(net::decode_mesh_pledge(frame)).decision, 0, {}}));
                        return Bytes(frame.begin(), frame.end());
                    };
                    lose_the_last(*rig, count, 0);
                    rig->run(37'000);
                    return rig;
                };
                expect(keeps_its_place(*play(true), victim, modified), named("different reports remove nobody", count, modified, victim));
                // The decider's own list still names the seat, so the control needs a majority of the others.
                if (count >= 5) expect(!keeps_its_place(*play(false), victim, modified), named("control: without the lists they do", count, modified, victim));
            }
}

// #12368: one seat tells another that the incident began ten minutes ago, so that its time would be over at once. Everybody is connected.
void an_invented_start_ends_nobody() {
    for (unsigned count = 3; count <= 9; ++count)
        for (net::PeerIndex modified = 0; modified < count; ++modified)
            for (net::PeerIndex victim = 0; victim < count; ++victim) {
                if (victim == modified) continue;
                const auto all = static_cast<net::MeshSeats>((1U << count) - 1U);
                const auto claim = [&](Rig& rig, net::PeerIndex from) {
                    net::MeshLinkReport row;
                    row.incident = 1; row.revision = 1; row.open = static_cast<net::MeshSeats>(all & ~net::mesh_seat(from));
                    rig.network.deliver(from, victim, require(net::encode_mesh_report(row, 600'000, all)));
                };
                Rig rig(count);
                claim(rig, modified);
                expect(rig.until([&] { return rig.count(Kind::restored) == count; }, 10'000) && rig.count(Kind::leave) == 0,
                    named("one invented start ends nobody", count, modified, victim));
                net::PeerIndex helper = 0;
                while (helper == modified || helper == victim) ++helper;
                Rig both(count);
                claim(both, modified); claim(both, helper);
                expect(both.until([&] { return both.stopped[victim]; }, 10'000) && both.results[victim].front().code == net::mesh_errors::no_majority,
                    named("control: two seats together are believed", count, modified, victim));
            }
}

// #12368: a seat that is really gone is still removed when its pledge is missing, also when it goes silent just before the cutoff.
// #12368: `lost` really drops. The modified seat says that its open pair to `victim` failed and proposes without the victim's report,
// which removes whoever is left out. The other seats see that the two reports contradict each other and have no choice of their own.
enum class Omit { lie, real_cut, victim_gone, victim_lost_another };
bool left_out_report_removes(unsigned count, net::PeerIndex modified, net::PeerIndex lost, net::PeerIndex victim, Omit how,
    net::MeshIncidentOptions settings = options(), unsigned seconds = 14) {
    Rig rig(count, settings);
    std::array<std::optional<net::MeshLinkReport>, net::max_match_seats> rows{};
    std::array<std::optional<net::MeshPledge>, net::max_match_seats> pledges{};
    *rig.tamper = [&](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) -> std::optional<Bytes> {
        if (from == modified) {
            if (frame.front() != net::mesh_report_kind) return std::nullopt; // its proposals and confirmation are made below
            auto told = require(net::decode_mesh_report(frame));
            if (told.report.incident == 0) return Bytes(frame.begin(), frame.end());
            told.report.open = static_cast<net::MeshSeats>(told.report.open & ~net::mesh_seat(victim));
            told.report.relay_failed = static_cast<net::MeshSeats>(told.report.relay_failed | net::mesh_seat(victim));
            rows[modified] = told.report;
            return require(net::encode_mesh_report(told.report, told.elapsed_ms, told.active, told.released, told.ejected));
        }
        if (to == modified && frame.front() == net::mesh_report_kind) rows[from] = require(net::decode_mesh_report(frame)).report;
        if (to == modified && frame.front() == net::mesh_pledge_kind) pledges[from] = require(net::decode_mesh_pledge(frame));
        return Bytes(frame.begin(), frame.end());
    };
    rig.network.isolate(lost);
    if (how == Omit::real_cut) rig.network.cut(modified, victim);
    if (how == Omit::victim_gone) rig.network.isolate(victim);
    if (how == Omit::victim_lost_another) rig.network.cut(victim, static_cast<net::PeerIndex>(lost - 1));
    const auto all = static_cast<net::MeshSeats>((1U << count) - 1U);
    const auto kept = static_cast<net::MeshSeats>(all & ~net::mesh_seat(lost) & ~net::mesh_seat(victim));
    for (unsigned second = 0; second < seconds && keeps_its_place(rig, victim, modified); ++second) {
        rig.run(1'000);
        net::MeshLossDecision decision;
        decision.incident = 1; decision.decider = modified; decision.active = all; decision.reported = decision.survivors = kept;
        decision.rule = net::MeshLossRule::majority_clique; decision.outcome = net::MeshLossOutcome::departure;
        bool ready = true;
        for (net::PeerIndex seat = 0; seat < count; ++seat) {
            if (!(kept & net::mesh_seat(seat))) continue;
            if (!rows[seat] || rows[seat]->incident != 1 || !(rows[seat]->relay_failed & net::mesh_seat(lost))) { ready = false; continue; }
            decision.reports[seat] = *rows[seat]; decision.reports[seat].rtt_ms.fill(0);
        }
        if (!ready) continue;
        // Also to the seat it leaves out: that one refuses it.
        for (net::PeerIndex to = 0; to < count; ++to)
            if (to != modified && to != lost) rig.network.deliver(modified, to, require(net::encode_mesh_proposal(decision)));
        rig.run(300);
        net::MeshConfirmationFrame frame;
        frame.confirmation.proposal = decision; frame.confirmation.survivors = frame.confirmation.pledges = kept;
        frame.confirmation.present[modified] = kept;
        bool pledged = true;
        for (net::PeerIndex seat = 0; seat < count; ++seat) {
            if (seat == modified || !(kept & net::mesh_seat(seat))) continue;
            if (!pledges[seat] || pledges[seat]->decision != decision) { pledged = false; continue; }
            frame.confirmation.present[seat] = pledges[seat]->present;
            frame.seals[seat] = pledges[seat]->seals; frame.seals[seat][seat].reset();
        }
        if (!pledged) continue;
        frame.seals[modified] = decider_seals(frame.confirmation);
        for (net::PeerIndex to = 0; to < count; ++to)
            if (to != modified && to != lost) rig.network.deliver(modified, to, require(net::encode_mesh_confirmation(frame.confirmation, frame.seals)));
        rig.run(200);
    }
    return !keeps_its_place(rig, victim, modified);
}
void a_left_out_report_removes_nobody() {
    for (unsigned count = 4; count <= 9; ++count) {
        const auto last = static_cast<net::PeerIndex>(count - 1);
        for (net::PeerIndex modified = 0; modified < 2; ++modified) for (net::PeerIndex victim = 0; victim < count; ++victim)
            for (const net::PeerIndex lost : {net::PeerIndex{0}, last}) {
                if (victim == modified || lost == modified || lost == victim) continue;
                if (modified == 1 && lost != 0 && victim != 0) continue; // the decider is the lowest seat that stays
                expect(!left_out_report_removes(count, modified, lost, victim, Omit::lie), named("a left-out report removes nobody", count, modified, victim));
                if (count >= 5) expect(left_out_report_removes(count, modified, lost, victim, Omit::victim_gone),
                    named("control: the same proposal removes a seat that is really gone", count, modified, victim));
            }
        if (count < 5) continue;
        // It really cuts its pair to a lower seat: the ordinary rule keeps the lower one.
        expect(!left_out_report_removes(count, 1, last, 0, Omit::real_cut), named("a real cut does not remove the lower seat", count, 1, 0));
        // The victim also lost the highest seat that is left. The ordinary rule keeps the lower one of those two, which is the victim.
        for (net::PeerIndex victim = 1; victim + 2U < count; ++victim)
            expect(!left_out_report_removes(count, 0, last, victim, Omit::victim_lost_another),
                named("a lie does not choose which seat of a lost pair goes", count, 0, victim));
    }
    auto room = options(std::chrono::seconds(50)); // a galactic room that keeps every seat
    room.drop_after = std::chrono::seconds(55); room.host_decides_pair = true;
    room.relay_failed = [](net::PeerIndex) { return false; };
    room.relay_holds = [](net::PeerIndex) { return true; };
    room.repair_open = [] { return true; };
    expect(!left_out_report_removes(5, 1, 0, 4, Omit::lie, room, 75), "a left-out report removes nobody in a galactic room");
    expect(left_out_report_removes(5, 1, 0, 4, Omit::victim_gone, room, 75), "control: a galactic room removes a seat that is really gone");
}

void incident_numbers_advance_one_at_a_time() {
    auto campaign = options(std::chrono::seconds(50));
    campaign.drop_after = std::chrono::seconds(55); campaign.host_decides_pair = true;
    constexpr auto all = seats_of({0, 1, 2, 3});
    for (net::PeerIndex sender = 0; sender < 4; ++sender) {
        Rig rig(4, campaign);
        const auto report_from_sender = [&](std::uint64_t number, std::uint64_t revision) {
            net::MeshLinkReport report;
            report.incident = number; report.revision = revision;
            report.open = static_cast<net::MeshSeats>(all & ~net::mesh_seat(sender));
            const auto frame = require(net::encode_mesh_report(report, 0, all));
            for (net::PeerIndex to = 0; to < 4; ++to)
                if (to != sender) require(rig.transports[sender]->send(to, frame));
        };
        rig.run(5'000);
        report_from_sender(1, 1000); rig.run(300);
        report_from_sender(~0ULL, 1001); rig.run(15'000);
        for (net::PeerIndex seat = 0; seat < 4; ++seat)
            expect(rig.incidents[seat]->incident() == 2 && !rig.incidents[seat]->running(),
                named("restoration advances exactly once", 4, sender, seat));

        rig.network.cut(1, 2); rig.run(500); rig.network.heal(1, 2); rig.run(20'000);
        for (net::PeerIndex seat = 0; seat < 4; ++seat)
            expect(!rig.stopped[seat] && rig.results[seat].size() == 2 && rig.results[seat].back().kind == Kind::restored
                && rig.results[seat].back().incident == 2, named("the next short loss is repaired", 4, sender, seat));
    }
}

void a_returner_can_catch_up_one_incident() {
    PairNetwork network(3);
    PairTransport transport(network, 2);
    constexpr auto all = seats_of({0, 1, 2});
    net::MeshIncident incident(transport, all, options());
    const auto receive = [&](std::uint64_t number) {
        net::MeshLinkReport report;
        report.incident = number; report.revision = 1; report.open = seats_of({1, 2});
        require(incident.receive({0, require(net::encode_mesh_report(report, 0, all))}, Time(1'000)));
    };
    receive(1);
    receive(3);
    expect(incident.running() && incident.incident() == 1, "a report cannot skip an incident");
    receive(2);
    expect(incident.running() && incident.incident() == 2, "a returner joins the next incident");
}

// A departed seat misses two complete restorations. Only a fresh recovery can bring
// its counter across that gap. Opening the pairs alone must not count as a return.
void a_seat_misses_two_incidents() {
    constexpr auto survivors = seats_of({0, 1, 2}), all = seats_of({0, 1, 2, 3});
    for (const bool returns : {false, true}) {
        Rig rig(4);
        rig.stopped[3] = true;
        for (unsigned seat = 0; seat < 3; ++seat) rig.incidents[seat]->set_active(survivors);
        for (const unsigned peer : {1U, 2U}) {
            rig.network.cut(0, peer); rig.run(500); rig.network.heal(0, peer); rig.run(20'000);
        }
        for (unsigned seat = 0; seat < 3; ++seat)
            expect(rig.incidents[seat]->incident() == 3 && rig.results[seat].size() == 2
                && rig.incidents[seat]->active() == survivors, "the survivors completed both incidents");
        expect(rig.incidents[3]->incident() == 1 && rig.results[3].empty(), "the absent seat missed both");

        if (returns) {
            auto settings = options();
            settings.seal = seal_of(3);
            auto recovered = std::make_unique<net::MeshIncident>(*rig.outgoing[3], all, settings);
            expect(recovered->restore_counter(rig.incidents[0]->incident()), "the return takes the survivors' counter");
            rig.incidents[3] = std::move(recovered);
            rig.stopped[3] = false;
            for (unsigned seat = 0; seat < 3; ++seat) rig.incidents[seat]->set_active(all);
        } else {
            // The old instance is still in its own incident. Even matching membership
            // and repeated reports of the current number cannot replace recovery.
            const auto now = Time(rig.now);
            rig.network.isolate(3);
            require(rig.incidents[3]->service(now));
            for (unsigned seat = 0; seat < 3; ++seat) rig.network.heal(seat, 3);
            net::MeshLinkReport report;
            report.incident = rig.incidents[0]->incident(); report.open = seats_of({1, 2, 3});
            for (unsigned revision = 1; revision <= 3; ++revision) {
                report.revision = revision;
                require(rig.incidents[3]->receive({0, require(net::encode_mesh_report(report, 0, all))}, now + Time(revision)));
            }
            expect(rig.incidents[3]->running() && rig.incidents[3]->incident() == 1,
                "reports alone do not bridge two missed incidents");
        }
        rig.network.cut(1, 2); rig.run(500); rig.network.heal(1, 2); rig.run(20'000);
        for (unsigned seat = 0; seat < (returns ? 4U : 3U); ++seat)
            expect(!rig.stopped[seat] && !rig.results[seat].empty() && rig.results[seat].back().kind == Kind::restored
                && rig.results[seat].back().incident == 3 && rig.results[seat].back().survivors == (returns ? all : survivors),
                returns ? "the returner and survivors repair the next loss together" : "the survivors repair the next loss alone");
    }
}

void recovered_incident_skips_zero() {
    Rig rig(3);
    for (auto& incident : rig.incidents) {
        expect(!incident->restore_counter(~0ULL), "recovery refuses the maximum counter");
        expect(incident->restore_counter(~0ULL - 1), "recovery accepts the last usable counter");
    }
    rig.network.cut(1, 2); rig.run(500); rig.network.heal(1, 2); rig.run(15'000);
    for (const auto& incident : rig.incidents)
        expect(incident->incident() == 1 && !incident->running(), "the next incident skips the reserved counters");
}

// #12368: the last seat is really gone. One seat sends another a report with a higher incident number, at any moment of the agreement.
void an_invented_number_undoes_no_removal() {
    for (unsigned count = 5; count <= 9; ++count) for (const std::uint64_t at : {500ULL, 4'000ULL, 11'800ULL, 11'900ULL, 12'000ULL, 12'100ULL})
        for (const std::uint64_t number : {2ULL, 999ULL, ~0ULL}) {
            Rig rig(count);
            const net::PeerIndex modified = 1, victim = 2, lost = static_cast<net::PeerIndex>(count - 1);
            const auto when = ", number " + std::to_string(number) + " at " + std::to_string(at) + " ms";
            rig.network.isolate(lost);
            rig.run(at);
            net::MeshLinkReport report;
            report.incident = number; report.revision = 1;
            report.open = static_cast<net::MeshSeats>(((1U << count) - 1U) & ~net::mesh_seat(modified));
            rig.network.deliver(modified, victim, require(net::encode_mesh_report(report, 0, static_cast<net::MeshSeats>((1U << count) - 1U))));
            rig.run(60'000);
            for (net::PeerIndex seat = 0; seat < lost; ++seat) {
                expect(keeps_its_place(rig, seat, modified), named("an invented number removes nobody" + when, count, modified, seat));
                // From 4 s on every seat has pledged the removal, so it simply goes ahead.
                if (at >= 4'000) expect(rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure
                    && rig.results[seat].front().removed == net::mesh_seat(lost), named("the pledged removal goes ahead" + when, count, modified, seat));
            }
        }
}

void a_vanished_seat_is_still_left_out() {
    for (unsigned count = 5; count <= 9; ++count)
        for (const std::uint64_t vanish_at : {0ULL, 11'500ULL}) {
            const net::PeerIndex gone = 1;
            Rig rig(count, options(), true);
            *rig.tamper = [&](net::PeerIndex from, net::PeerIndex, std::span<const std::uint8_t> frame) -> std::optional<Bytes> {
                if (vanish_at == 0 && from == 0 && frame.front() == net::mesh_proposal_kind) rig.stopped[gone] = true;
                if (from == gone && frame.front() == net::mesh_pledge_kind) return std::nullopt;
                return Bytes(frame.begin(), frame.end());
            };
            lose_the_last(rig, count, 0);
            if (vanish_at != 0) { rig.run(vanish_at); rig.stopped[gone] = true; }
            const auto survivors = static_cast<net::MeshSeats>(((1U << count) - 1U) & ~net::mesh_seat(gone) & ~net::mesh_seat(count - 1));
            expect(rig.until([&] { return rig.count(Kind::departure) == count - 2; }, 25'000), "the seats that are left go on: " + std::to_string(count));
            expect(rig.now <= 18'000, "within six seconds after the cutoff: " + std::to_string(rig.now));
            for (net::PeerIndex seat = 0; seat < count; ++seat) if (survivors & net::mesh_seat(seat))
                expect(rig.results[seat].size() == 1 && rig.results[seat].front().survivors == survivors, "every one of them with the same seats");
        }
    // The price: a seat that is still there and does not pledge is not removed, so nobody can agree.
    Rig silent(5);
    *silent.tamper = [](net::PeerIndex from, net::PeerIndex, std::span<const std::uint8_t> frame) -> std::optional<Bytes> {
        if (from == 1 && frame.front() == net::mesh_pledge_kind) return std::nullopt;
        return Bytes(frame.begin(), frame.end());
    };
    lose_the_last(silent, 5, 0);
    silent.run(40'000);
    expect(silent.count(Kind::departure) == 0 && silent.count(Kind::leave) == 5, "a present seat without a pledge ends the agreement for everybody");
}

// #12368: after the agreement the decider tells one seat a second, different and well-sealed story.
void a_second_confirmation_changes_nothing() {
    Rig rig(5, options(), false);
    Bytes genuine;
    rig.network.on_send = [&](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) {
        if (from == 0 && to == 1 && frame.front() == net::mesh_confirm_kind) genuine.assign(frame.begin(), frame.end());
    };
    lose_the_last(rig, 5, 0);
    expect(rig.until([&] { return rig.count(Kind::departure) == 4; }, 30'000), "four seats agreed");
    auto second = require(net::decode_mesh_confirmation(genuine));
    second.confirmation.present[0] = seats_of({0});
    second.seals[0] = decider_seals(second.confirmation);
    rig.network.deliver(0, 1, require(net::encode_mesh_confirmation(second.confirmation, second.seals)));
    rig.run(1'000);
    expect(!rig.stopped[1] && rig.results[1].size() == 1 && rig.errors[1].empty(), "the first confirmation counts");
}

// Honest removals with the keys of a room: every seat, 3 to 9 seats, and any survivor tells the removed one when it is back.
void honest_removals_with_seals() {
    for (unsigned count = 3; count <= 9; ++count)
        for (net::PeerIndex gone = 0; gone < count; ++gone) {
            Rig rig(count, waiting_room());
            rig.network.isolate(gone);
            expect(rig.until([&] { return rig.count(Kind::departure) == count - 1; }, 30'000), named("everybody else removes the lost seat", count, 0, gone));
            for (net::PeerIndex seat = 0; seat < count; ++seat) if (seat != gone)
                expect(rig.results[seat].front().removed == net::mesh_seat(gone), "and only that one");
            const net::PeerIndex teller = gone == count - 1 ? count - 2 : count - 1; // not the decider
            for (net::PeerIndex seat = 0; seat < count; ++seat) if (seat != gone && seat != teller) rig.stopped[seat] = true;
            rig.network.heal(teller, gone);
            expect(rig.until([&] { return rig.stopped[gone]; }, 5'000) && told_to_leave(rig, gone), named("one survivor tells it", count, teller, gone));
        }
}

// #11147: with drop_after the majority gives a missing seat up although the room still holds it and no repair has reported
// failed: it removes the seat at the window's deadline and plays on. The missing seat itself and an even split have no
// majority and keep waiting. The seat that was given up is told when its pairs return.
void dropped_seat_is_given_up_after_the_repair_time() {
    const auto held_room = [](net::MeshIncidentOptions value) {
        value.rounds = 1;
        value.relay_failed = [](net::PeerIndex) { return false; }; // every new repair attempt takes the evidence back
        value.relay_holds = [](net::PeerIndex) { return true; };   // the room never releases the seat
        value.repair_open = [] { return true; };
        return value;
    };
    auto dropping = held_room(options());
    dropping.drop_after = std::chrono::seconds(2);
    Rig rig(3, dropping);
    // A silent peer: both ends still read the pairs open until the link watchdog closes them.
    rig.network.go_silent(0, 2); rig.network.go_silent(1, 2);
    rig.run(3'000);
    expect(rig.results[0].empty() && rig.results[1].empty(), "a silent pair that still reads open starts no incident");
    rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(1'800);
    expect(rig.count(Kind::departure) == 0 && rig.count(Kind::leave) == 0, "nobody is removed inside the repair time");
    rig.run(12'000);
    for (const unsigned seat : {0U, 1U})
        expect(rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure
            && rig.results[seat].front().removed == seats_of({2}),
            "seat " + std::to_string(seat) + " removes the held seat at the first window's deadline");
    expect(rig.results[2].empty(), "the seat that dropped reaches nobody and goes on waiting");
    rig.network.heal(0, 2); rig.network.heal(1, 2);
    expect(rig.until([&] { return !rig.results[2].empty(); }, 5'000) && rig.results[2].front().kind == Kind::leave
        && rig.results[2].front().code == net::mesh_errors::left, "the returner learns that it was removed");

    Rig waiting(3, held_room(options()));
    waiting.network.cut(0, 2); waiting.network.cut(1, 2);
    waiting.run(60'000);
    expect(waiting.count(Kind::departure) == 0 && waiting.results[0].empty() && waiting.results[1].empty(),
        "without drop_after the survivors wait as long as the room holds the seat");

    Rig back(3, dropping);
    back.network.cut(0, 2); back.network.cut(1, 2);
    back.run(1'000);
    back.network.heal(0, 2); back.network.heal(1, 2);
    expect(back.until([&] { return back.count(Kind::restored) == 3; }, 15'000) && back.count(Kind::departure) == 0,
        "a seat that is back inside the repair time keeps its place");

    Rig split(4, dropping);
    for (const unsigned left : {0U, 1U}) for (const unsigned right : {2U, 3U}) split.network.cut(left, right);
    split.run(60'000);
    expect(split.count(Kind::departure) == 0, "an even split gives nobody up");

    // One broken pair between two seats that both reach the third: both are reached by the majority, so neither is given up.
    Rig broken(3, dropping);
    broken.network.cut(0, 2);
    broken.run(60'000);
    expect(broken.count(Kind::departure) == 0 && broken.count(Kind::leave) == 0, "a seat that is still reached is not removed");

    // A dropped player with one pair back (the other dials on its own timer) costs nobody their seat, the healthy one included.
    Rig partly(3, dropping);
    partly.network.cut(0, 1); partly.network.cut(2, 1);
    partly.run(2'500); // past drop_after, before the survivors could decide
    partly.network.heal(0, 1);
    partly.run(30'000);
    expect(partly.count(Kind::departure) == 0 && partly.count(Kind::leave) == 0,
        "half-way back: neither the returner nor the seat it does not reach yet is removed");
    partly.network.heal(2, 1);
    expect(partly.until([&] { return partly.count(Kind::restored) == 3; }, 30'000) && partly.count(Kind::departure) == 0,
        "the second pair completes the return");

    // Each missing seat has its own time: a second loss late in the first one's window is not cut short by it.
    Rig late(5, dropping);
    late.network.isolate(4);
    late.run(1'500);
    late.network.isolate(3);
    late.run(2'900); // 4.4 s after the first loss, 2.9 s after the second
    for (const unsigned other : {0U, 1U, 2U}) late.network.heal(3, other);
    late.run(20'000);
    for (const unsigned seat : {0U, 1U, 2U})
        expect(late.results[seat].size() == 1 && late.results[seat].front().kind == Kind::departure
            && late.results[seat].front().removed == seats_of({4}),
            "seat " + std::to_string(seat) + " gives up only the seat that stayed away");
}

// #11147: "Keep the seat open". The choice of one survivor reaches all of them and the seat is removed well before the window
// ends; a choice that would leave no majority is ignored.
void chosen_seat_is_removed_at_once() {
    const auto held_room = [] {
        auto value = options();
        value.rounds = 1;
        value.repair_grace = std::chrono::seconds(50);
        value.drop_after = std::chrono::seconds(55);
        value.relay_failed = [](net::PeerIndex) { return false; };
        value.relay_holds = [](net::PeerIndex) { return true; };
        value.repair_open = [] { return true; };
        return value;
    };
    const auto removed_two = [](const Rig& rig, const unsigned seat) {
        return rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure
            && rig.results[seat].front().removed == seats_of({2});
    };
    Rig rig(3, held_room());
    rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(10'000);
    const auto status = rig.incidents[0]->wait_status(Time(static_cast<std::int64_t>(rig.now)));
    expect(status && status->missing == seats_of({2}) && status->released == 0 && status->majority && status->remaining
        && status->remaining->count() >= 49'000 && status->remaining->count() <= 51'000,
        "the incident names the missing seat and the time left of the 60 s");
    rig.incidents[1]->release(seats_of({2}));
    rig.run(8'000);
    for (const unsigned seat : {0U, 1U})
        expect(removed_two(rig, seat), "seat " + std::to_string(seat) + " removes the chosen seat at once");

    // A silent peer whose pairs still read open is still connected: no incident, and the choice removes nobody.
    Rig silent(3, held_room());
    silent.network.go_silent(0, 2); silent.network.go_silent(1, 2);
    silent.run(5'000);
    expect(!silent.incidents[0]->wait_status(Time(static_cast<std::int64_t>(silent.now))), "no incident on an open link");
    silent.incidents[0]->release(seats_of({2}));
    silent.run(8'000);
    expect(silent.count(Kind::departure) == 0 && silent.count(Kind::leave) == 0, "an open link is not given up");

    // One broken pair: the chooser cannot reach the seat, the others still can, so nobody is removed.
    Rig partly(3, held_room());
    partly.network.cut(1, 2);
    partly.run(5'000);
    const auto seen = partly.incidents[1]->wait_status(Time(static_cast<std::int64_t>(partly.now)));
    expect(seen && seen->missing == 0, "a seat the others reach is not missing");
    partly.incidents[1]->release(seats_of({2}));
    partly.run(8'000);
    expect(partly.count(Kind::departure) == 0 && partly.count(Kind::leave) == 0, "a seat the others reach is not removed");

    // A player half way back (one of four still without the pair) keeps the seat, whoever chooses.
    Rig returning(4, held_room());
    returning.network.cut(0, 3); returning.network.cut(1, 3); returning.network.cut(2, 3);
    returning.run(5'000);
    returning.network.heal(0, 3);
    returning.run(2'000);
    for (const unsigned seat : {1U, 2U}) returning.incidents[seat]->release(seats_of({3}));
    returning.run(8'000);
    expect(returning.count(Kind::departure) == 0 && returning.count(Kind::leave) == 0, "a returning seat is not removed");

    // Two of four gone: no majority, so neither the choice nor the window removes anybody.
    Rig split(4, held_room());
    for (const unsigned left : {0U, 1U}) for (const unsigned right : {2U, 3U}) split.network.cut(left, right);
    split.run(5'000);
    split.incidents[0]->release(seats_of({2, 3}));
    split.run(10'000);
    expect(split.count(Kind::departure) == 0 && split.count(Kind::leave) == 0, "no choice without a majority");

    // Nobody chooses: the same seat goes when the 60 s window ends, not before.
    Rig waited(3, held_room());
    waited.network.cut(0, 2); waited.network.cut(1, 2);
    waited.run(59'000);
    expect(waited.count(Kind::departure) == 0, "nobody is removed before the window ends");
    waited.run(3'000);
    for (const unsigned seat : {0U, 1U})
        expect(removed_two(waited, seat), "seat " + std::to_string(seat) + " removes the seat when the window ends");
}

// #11358: a match of two. The host alone decides, on the clock of the bigger rooms: it gives the guest up after 60 s or when its
// player chooses, and the guest never decides anything.
void host_decides_a_pair() {
    static_assert(net::mesh_decides(1, 3, net::PeerIndex{0}) && !net::mesh_decides(2, 3, net::PeerIndex{0}) && !net::mesh_decides(1, 3, std::nullopt));
    static_assert(!net::mesh_decides(1, 7, net::PeerIndex{0}) && net::mesh_decides(6, 7, net::PeerIndex{0}) && !net::mesh_decides(3, 15, net::PeerIndex{0}));
    const auto room = [](const bool pair = true) {
        auto value = options();
        value.repair_grace = std::chrono::seconds(50);
        value.drop_after = std::chrono::seconds(55);
        value.host_decides_pair = pair;
        value.relay_failed = [](net::PeerIndex) { return false; };
        value.relay_holds = [](net::PeerIndex) { return true; };
        value.repair_open = [] { return true; };
        return value;
    };
    const auto removed_guest = [](const Rig& rig) {
        return rig.results[0].size() == 1 && rig.results[0].front().kind == Kind::departure && rig.results[0].front().removed == seats_of({1});
    };
    const auto status = [](const Rig& rig, const unsigned seat) { return rig.incidents[seat]->wait_status(Time(static_cast<std::int64_t>(rig.now))); };

    Rig waited(2, room());
    waited.network.cut(0, 1);
    waited.run(10'000);
    const auto host = status(waited, 0), guest = status(waited, 1);
    expect(host && host->majority && host->missing == seats_of({1}) && host->remaining && host->remaining->count() >= 49'000
        && host->remaining->count() <= 51'000, "pair: the host reads who is missing and the time left");
    expect(guest && !guest->majority, "pair: the guest can not decide");
    expect(waited.incidents[0]->owns_closed_link(1) && !waited.incidents[0]->can_eject(1), "pair: the hold owns the lost link and offers no Kick");
    waited.incidents[1]->release(seats_of({0}));
    waited.run(48'500);
    expect(waited.results[0].empty() && waited.results[1].empty(), "pair: nobody is given up before the 60 s are over, whatever the guest chooses");
    waited.run(3'500);
    expect(removed_guest(waited) && waited.results[1].empty(), "pair: the host gives the guest up at 60 s, the guest goes on waiting");
    waited.run(30'000);
    waited.network.heal(0, 1);
    expect(waited.until([&] { return !waited.results[1].empty(); }, 5'000) && waited.results[1].front().kind == Kind::leave
        && waited.results[1].front().code == net::mesh_errors::left, "pair: a guest that is back later learns that it was given up");
    expect(waited.results[0].size() == 1, "pair: and the host's match is not touched");

    Rig chosen(2, room());
    chosen.network.cut(0, 1);
    chosen.run(5'000);
    chosen.incidents[0]->release(seats_of({1}));
    chosen.run(4'000);
    expect(removed_guest(chosen) && chosen.results[1].empty(), "pair: the host's choice gives the guest up at once");

    for (const std::uint64_t away : {std::uint64_t{1'000}, std::uint64_t{20'000}, std::uint64_t{50'000}}) {
        Rig back(2, room());
        back.network.cut(0, 1);
        back.run(away);
        back.network.heal(0, 1);
        expect(back.until([&] { return back.count(Kind::restored) == 2; }, 9'000) && back.count(Kind::departure) == 0 && back.count(Kind::leave) == 0,
            "pair: a guest back after " + std::to_string(away) + " ms keeps the seat");
        back.network.cut(0, 1);
        back.run(62'500);
        expect(back.results[0].size() == 2 && back.results[0].back().kind == Kind::departure, "pair: a second loss has its own 60 s");
    }

    Rig left(2, room());
    left.network.cut(0, 1);
    left.run(5'000);
    left.network.heal(0, 1);
    left.step(100);
    left.incidents[0]->abandon_pair();
    expect(!left.incidents[0]->running() && !left.incidents[0]->owns_closed_link(1), "pair: a guest whose match is over no longer holds the host");
    left.stopped[1] = true;
    left.run(70'000);
    expect(left.results[0].empty(), "pair: and the agreement says nothing about it any more");

    // A larger room that is down to two (#11439): the lowest seat left decides, whichever that is, once both know that only two are left.
    for (const auto& [host_seat, guest_seat] : {std::pair{0U, 1U}, std::pair{0U, 2U}, std::pair{1U, 2U}}) {
        const auto said = "pair of three, seats " + std::to_string(host_seat) + " and " + std::to_string(guest_seat) + ": ";
        Rig down(3, room());
        const auto left_seats = static_cast<net::MeshSeats>(net::mesh_seat(host_seat) | net::mesh_seat(guest_seat));
        const unsigned gone = 3 - host_seat - guest_seat;
        down.stopped[gone] = true;
        for (const auto seat : {host_seat, guest_seat}) {
            down.incidents[seat]->set_active(left_seats, false);
            expect(!down.incidents[seat]->owns_closed_link(seat == host_seat ? guest_seat : host_seat), said + "one seat's word that the third is gone holds nothing");
            down.incidents[seat]->set_active(left_seats);
        }
        down.network.cut(host_seat, guest_seat);
        down.run(48'500);
        expect(down.incidents[host_seat]->owns_closed_link(guest_seat) && down.results[host_seat].empty() && !down.incidents[host_seat]->can_eject(guest_seat),
            said + "the loss is held, with no Kick");
        down.run(13'500);
        expect(down.results[host_seat].size() == 1 && down.results[host_seat].front().kind == Kind::departure
            && down.results[host_seat].front().removed == net::mesh_seat(guest_seat) && down.results[guest_seat].empty(), said + "the lower seat gives the other one up at 60 s");
    }

    Rig plain(2, room(false));
    plain.network.cut(0, 1);
    plain.run(70'000);
    expect(plain.results[0].empty() && plain.results[1].empty() && !plain.incidents[0]->owns_closed_link(1), "two seats without the host's rule have no hold");
}

// The returner's first reattachment fails because its network is still down (1519, not an answer of the room); a later one
// succeeds. Its incident must not end in between: on the rig a Rejoin press 0.4 s before the network was back made it give up.
// #11147: the host's Kick. It takes a seat that is still reached, every survivor settles it, the seat reads that it was removed,
// and nobody but the host can do it.
void host_removes_a_seat() {
    const auto room = [] {
        auto value = options();
        value.rounds = 1;
        value.repair_grace = std::chrono::seconds(50);
        value.drop_after = std::chrono::seconds(55);
        value.relay_failed = [](net::PeerIndex) { return false; };
        value.relay_holds = [](net::PeerIndex) { return true; };
        value.repair_open = [] { return true; };
        return value;
    };
    const auto left_as = [](const Rig& rig, const unsigned seat) {
        return rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::leave ? rig.results[seat].front().code : std::string();
    };
    const auto removed = [](const Rig& rig, const unsigned seat, const unsigned gone) {
        return rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure
            && rig.results[seat].front().removed == seats_of({gone});
    };
    for (const unsigned count : {3U, 4U, 9U}) {
        const auto label = std::to_string(count) + " seats: ";
        const unsigned target = count - 1;
        Rig rig(count, room());
        rig.run(2'000);
        expect(rig.incidents[0]->can_eject(static_cast<net::PeerIndex>(target)) && !rig.incidents[1]->can_eject(static_cast<net::PeerIndex>(target))
                && !rig.incidents[0]->can_eject(0), label + "only the host may remove, and never itself");
        rig.incidents[0]->eject(seats_of({target}));
        rig.run(8'000);
        for (unsigned seat = 0; seat < target; ++seat)
            expect(removed(rig, seat, target) && rig.incidents[seat]->ejected() == seats_of({target}),
                label + "seat " + std::to_string(seat) + " removes the reached seat and knows the host did");
        expect(left_as(rig, target) == net::mesh_errors::kicked, label + "the removed seat leaves as removed by the host");

        // A modified game that ignores the removal and goes on reporting that it reaches everybody does not hold it up.
        Rig deaf(count, room());
        *deaf.tamper = [&](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) -> std::optional<Bytes> {
            if (from != 0 || to != target || frame.front() != net::mesh_report_kind) return Bytes(frame.begin(), frame.end());
            const auto told = require(net::decode_mesh_report(frame));
            return require(net::encode_mesh_report(told.report, told.elapsed_ms, told.active, told.released, 0));
        };
        deaf.run(2'000);
        deaf.incidents[0]->eject(seats_of({target}));
        deaf.run(8'000);
        for (unsigned seat = 0; seat < target; ++seat)
            expect(removed(deaf, seat, target), label + "seat " + std::to_string(seat) + " removes a seat that ignores the host");
    }

    Rig guest(3, room());
    guest.run(2'000);
    guest.incidents[1]->eject(seats_of({2}));
    guest.run(8'000);
    expect(guest.count(Kind::departure) == 0 && guest.count(Kind::leave) == 0, "a guest's removal does nothing");

    // A forged report: a guest's own, well-formed, naming a seat as removed by it. It neither removes nor ends anybody.
    Rig forged(3, room());
    forged.run(2'000);
    net::MeshLinkReport report;
    report.incident = 1; report.revision = 1; report.open = seats_of({0, 2});
    const auto frame = require(net::encode_mesh_report(report, 0, seats_of({0, 1, 2}), 0, seats_of({2})));
    for (const net::PeerIndex to : {net::PeerIndex{0}, net::PeerIndex{2}}) expect(static_cast<bool>(forged.transports[1]->send(to, frame)), "sent");
    forged.run(8'000);
    for (unsigned seat = 0; seat < 3; ++seat) expect(forged.incidents[seat]->ejected() == 0, "a forged removal is not believed");
    expect(forged.count(Kind::departure) == 0 && forged.count(Kind::leave) == 0, "and nobody is removed by it");

    // A player who hangs (open links, nothing heard) is removed the same way; so is one nobody reaches.
    for (const bool lost : {false, true}) {
        Rig rig(3, room());
        rig.run(2'000);
        if (lost) { rig.network.cut(0, 2); rig.network.cut(1, 2); }
        else { rig.network.go_silent(0, 2); rig.network.go_silent(1, 2); }
        rig.run(2'000);
        rig.incidents[0]->eject(seats_of({2}));
        rig.run(8'000);
        for (const unsigned seat : {0U, 1U})
            expect(removed(rig, seat, 2), std::string(lost ? "a lost" : "a silent") + " seat is removed at the host's word");
    }

    // No majority without both of them: the host cannot remove one of three while another is lost.
    Rig short_of(3, room());
    short_of.network.cut(0, 1);
    short_of.run(500);
    expect(!short_of.incidents[0]->can_eject(2), "a removal that would leave no majority is not offered");
}

void returner_waits_out_a_failed_reattachment() {
    unsigned attempt_code = 1519;
    auto o = options(); o.rounds = 1;
    o.relay_failed = [](net::PeerIndex) { return false; };
    o.relay_holds = [](net::PeerIndex) { return true; };
    o.repair_open = [&] { return !net::gns_repair_ends_seat(attempt_code); };
    Rig rig(3, o);
    rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(40'000);
    expect(rig.results[2].empty(), "the returner keeps waiting after an attempt that failed for the network");
    attempt_code = 0;
    rig.network.heal(0, 2); rig.network.heal(1, 2);
    rig.run(70'000);
    expect(rig.count(Kind::leave) == 0 && rig.count(Kind::restored) == 3, "a later attempt brings the returner back into the match");
}

// The returner pledges the restoration and its links drop before the confirmation reaches it. The others count that incident
// done and begin the next one; the returner is still in the old one. Once the links are back (after the confirmation is no
// longer resent) they have to meet in one incident again, or the match stalls and ends for everyone.
void returner_misses_the_restoration_confirmation() {
    auto o = options(); o.rounds = 1;
    o.relay_failed = [](net::PeerIndex) { return false; };
    o.relay_holds = [](net::PeerIndex) { return true; };
    o.repair_open = [] { return true; };
    Rig rig(3, o);
    rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(300);
    rig.network.heal(0, 2); rig.network.heal(1, 2);
    bool dropped = false;
    rig.network.on_send = [&](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> bytes) {
        if (!dropped && from == 0 && to == 2 && bytes.front() == net::mesh_confirm_kind) {
            dropped = true; rig.network.cut(0, 2); rig.network.cut(1, 2);
        }
    };
    rig.run(30'000); // past the window in which the confirmation is resent
    expect(dropped, "the confirmation to the returner was cut off");
    rig.network.heal(0, 2); rig.network.heal(1, 2);
    rig.run(700'000);
    expect(rig.count(Kind::leave) == 0, "a missed confirmation does not end the match");
    for (const unsigned seat : {0U, 1U, 2U})
        expect(!rig.results[seat].empty() && rig.results[seat].back().kind == Kind::restored
                && rig.results[seat].back().incident == rig.results[0].back().incident,
            "seat " + std::to_string(seat) + " ends restored in the incident the others are in");
}

void two_all_open_seats() {
    Rig rig(5);
    rig.network.cut(0, 1);
    rig.run(30'000);
    expect(sent_by(rig, 2, net::mesh_proposal_kind) >= 1 && sent_by(rig, 3, net::mesh_proposal_kind) == 0
        && sent_by(rig, 4, net::mesh_proposal_kind) == 0, "five seats, ab lost: only c announces and d/e defer");
    for (const net::PeerIndex seat : {0U, 2U, 3U, 4U}) {
        expect(rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure
            && rig.results[seat].front().survivors == seats_of({0, 2, 3, 4}), "the higher seat of the lost pair leaves, everyone else continues");
    }
    expect(rig.results[1].size() == 1 && rig.results[1].front().kind == Kind::leave && rig.results[1].front().code == net::mesh_errors::left,
        "seat b leaves");
}

void forged_controls() {
    Rig rig(5);
    std::vector<std::uint8_t> legit;
    std::size_t pledges_to_forger{};
    rig.network.on_send = [&](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) {
        if (from == 2 && to == 3 && frame.front() == net::mesh_proposal_kind && legit.empty()) legit.assign(frame.begin(), frame.end());
        if (frame.front() == net::mesh_pledge_kind && to == 4) ++pledges_to_forger;
    };
    rig.network.cut(0, 1);
    expect(rig.until([&] { return !legit.empty(); }, 20'000), "the lowest all-open seat announced");
    // d (seat 4) is not the lowest all-open seat: its own announcement and confirmation are refused.
    auto forged = legit;
    forged[1 + 8] = 4;
    const auto decision = require(net::decode_mesh_proposal(forged));
    for (net::PeerIndex to : {0U, 1U, 2U, 3U}) rig.network.deliver(4, to, forged);
    net::MeshLossConfirmation confirmation{decision, decision.active, decision.survivors, {}};
    const auto confirm = require(net::encode_mesh_confirmation(confirmation));
    for (net::PeerIndex to : {0U, 1U, 2U, 3U}) rig.network.deliver(4, to, confirm);
    // A pledge from a seat that has no accepted proposal, and a frame for a different incident.
    auto later = legit;
    for (unsigned i = 0; i < 8; ++i) later[1 + i] = i == 0 ? 9 : 0;
    rig.network.deliver(3, 2, later);
    rig.run(30'000);
    expect(pledges_to_forger == 0, "a forged announcement from a seat that is not the lowest all-open seat is refused");
    for (const net::PeerIndex seat : {0U, 2U, 3U, 4U})
        expect(rig.results[seat].size() == 1 && rig.results[seat].front().kind == Kind::departure
            && rig.results[seat].front().survivors == seats_of({0, 2, 3, 4}), "forgeries change nothing: the legitimate decision settles");
    for (net::PeerIndex seat = 0; seat < 5; ++seat) expect(rig.errors[seat].empty(), "forged controls are ignored, not fatal: " + rig.errors[seat]);
}

void second_loss_fails_closed() {
    Rig rig(4, options(), false);
    rig.network.cut(0, 1); rig.network.cut(0, 2); rig.network.cut(1, 2);
    expect(rig.until([&] { return rig.count(Kind::departure) == 2; }, 30'000), "survivors got their departure results");
    expect(rig.incidents[0]->removal_confirmed(1) && rig.incidents[0]->removal_confirmed(2) && !rig.incidents[0]->removal_confirmed(3),
        "only the confirmed removals permit a pair-loss departure");
    rig.network.cut(0, 3);
    rig.run(5'000);
    expect(rig.results[0].size() == 2 && rig.results[0].back().kind == Kind::leave && rig.results[0].back().code == net::mesh_errors::overlap
        && rig.results[3].size() == 2 && rig.results[3].back().kind == Kind::leave && rig.results[3].back().code == net::mesh_errors::overlap,
        "a loss between survivors before the departures settle fails closed for everyone");
}

// Independent model of the selection rule: the lowest all-open seat decides; repeatedly drop the seat with the most lost
// pairs among those remaining (ties to the higher index) until the survivors form a clique.
net::MeshSeats model_survivors(unsigned count, const std::vector<std::pair<unsigned, unsigned>>& cuts) {
    std::array<net::MeshSeats, net::max_match_seats> lost{};
    for (const auto& [a, b] : cuts) { lost[a] = static_cast<net::MeshSeats>(lost[a] | (1U << b)); lost[b] = static_cast<net::MeshSeats>(lost[b] | (1U << a)); }
    auto survivors = static_cast<net::MeshSeats>((1U << count) - 1U);
    for (;;) {
        int most{};
        unsigned victim{};
        for (unsigned seat = 0; seat < count; ++seat) {
            if (!(survivors & (1U << seat))) continue;
            const int value = std::popcount(static_cast<net::MeshSeats>(lost[seat] & survivors));
            if (value > 0 && value >= most) { most = value; victim = seat; }
        }
        if (most == 0) return survivors;
        survivors &= static_cast<net::MeshSeats>(~(1U << victim));
    }
}

void check_loss_set(unsigned count, const std::vector<std::pair<unsigned, unsigned>>& cuts, std::string_view label) {
    Rig rig(count, options(std::chrono::milliseconds(0)));
    for (const auto& [a, b] : cuts) rig.network.cut(a, b);
    rig.run(9'000, 250);
    const auto expected = model_survivors(count, cuts);
    for (unsigned seat = 0; seat < count; ++seat) {
        const auto& results = rig.results[seat];
        const bool survives = (expected & (1U << seat)) != 0;
        if (results.size() != 1 || (survives && (results.front().kind != Kind::departure || results.front().survivors != expected))
            || (!survives && (results.front().kind != Kind::leave || results.front().code != net::mesh_errors::left))) {
            expect(false, std::string(label) + ": seat " + std::to_string(seat) + " disagrees with the selection rule");
            return;
        }
    }
}

void all_loss_sets_up_to_three_pairs_at_nine_seats() {
    std::vector<std::pair<unsigned, unsigned>> pairs;
    for (unsigned a = 0; a < 9; ++a) for (unsigned b = a + 1; b < 9; ++b) pairs.emplace_back(a, b);
    std::size_t scenarios{};
    const auto before = failures;
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        check_loss_set(9, {pairs[i]}, "one pair"); ++scenarios;
        for (std::size_t j = i + 1; j < pairs.size(); ++j) {
            check_loss_set(9, {pairs[i], pairs[j]}, "two pairs"); ++scenarios;
            for (std::size_t k = j + 1; k < pairs.size(); ++k) {
                check_loss_set(9, {pairs[i], pairs[j], pairs[k]}, "three pairs"); ++scenarios;
                if (failures - before > 5) return; // one report is enough
            }
        }
    }
    expect(scenarios == 36 + 630 + 7140, "every loss set up to three pairs was exercised");
}

void restoration_before_removal() {
    auto settings = options();
    // While the pair is cut the relay path is still being tried: neither end proves failure, so nobody can be removed.
    settings.relay_failed = [&](net::PeerIndex) { return false; };
    Rig rig(3, settings);
    rig.network.cut(0, 1);
    rig.run(3'000);
    expect(rig.count(Kind::departure) == 0 && rig.count(Kind::leave) == 0, "no removal while the repair is still being tried");
    rig.network.heal(0, 1);
    expect(rig.until([&] { return rig.count(Kind::restored) == 3; }, 30'000), "a repaired mesh is restored by the same agreement");
    for (net::PeerIndex seat = 0; seat < 3; ++seat)
        expect(rig.incidents[seat]->incident() == 2 && rig.incidents[seat]->state() == net::MeshLossState::settled && !rig.incidents[seat]->running(),
            "a restoration completes the incident and advances the agreed ID");
    // The next loss is a new incident with the next ID.
    rig.network.cut(1, 2);
    rig.run(1'500);
    expect(rig.incidents[0]->running() && rig.incidents[0]->incident() == 2, "a later loss starts a fresh incident with the next ID");
}

void incident_clock_follows_the_earliest_start() {
    PairNetwork network(3);
    PairTransport transport(network, 2);
    auto single = options();
    single.rounds = 1;
    net::MeshIncident incident(transport, seats_of({0, 1, 2}), single);
    net::MeshLinkReport report;
    report.incident = 1; report.revision = 1; report.open = seats_of({2}); report.relay_failed = seats_of({1});
    const auto frame = require(net::encode_mesh_report(report, 6'000, seats_of({0, 1, 2})));
    require(incident.receive({0, frame}, Time(10'000)));
    // Started six seconds before this seat heard of it: the policy's 12 s deadline and 500 ms tolerance end at 16.5 s.
    std::optional<net::MeshIncidentResult> result;
    for (std::int64_t ms = 10'000; ms <= 23'000 && !result; ms += 50) {
        network.round = static_cast<std::uint64_t>(ms);
        require(incident.service(Time(ms)));
        result = incident.take_result();
        if (result) expect(ms >= 16'450 && ms <= 16'700, "the common incident clock starts at the earliest start heard: " + std::to_string(ms));
    }
    expect(result && result->kind == Kind::leave && result->code == net::mesh_errors::no_majority, "an incident nobody can decide ends in the typed leave");
}

void flapping_pair_is_held_lost() {
    for (const bool hold : {true, false}) {
        auto settings = options();
        settings.flap_limit = hold ? 3 : 0;
        Rig rig(3, settings);
        for (unsigned flap = 0; flap < 3; ++flap) {
            rig.network.cut(0, 1); rig.run(400);
            rig.network.heal(0, 1); rig.run(400);
        }
        expect(rig.incidents[0]->flapping() == (hold ? seats_of({1}) : 0) && rig.incidents[1]->flapping() == (hold ? seats_of({0}) : 0),
            "three losses within the window mark the pair at both ends");
        rig.run(40'000);
        if (hold) {
            expect(rig.count(Kind::departure) == 2 && rig.count(Kind::leave) == 1 && rig.count(Kind::restored) == 0
                && rig.results[0].front().survivors == seats_of({0, 2}), "a flapping pair is held lost: the higher seat leaves, no oscillation");
        } else {
            expect(rig.count(Kind::restored) == 3 && rig.count(Kind::departure) == 0, "without the hold-down the same pattern restores");
        }
    }
}

void decider_lost_mid_incident() {
    Rig rig(4);
    bool isolated{};
    unsigned pledges{};
    rig.network.on_send = [&](net::PeerIndex, net::PeerIndex to, std::span<const std::uint8_t> frame) {
        // The decider dies as the last of the three pledges is sent: all of them accepted its proposal, none gets a confirmation.
        if (!isolated && frame.front() == net::mesh_pledge_kind && to == 3 && ++pledges == 3) { isolated = true; rig.network.isolate(3); }
    };
    rig.network.cut(0, 1); rig.network.cut(0, 2); rig.network.cut(1, 2);
    rig.run(60'000);
    expect(isolated, "the decider was reached and then lost");
    expect(rig.count(Kind::departure) == 0 && rig.count(Kind::restored) == 0 && rig.count(Kind::leave) == 4,
        "a decider lost mid-incident ends the incident for everyone: nobody continues on a private survivor set");
    for (unsigned seat = 0; seat < 3; ++seat)
        expect(rig.results[seat].size() == 1 && rig.results[seat].front().code == net::mesh_errors::no_decision,
            "a pledged seat, victim or survivor, ends with 1781 and never with 'removed': seat " + std::to_string(seat));
    expect(rig.results[3].size() == 1, "the isolated decider ends too");
}

void half_open_pair_fails_closed() {
    // Seat a sees its pair to b closed and reports it failed; b still reads the pair open and its sends succeed but never
    // arrive. A remote claim never turns b's open link into a failed one (no mirror), so the pair is not lost at both ends:
    // nobody is removed on a's word alone.
    auto single = options();
    single.rounds = 1;
    Rig rig(3, single);
    rig.network.half_open(0, 1);
    rig.run(60'000);
    expect(rig.count(Kind::departure) == 0 && rig.count(Kind::restored) == 0, "a half-open pair removes nobody");
    expect(rig.count(Kind::leave) == 3, "it fails closed at the agreed deadline for everyone");
    for (const auto& seat : rig.results)
        expect(seat.size() == 1 && seat.front().code == net::mesh_errors::no_majority, "with the typed 'nobody could decide' reason");
}

void failing_sends_on_an_open_link_are_a_pair_failure() {
    // Seat b reads the pair to a open but every send over it fails: that is b's own evidence that the pair is lost. It is not a
    // fatal error, it does not stop b's reports to the others and both ends then agree the pair is lost.
    Rig rig(3);
    rig.network.cut(0, 1, 0, 100'000'000);
    rig.run(60'000);
    expect(rig.count(Kind::departure) == 2 && rig.count(Kind::leave) == 1, "the pair is lost at both ends: one seat leaves, two agree its departure");
    for (const auto& error : rig.errors) expect(error.empty(), "no seat reported an error: " + error);
    std::size_t removed{};
    for (net::PeerIndex seat = 0; seat < 3; ++seat)
        for (const auto& result : rig.results[seat])
            if (result.kind == Kind::leave) { ++removed; expect(result.code == net::mesh_errors::left, "the removed seat leaves with 1778: " + result.code); }
    expect(removed == 1, "exactly one seat was removed");
}

void staggered_restart_still_converges() {
    // Seat 3 leaves by an ordinary departure while the lost pair 0-1 is being agreed. The seats learn of it at different moments
    // (2 first, then 0, then 1): each restarts its policy over {0, 1, 2}, keeps counting its report revision and the seats still
    // agree one removal instead of giving up.
    auto dead = std::make_shared<bool>(false);
    auto settings = options(std::chrono::seconds(20));
    settings.relay_failed = [dead](net::PeerIndex) { return *dead; };
    Rig rig(4, settings);
    rig.network.cut(0, 1);
    rig.run(3'000);
    *dead = true; // the pair's rows move from "closed" to "relay failed": revision 2
    rig.run(1'000);
    rig.stopped[3] = true;
    rig.incidents[2]->set_active(seats_of({0, 1, 2}));
    rig.run(700);
    rig.incidents[0]->set_active(seats_of({0, 1, 2}));
    rig.run(700);
    rig.incidents[1]->set_active(seats_of({0, 1, 2}));
    rig.run(30'000);
    for (net::PeerIndex seat = 0; seat < 3; ++seat)
        for (const auto& result : rig.results[seat])
            expect(result.code != net::mesh_errors::no_majority && result.code != net::mesh_errors::no_decision,
                "no seat gives up after a staggered restart: " + result.code);
    expect(rig.count(Kind::leave) == 1 && rig.count(Kind::departure) == 2, "one of the lost pair is removed and the others agree it");
}

void sets_that_differ_neither_begin_nor_feed() {
    // Seat 2 already excluded seat 3 (an ordinary departure); seat 1 has not. Seat 1's report over four seats must neither start
    // an incident at seat 2 nor reach its policy; the same report over three seats must.
    PairNetwork network(4);
    PairTransport transport(network, 2);
    net::MeshIncident incident(transport, seats_of({0, 1, 2}), options());
    net::MeshLinkReport report;
    report.incident = 1; report.revision = 1; report.open = seats_of({0, 2}); report.relay_failed = seats_of({3});
    require(incident.receive({1, require(net::encode_mesh_report(report, 0, seats_of({0, 1, 2, 3})))}, Time(1'000)));
    expect(!incident.running(), "a report over a different active set does not begin an incident");
    report.relay_failed = 0;
    require(incident.receive({1, require(net::encode_mesh_report(report, 0, seats_of({0, 1, 2})))}, Time(1'000)));
    expect(incident.running(), "a report over the same active set begins it");
}

void a_running_seat_feeds_only_matching_sets() {
    // Seat 0 (the lowest all-open seat, so the decider) runs an incident over {0, 1, 2}. A report from seat 2 over a different
    // active set must not reach its policy: without it the decider has no complete picture and proposes nothing in the window;
    // the same report over the seat's own set completes the picture at once.
    const auto proposals_after_feeding = [&](net::MeshSeats seat2_set) {
        Rig rig(3);
        net::MeshIncident& incident = *rig.incidents[0];
        net::MeshLinkReport first; first.incident = 1; first.revision = 1; first.open = seats_of({0, 2});
        net::MeshLinkReport second; second.incident = 1; second.revision = 1; second.open = seats_of({0, 1});
        require(incident.receive({1, require(net::encode_mesh_report(first, 0, seats_of({0, 1, 2})))}, Time(1'000)));
        expect(incident.running(), "a matching report started the incident");
        require(incident.receive({2, require(net::encode_mesh_report(second, 0, seat2_set))}, Time(1'000)));
        for (std::int64_t ms = 1'000; ms <= 6'000; ms += 100) {
            rig.network.round = static_cast<std::uint64_t>(ms);
            require(incident.service(Time(ms)));
            if (incident.take_result()) return std::uint64_t{1'000'000};
        }
        return sent_by(rig, 0, net::mesh_proposal_kind);
    };
    expect(proposals_after_feeding(seats_of({0, 1, 2})) > 0, "a report over the seat's own set completes the picture: the decider proposes");
    expect(proposals_after_feeding(seats_of({0, 1, 2, 3})) == 0, "a report over another set does not reach a running policy");
}

void malformed_and_unrelated_controls() {
    PairNetwork network(3);
    PairTransport transport(network, 1);
    net::MeshIncident incident(transport, seats_of({0, 1, 2}), options());
    auto frame = require(net::encode_mesh_report(sample_report(), 0, seats_of({0, 1, 2, 3, 4, 5, 6, 7, 8})));
    auto truncated = frame; truncated.pop_back();
    const auto refused = incident.receive({0, truncated}, Time(0));
    expect(!refused && refused.error().code == net::mesh_errors::malformed, "a truncated link report is a typed malformed-control refusal");
    expect(!incident.receive({0, {90, 1, 2}}, Time(0)), "an unknown control kind is refused");
    expect(static_cast<bool>(incident.receive({7, frame}, Time(0))), "a report from a seat outside the roster is ignored");
    expect(incident.receive({0, frame}, Time(0)) && !incident.running(), "a report for a later incident does not start this one");
    auto proposal = require(net::encode_mesh_proposal(sample_decision()));
    expect(incident.receive({0, proposal}, Time(0)) && !incident.running(), "a proposal for another incident or roster is ignored");
    expect(incident.owns_closed_link(0) && incident.owns_closed_link(2) && !incident.left(), "three active seats leave closed links to the incident");
    incident.set_active(seats_of({0, 1}));
    expect(!incident.owns_closed_link(0), "with two seats left the ordinary departure scan owns closed links");
}

void steady_reports_feed_the_host() {
    for (const unsigned liar : {0U, 1U, 2U}) { // 0: none, 1: claims a huge RTT everywhere, 2: claims none
        std::array<std::array<std::uint32_t, 4>, 4> rtt{};
        const std::uint32_t table[4][4] = {{0, 40, 80, 60}, {40, 0, 100, 120}, {80, 100, 0, 90}, {60, 120, 90, 0}};
        for (unsigned a = 0; a < 4; ++a) for (unsigned b = 0; b < 4; ++b) rtt[a][b] = table[a][b];
        auto settings = options();
        settings.rtt_ms = {};
        Rig rig(4, settings);
        // Per-seat measurement functions: seat 2 is the liar.
        std::vector<std::unique_ptr<net::MeshIncident>> replacement;
        const auto all = seats_of({0, 1, 2, 3});
        for (net::PeerIndex seat = 0; seat < 4; ++seat) {
            auto own = settings;
            own.rtt_ms = [&rtt, seat, liar](net::PeerIndex remote) -> std::optional<std::uint32_t> {
                if (seat == 2 && liar == 1) return 5000;
                if (seat == 2 && liar == 2) return 1;
                return rtt[seat][remote];
            };
            rig.incidents[seat] = std::make_unique<net::MeshIncident>(*rig.transports[seat], all, own);
        }
        rig.run(3'000);
        const auto reports = rig.incidents[0]->rtt_reports(Time(static_cast<std::int64_t>(rig.now)));
        const auto measured = net::mesh_rtt_ms(all, reports);
        // The host's own pairs by its own measurement; every other pair is the smaller of its two ends' reports.
        std::uint32_t expected{};
        for (unsigned a = 0; a < 4; ++a) for (unsigned b = a + 1; b < 4; ++b) {
            const auto ra = (a == 2 && liar == 1) ? 5000U : (a == 2 && liar == 2) ? 1U : rtt[a][b];
            const auto rb = (b == 2 && liar == 1) ? 5000U : (b == 2 && liar == 2) ? 1U : rtt[b][a];
            expected = std::max(expected, a == 0 ? rtt[0][b] : std::min(ra, rb));
        }
        expect(measured && *measured == expected, "per-pair minimum at the host, liar mode " + std::to_string(liar) + ": "
            + (measured ? std::to_string(*measured) : std::string("unknown")) + " vs " + std::to_string(expected));
        if (liar == 1) expect(measured && *measured == 120, "one seat inflating its numbers cannot push everyone's delay up");
    }
    // Pairs without a measurement read as the sentinel the session defers on, never as zero.
    Rig rig(3, options());
    rig.run(2'500);
    const auto all = seats_of({0, 1, 2});
    const auto fresh = net::mesh_rtt_ms(all, rig.incidents[0]->rtt_reports(Time(static_cast<std::int64_t>(rig.now))));
    expect(fresh && *fresh >= net::mesh_rtt_unmeasured, "unmeasured pairs read as the unmeasured sentinel (no link statistics in the fake)");
    // A seat that stops reporting makes the host defer (unknown), not assume its last numbers forever.
    rig.stopped[2] = true;
    rig.run(11'000);
    expect(!net::mesh_rtt_ms(all, rig.incidents[0]->rtt_reports(Time(static_cast<std::int64_t>(rig.now)))), "a silent seat's stale report no longer counts");
}

// A seeded schedule of delays and duplicates on the control frames only; streams stay ordered, as TCP and GNS reliable
// streams are. Whatever the schedule, the continuing seats hold one identical survivor set and everyone else leaves.
void randomized_schedules(unsigned rounds) {
    for (std::uint32_t seed = 1; seed <= 150; ++seed) {
        std::mt19937 random(seed);
        const unsigned count = 4 + random() % 3;
        std::vector<std::pair<unsigned, unsigned>> cuts;
        const unsigned wanted = 1 + random() % 4;
        while (cuts.size() < wanted) {
            const unsigned a = random() % count, b = random() % count;
            if (a == b) continue;
            const std::pair<unsigned, unsigned> pair{std::min(a, b), std::max(a, b)};
            if (std::find(cuts.begin(), cuts.end(), pair) == cuts.end()) cuts.push_back(pair);
        }
        auto settings = options(std::chrono::milliseconds(random() % 3000));
        settings.rounds = rounds;
        Rig rig(count, settings);
        rig.network.fault = [&](net::PeerIndex, net::PeerIndex, std::span<const std::uint8_t> frame) {
            eawr::testing::FakeDelivery action;
            if (frame.front() >= net::mesh_report_kind && frame.front() <= net::mesh_confirm_kind) {
                action.ordered_delay = random() % 700;
                action.duplicate = random() % 5 == 0;
                action.duplicate_delay = random() % 300;
            }
            return action;
        };
        for (const auto& [a, b] : cuts) rig.network.cut(a, b);
        rig.run(120'000, 100);
        std::optional<net::MeshSeats> agreed;
        bool consistent = true;
        for (unsigned seat = 0; seat < count; ++seat) {
            if (rig.results[seat].size() > 1) consistent = false;
            if (rig.results[seat].empty()) { consistent = false; continue; }
            const auto& result = rig.results[seat].front();
            if (result.kind == Kind::departure) {
                if (agreed && *agreed != result.survivors) consistent = false;
                agreed = result.survivors;
                if (!(result.survivors & (1U << seat))) consistent = false;
                for (const auto& [a, b] : cuts)
                    if ((result.survivors & (1U << a)) && (result.survivors & (1U << b))) consistent = false; // survivors are a clique
            } else if (result.kind != Kind::leave) consistent = false;
        }
        if (agreed) for (unsigned seat = 0; seat < count; ++seat)
            if (!(*agreed & (1U << seat)) && (rig.results[seat].empty() || rig.results[seat].front().kind != Kind::leave)) consistent = false;
        for (unsigned seat = 0; seat < count; ++seat) if (!rig.errors[seat].empty()) consistent = false;
        if (!consistent) { expect(false, "randomized schedule " + std::to_string(seed) + " rounds " + std::to_string(rounds) + " broke agreement"); return; }
    }
}

// Delay final relay evidence so no seat can propose a departure. Healing in window two or three must restore every seat
// on the same incident, even with delayed and duplicated control frames across the rollover boundaries.
void rolled_windows_agree() {
    for (const std::uint64_t heal_at : {55'000ULL, 85'000ULL}) {
        auto settings = options(std::chrono::seconds(30));
        settings.rounds = 3;
        settings.relay_failed = [](net::PeerIndex) { return false; };
        Rig rig(9, settings);
        std::mt19937 random(static_cast<std::uint32_t>(heal_at));
        rig.network.fault = [&](net::PeerIndex, net::PeerIndex, std::span<const std::uint8_t>) {
            eawr::testing::FakeDelivery action;
            action.ordered_delay = random() % 700;
            action.duplicate = random() % 5 == 0;
            action.duplicate_delay = random() % 300;
            return action;
        };
        rig.network.cut(2, 7);
        rig.run(heal_at);
        for (const auto& seat : rig.results) expect(seat.empty(), "no decision before the later window heals");
        rig.network.heal(2, 7);
        rig.run(30'000);
        for (const auto& seat : rig.results) {
            expect(seat.size() == 1, "every peer decides after two or three windows");
            if (seat.size() != 1) continue;
            expect(seat.front().incident == 1 && seat.front().kind == Kind::restored && seat.front().survivors == seats_of({0, 1, 2, 3, 4, 5, 6, 7, 8}),
                "every peer restores the same incident and survivor set after rollover");
        }
    }
}
} // namespace

int main() {
    try {
        wire_roundtrip_and_refusals();
        partitioned_reports();
        no_decider();
        waits_while_the_room_holds_the_seat();
        return_after_a_window_expired();
        room_release_removes_the_seat();
        restoration_the_returner_never_agreed();
        removed_while_cut_off_learns_when_the_pairs_return();
        another_survivor_delivers_the_notice();
        one_seat_alone_removes_nobody();
        invented_confirmations_remove_nobody();
        left_out_pledges_remove_nobody();
        a_withheld_confirmation_is_passed_on();
        different_reports_remove_nobody();
        an_invented_start_ends_nobody();
        a_left_out_report_removes_nobody();
        incident_numbers_advance_one_at_a_time();
        a_returner_can_catch_up_one_incident();
        a_seat_misses_two_incidents();
        recovered_incident_skips_zero();
        an_invented_number_undoes_no_removal();
        a_vanished_seat_is_still_left_out();
        a_second_confirmation_changes_nothing();
        honest_removals_with_seals();
        dropped_seat_is_given_up_after_the_repair_time();
        chosen_seat_is_removed_at_once();
        host_decides_a_pair();
        host_removes_a_seat();
        returner_waits_out_a_failed_reattachment();
        returner_misses_the_restoration_confirmation();
        two_all_open_seats();
        forged_controls();
        second_loss_fails_closed();
        all_loss_sets_up_to_three_pairs_at_nine_seats();
        restoration_before_removal();
        incident_clock_follows_the_earliest_start();
        flapping_pair_is_held_lost();
        decider_lost_mid_incident();
        half_open_pair_fails_closed();
        failing_sends_on_an_open_link_are_a_pair_failure();
        staggered_restart_still_converges();
        sets_that_differ_neither_begin_nor_feed();
        a_running_seat_feeds_only_matching_sets();
        malformed_and_unrelated_controls();
        steady_reports_feed_the_host();
        randomized_schedules(1);
        randomized_schedules(3);
        rolled_windows_agree();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    if (failures != 0) return 1;
    std::cout << "mesh incident contracts passed\n";
    return 0;
}
