// Relay cascades at nine seats (#4021, N9-H): a pair goes silent, the 15 s watchdog closes it, the redial takes a few seconds,
// and while that repair runs more pairs of the same seat go silent. Every seat runs its own MeshIncident over a PairNetwork
// and a model of the transport's repair bookkeeping (who may call a closed pair "relay failed" and when), so a seat only
// ever learns about pairs of its own and through the reports its open pairs deliver.

#include "../support/check.hpp"
#include "mesh_seal_support.hpp"
#include "pair_network.hpp"
#include "eawr/net/mesh_incident.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <map>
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
using Time = std::chrono::milliseconds;
using Kind = net::MeshIncidentResult::Kind;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
bool explore{};
void expect(bool value, const std::string& message) {
    if (!value) local_checker.check_before_print(value, message, std::cerr, "FAIL: ");
}

// What the transport answers MeshIncidentOptions::relay_failed with. The higher seat of a pair dials, so its pair is only
// failed once the current repair stretch's deadline (30 s after its first loss) has passed; the lower seat accepts and
// reports a closed pair failed at once (GnsTransport::fail_pair).
struct SeatModel {
    std::uint64_t armed_incident{};
    std::optional<std::uint64_t> deadline;
};

struct Event {
    std::uint64_t at{};
    enum class Do { silent, cut, heal } what{};
    net::PeerIndex a{}, b{};
};

struct Cascade {
    explicit Cascade(unsigned seats, std::chrono::milliseconds grace = std::chrono::seconds(30))
        : count(seats), network(seats), models(seats), results(seats), stopped(seats), left_at(seats), errors(seats) {
        const auto all = static_cast<net::MeshSeats>((1U << seats) - 1U);
        for (net::PeerIndex seat = 0; seat < seats; ++seat) {
            transports.push_back(std::make_unique<PairTransport>(network, seat));
            net::MeshIncidentOptions options;
            options.repair_grace = grace;
            options.relay_failed = [this, seat](net::PeerIndex remote) { return pair_failed(seat, remote); };
            options.seal = eawr::testing::seal_of(seat);
            incidents.push_back(std::make_unique<net::MeshIncident>(*transports.back(), all, options));
        }
    }
    bool pair_failed(net::PeerIndex seat, net::PeerIndex remote) const {
        if (!network.is_cut(seat, remote)) return false;
        if (seat < remote) return true;
        return models[seat].deadline && now >= *models[seat].deadline;
    }
    void schedule(std::uint64_t at, Event::Do what, net::PeerIndex a, net::PeerIndex b) { events.push_back({at, what, a, b}); }
    // The relay goes silent at `at`; the watchdog closes the pair 15 s later and the redial opens it again `repair` later.
    void silent_pair(std::uint64_t at, net::PeerIndex a, net::PeerIndex b, std::uint64_t repair, std::uint64_t watchdog = 15'000) {
        schedule(at, Event::Do::silent, a, b);
        schedule(at + watchdog, Event::Do::cut, a, b);
        schedule(at + watchdog + repair, Event::Do::heal, a, b);
    }
    void apply_events() {
        for (const auto& event : events) {
            if (event.at > now || event.at + 100 <= now || stopped[event.a] || stopped[event.b]) continue;
            switch (event.what) {
            case Event::Do::silent: network.go_silent(event.a, event.b); break;
            case Event::Do::cut: network.cut(event.a, event.b); break;
            case Event::Do::heal: network.heal(event.a, event.b); break;
            }
        }
    }
    void step(std::uint64_t dt) {
        now += dt;
        network.round = now;
        apply_events();
        for (net::PeerIndex seat = 0; seat < count; ++seat) {
            if (stopped[seat] || (paused_seat == seat && now < resume_at)) continue;
            auto& model = models[seat];
            // The viewer arms the repair epoch only while the incident runs; the deadline starts at the epoch's first loss.
            if (incidents[seat]->running() && model.armed_incident != incidents[seat]->incident()) {
                model.armed_incident = incidents[seat]->incident(); model.deadline.reset();
            }
            bool needed = false;
            for (net::PeerIndex remote = 0; remote < count; ++remote)
                if (remote != seat && network.is_cut(seat, remote)) needed = true;
            if (!needed) model.deadline.reset();
            else if (!model.deadline) model.deadline = now + 30'000;
            while (auto frame = transports[seat]->poll()) {
                if (frame->frame.empty() || frame->frame.front() < net::mesh_report_kind || frame->frame.front() > net::mesh_confirm_kind) continue;
                if (auto received = incidents[seat]->receive(*frame, Time(static_cast<std::int64_t>(now))); !received) errors[seat] = received.error().code;
            }
            if (auto serviced = incidents[seat]->service(Time(static_cast<std::int64_t>(now))); !serviced) errors[seat] = serviced.error().code;
            while (auto result = incidents[seat]->take_result()) {
                results[seat].push_back(*result);
                if (explore) std::cout << "  t=" << now / 1000.0 << " s seat " << seat << ": "
                    << (result->kind == Kind::restored ? "restored" : result->kind == Kind::departure ? "departure" : "leave " + result->code)
                    << " incident " << result->incident << '\n';
                if (result->kind == Kind::leave) { stopped[seat] = true; left_at[seat] = now; network.isolate(seat); }
                else if (result->kind == Kind::departure) incidents[seat]->settled();
            }
        }
    }
    void run(std::uint64_t ms) {
        const auto end = now + ms;
        while (now < end) {
            step(100);
            if (trace && now % 1000 == 0) {
                std::cout << "t=" << now / 1000 << " ";
                for (net::PeerIndex seat = 0; seat < count; ++seat) {
                    const auto state = incidents[seat]->state();
                    std::cout << (stopped[seat] ? 'X' : incidents[seat]->running() ? "rdgRSsL"[static_cast<int>(state)] : '.');
                }
                std::cout << " id=" << incidents[0]->incident() << std::endl;
            }
        }
    }
    [[nodiscard]] unsigned leavers(std::string_view code = {}) const {
        unsigned total{};
        for (const auto& seat : results)
            for (const auto& result : seat) if (result.kind == Kind::leave && (code.empty() || result.code == code)) ++total;
        return total;
    }
    [[nodiscard]] unsigned restorations() const {
        unsigned total{};
        for (const auto& seat : results) for (const auto& result : seat) if (result.kind == Kind::restored) ++total;
        return total;
    }
    unsigned count{};
    std::optional<net::PeerIndex> paused_seat;
    std::uint64_t resume_at{};
    bool trace{};
    PairNetwork network;
    std::uint64_t now{};
    std::vector<Event> events;
    std::vector<SeatModel> models;
    std::vector<std::unique_ptr<PairTransport>> transports;
    std::vector<std::unique_ptr<net::MeshIncident>> incidents;
    std::vector<std::vector<net::MeshIncidentResult>> results;
    std::vector<bool> stopped;
    std::vector<std::uint64_t> left_at;
    std::vector<std::string> errors;
};

void expect_agreement(const Cascade& rig, const std::string& context) {
    std::map<std::uint64_t, net::MeshIncidentResult> agreed;
    for (const auto& seat : rig.results) for (const auto& result : seat) {
        if (result.kind == Kind::leave) continue;
        const auto [found, inserted] = agreed.emplace(result.incident, result);
        if (!inserted) {
            expect(found->second.kind == result.kind, context + ": no incident mixes restoration and departure");
            expect(found->second.survivors == result.survivors, context + ": every peer agrees on survivors");
        }
    }
}

// Guard whole-participant silence: this passes on main, rather than reproducing the native relay cascade. No sends,
// receives or incident timers run at the suspended participant.
void silent_seat(bool returns) {
    Cascade rig(9);
    constexpr net::PeerIndex silent = 4;
    rig.run(1'000);
    rig.paused_seat = silent;
    rig.resume_at = returns ? rig.now + 20'000 : 1'000'000;
    for (net::PeerIndex peer = 0; peer < 9; ++peer) {
        if (peer == silent) continue;
        rig.silent_pair(rig.now + 100, silent, peer, returns ? 6'000 : 1'000'000);
    }
    rig.run(180'000);
    const auto context = returns ? "twenty-second whole-seat silence" : "permanent whole-seat silence";
    expect_agreement(rig, context);
    expect(rig.leavers("EAWR-NET-1780") == 0 && rig.leavers("EAWR-NET-1781") == 0,
        std::string(context) + ": untouched seats never fail agreement");
    for (net::PeerIndex seat = 0; seat < 9; ++seat) {
        if (seat == silent && !returns) continue;
        expect(!rig.stopped[seat] || (seat == silent && rig.leavers("EAWR-NET-1778") == 1),
            std::string(context) + ": only the silent seat may leave with the named removal code");
        expect(rig.errors[seat].empty(), std::string(context) + ": no protocol error");
        if (!rig.stopped[seat]) {
            expect(!rig.incidents[seat]->running(), std::string(context) + ": every continuing seat completes the incident");
            expect(rig.incidents[seat]->incident() == rig.incidents[0]->incident(),
                std::string(context) + ": every continuing seat advances to the same incident id");
        }
        if (seat == silent) continue;
        if (!returns) {
            bool removed = false;
            for (const auto& result : rig.results[seat])
                if (result.kind == Kind::departure && result.removed == net::mesh_seat(silent)) removed = true;
            expect(removed, std::string(context) + ": every survivor names seat four as the sole leaver");
        }
    }
    if (returns && !rig.stopped[silent]) expect(rig.restorations() >= 9, "The returned seat and all eight neighbours agree restoration");
    net::MeshSeats continuing{};
    for (net::PeerIndex seat = 0; seat < 9; ++seat)
        if (!rig.stopped[seat] && (returns || seat != silent)) continuing |= net::mesh_seat(seat);
    for (net::PeerIndex from = 0; from < 9; ++from) {
        if (!(continuing & net::mesh_seat(from))) continue;
        for (net::PeerIndex to = 0; to < 9; ++to)
            if (from != to && (continuing & net::mesh_seat(to)))
                expect(static_cast<bool>(rig.transports[from]->send(to, std::array<std::uint8_t, 2>{127, static_cast<std::uint8_t>(from)})),
                    std::string(context) + ": every continuing pair can send after recovery");
    }
    ++rig.network.round;
    for (net::PeerIndex seat = 0; seat < 9; ++seat) {
        if (!(continuing & net::mesh_seat(seat))) continue;
        net::MeshSeats received{};
        while (const auto frame = rig.transports[seat]->poll())
            if (frame->frame.size() == 2 && frame->frame.front() == 127 && frame->frame.back() == frame->from)
                received |= net::mesh_seat(frame->from);
        expect(received == (continuing & ~net::mesh_seat(seat)), std::string(context) + ": every continuing pair delivers after recovery");
    }
    std::cout << context << ": leavers=" << rig.leavers() << " 1780=" << rig.leavers("EAWR-NET-1780")
        << " restorations=" << rig.restorations() << '\n';
}

// N9-B t8130..8142: a repaired incident is followed immediately by more losses. One seat has pledged but misses the
// confirmation on its replaced stream; its neighbours already run the next incident. It must still learn the old result.
void consecutive_incidents_with_a_late_confirmation() {
    Cascade rig(9);
    std::optional<std::uint64_t> confirmed_at;
    rig.network.fault = [&](net::PeerIndex, net::PeerIndex to, std::span<const std::uint8_t> frame) {
        eawr::testing::FakeDelivery delivery;
        if (frame.front() == net::mesh_confirm_kind) {
            const auto decoded = net::decode_mesh_confirmation(frame);
            if (decoded && decoded.value().confirmation.proposal.incident == 1) {
                if (!confirmed_at) {
                    confirmed_at = rig.now;
                    rig.schedule(rig.now + 100, Event::Do::cut, 4, 8);
                    rig.schedule(rig.now + 4'000, Event::Do::heal, 4, 8);
                    rig.schedule(rig.now + 6'000, Event::Do::cut, 0, 2);
                    rig.schedule(rig.now + 9'000, Event::Do::heal, 0, 2);
                    rig.schedule(rig.now + 10'000, Event::Do::cut, 3, 8);
                    rig.schedule(rig.now + 13'000, Event::Do::heal, 3, 8);
                }
                delivery.drop = to == 3 && rig.now < *confirmed_at + 5'000;
            }
        }
        return delivery;
    };
    rig.schedule(100, Event::Do::cut, 3, 7);
    rig.schedule(2'000, Event::Do::heal, 3, 7);
    rig.run(180'000);
    expect(confirmed_at.has_value(), "the first repaired incident was confirmed");
    expect(rig.leavers() == 0, "consecutive incidents retain the late confirmation: " + std::to_string(rig.leavers()) + " seats left");
    expect_agreement(rig, "N9-B consecutive incidents");
    for (net::PeerIndex seat = 0; seat < 9; ++seat) {
        expect(rig.incidents[seat]->incident() >= 3 && !rig.incidents[seat]->running(),
            "every seat completes the consecutive incidents: seat=" + std::to_string(seat)
            + " incident=" + std::to_string(rig.incidents[seat]->incident()));
        expect(rig.incidents[seat]->incident() == rig.incidents[0]->incident(), "every seat finishes on the same incident id");
        expect(rig.errors[seat].empty(), "no protocol error: " + rig.errors[seat]);
    }
}

// Keep an incident running beyond the first grace, then heal and lose a different pair before a new epoch is armed.
// The higher seat must have a full new grace even though its incident id has not changed.
void healed_stretch_resets_repair_grace() {
    Cascade rig(9);
    // A cut ring leaves no all-open decider, so nobody can remove a seat before the planned heal.
    for (net::PeerIndex seat = 0; seat < 9; ++seat) {
        const net::PeerIndex next = (seat + 1) % 9;
        rig.schedule(100, Event::Do::cut, seat, next);
        rig.schedule(35'000, Event::Do::heal, seat, next);
    }
    rig.run(35'000);
    const auto incident = rig.models[8].armed_incident;
    expect(incident != 0 && rig.incidents[8]->running(), "the long incident is still running when both pairs heal");
    expect(!rig.models[8].deadline, "healing every pair clears the expired repair deadline");
    rig.schedule(35'100, Event::Do::cut, 4, 8);
    rig.run(100);
    expect(rig.models[8].armed_incident == incident, "the next loss precedes arming a new incident");
    expect(rig.models[8].deadline == std::optional<std::uint64_t>{65'100}, "the next loss receives a full thirty-second grace");
    expect(!rig.pair_failed(8, 4), "a fresh loss is not immediately relay-failed");
    rig.run(29'900);
    expect(!rig.pair_failed(8, 4), "the fresh grace lasts until its own deadline");
    rig.run(100);
    expect(rig.pair_failed(8, 4), "a continuously cut pair fails at its new deadline");
}

// The two shapes the 17 Oct N9-H run showed, as explicit schedules (times in ms: silent, watchdog, redial).
//
// A: a pair is repaired while another one has already gone silent. The silent pair reads open, so the restoration is proposed
// and pledged over everything else; the seat behind the silent pair cannot take part until its watchdog fires, and that
// closing used to end the incident for every seat that had pledged (EAWR-NET-1781) and the one that had not (EAWR-NET-1780).
void silent_pair_during_pending_restoration(unsigned seats) {
    Cascade rig(seats);
    rig.silent_pair(1'800, 8 % seats, 5 % seats, 9'000, 14'100);
    rig.silent_pair(18'000, 4 % seats, 8 % seats, 8'700, 15'900);
    rig.run(120'000);
    expect(rig.leavers() == 0, "a pair going silent while a restoration is pending ends nobody's match: " + std::to_string(rig.leavers()) + " seats left");
    expect(rig.restorations() >= seats * 2, "both losses were agreed restored: " + std::to_string(rig.restorations()));
    for (const auto& error : rig.errors) expect(error.empty(), "no protocol error: " + error);
}

// B: pairs keep going silent one after another, so the mesh is never whole and stable for two seconds inside the first
// window (repair grace and decision window). That used to end every seat with EAWR-NET-1780; the next window decides.
void churn_overruns_the_first_window() {
    Cascade rig(9);
    rig.silent_pair(2'300, 0, 7, 7'600, 15'700);
    rig.silent_pair(10'450, 4, 3, 8'500, 15'000);
    rig.silent_pair(19'570, 7, 4, 8'600, 14'300);
    rig.silent_pair(42'075, 4, 0, 9'000, 14'650);
    rig.silent_pair(49'185, 6, 2, 7'100, 15'400);
    rig.silent_pair(50'533, 8, 2, 6'300, 15'300);
    rig.run(200'000);
    expect(rig.leavers() == 0, "churn that outlasts the first window ends nobody's match: " + std::to_string(rig.leavers()) + " seats left");
    expect(rig.incidents[0]->incident() >= 2, "the incident was restored in a later window");
}

// C: one pair never comes back while other pairs go silent and return. Exactly the higher seat of the dead pair leaves with
// the removal code; everybody else keeps one identical survivor set.
void dead_pair_amid_churn() {
    Cascade rig(9);
    rig.schedule(12'000, Event::Do::cut, 2, 7);
    rig.silent_pair(3'000, 0, 5, 6'000, 14'500);
    rig.silent_pair(20'000, 3, 4, 7'000, 14'800);
    rig.run(150'000);
    expect(rig.leavers() == 1 && rig.leavers("EAWR-NET-1778") == 1 && rig.stopped[7],
        "the dead pair costs exactly its higher seat: " + std::to_string(rig.leavers()) + " seats left, seat 7 stopped=" + (rig.stopped[7] ? "yes" : "no"));
    std::optional<net::MeshSeats> survivors;
    for (net::PeerIndex seat = 0; seat < 9; ++seat) {
        if (rig.stopped[seat]) continue;
        net::MeshSeats mine{};
        for (const auto& result : rig.results[seat]) if (result.kind == Kind::departure) mine = result.survivors;
        expect(mine != 0, "seat " + std::to_string(seat) + " agreed a departure");
        if (survivors) expect(*survivors == mine, "every continuing seat holds the same survivor set");
        survivors = mine;
    }
    for (const auto& error : rig.errors) expect(error.empty(), "no protocol error: " + error);
}

// A relay that keeps dropping pairs: every `gap` ms on average one more pair goes silent for the first `span` ms.
void fuzz(Cascade& rig, std::uint32_t seed, std::uint64_t gap, std::uint64_t span, unsigned burst) {
    std::mt19937 random(seed);
    for (std::uint64_t at = 1'000; at < span; at += 1 + random() % (2 * gap)) {
        const net::PeerIndex hub = random() % rig.count;
        for (unsigned i = 0; i < burst; ++i) {
            net::PeerIndex other = random() % rig.count;
            if (other == hub) continue;
            rig.silent_pair(at + random() % 2000, hub, other, 3'000 + random() % 7'000, 14'000 + random() % 2'000);
        }
    }
}

// Seeded relay churn: one more pair goes silent about every `gap` on average for a minute. However the schedule falls, a match
// is never ended for most of its seats, and the seats that do leave are few.
void seeded_cascades() {
    for (const std::uint64_t gap : {30'000ULL, 20'000ULL}) {
        for (std::uint32_t seed = 1; seed <= 30; ++seed) {
            Cascade rig(9);
            fuzz(rig, seed, gap, 60'000, 1);
            rig.run(200'000);
            expect_agreement(rig, "seed " + std::to_string(seed) + " gap " + std::to_string(gap));
            expect(rig.leavers() <= 2 && rig.leavers("EAWR-NET-1780") + rig.leavers("EAWR-NET-1781") <= 2,
                "seed " + std::to_string(seed) + " gap " + std::to_string(gap / 1000) + " s: " + std::to_string(rig.leavers()) + " seats left");
            for (const auto& error : rig.errors) expect(error.empty(), "no protocol error: " + error);
        }
    }
}
// #8807: the host drops, then more seats fall away (owner log godot-mp-0042: the host, then peers 4, 2, 3 and 5 within two minutes).
// Six seats, each running its own MeshIncident. Every seat that is cut off from all the others is a seat that can never decide
// anything, so it must end (EAWR-NET-1780 or the removal code) in bounded time; every seat that keeps a majority must agree one
// survivor set and carry on. `cut_off` is a seat losing all its pairs for good.
net::MeshSeats last_survivors(const Cascade& rig, net::PeerIndex seat) {
    for (auto result = rig.results[seat].rbegin(); result != rig.results[seat].rend(); ++result)
        if (result->kind == Kind::departure) return result->survivors;
    return 0;
}
void cut_off(Cascade& rig, net::PeerIndex seat, std::uint64_t after = 100) {
    for (net::PeerIndex other = 0; other < rig.count; ++other)
        if (other != seat) rig.schedule(rig.now + after, Event::Do::cut, seat, other);
}
net::MeshSeats seats_of(std::initializer_list<net::PeerIndex> list) {
    net::MeshSeats seats{};
    for (const auto seat : list) seats |= net::mesh_seat(seat);
    return seats;
}

// One seat at a time, each loss settled before the next: the smaller mesh is agreed each time, down to two seats.
void host_drop_then_peers_one_by_one() {
    Cascade rig(6);
    rig.run(1'000);
    cut_off(rig, 0);
    rig.run(150'000);
    expect(rig.stopped[0], "the host that lost every pair ends");
    for (net::PeerIndex seat = 1; seat < 6; ++seat)
        expect(last_survivors(rig, seat) == seats_of({1, 2, 3, 4, 5}), "seat " + std::to_string(seat) + " agreed the mesh without the host");
    const std::array<std::pair<net::PeerIndex, net::MeshSeats>, 3> steps{{
        {4, seats_of({1, 2, 3, 5})}, {2, seats_of({1, 3, 5})}, {3, seats_of({1, 5})}}};
    for (const auto& [lost, expected] : steps) {
        cut_off(rig, lost);
        rig.run(150'000);
        expect(rig.stopped[lost], "seat " + std::to_string(lost) + ", cut off from everyone, ends");
        for (const net::PeerIndex seat : {1U, 5U}) {
            expect(!rig.stopped[seat] && !rig.incidents[seat]->running(), "seat " + std::to_string(seat) + " keeps playing and is out of the incident");
            expect(last_survivors(rig, seat) == expected, "seat " + std::to_string(seat) + " agreed the smaller mesh after losing seat " + std::to_string(lost));
        }
    }
    expect_agreement(rig, "host drop, then one by one");
    for (const auto& error : rig.errors) expect(error.empty(), "no protocol error: " + error);
    std::cout << "host drop then one by one: survivors 1 and 5, leavers=" << rig.leavers() << '\n';
}

// Half the mesh falls away at once: seats 2 and 3 of {1, 2, 3, 5}. Seats 1 and 5 are connected to each other, but exactly half
// of the active set is not a majority (two disjoint halves could each say it), so all four end. They end in bounded time with
// a named code, and nobody carries on alone on the wrong side.
void half_the_mesh_falls_away() {
    Cascade rig(6);
    rig.run(1'000);
    cut_off(rig, 0);
    rig.run(150'000);
    cut_off(rig, 4);
    rig.run(150'000);
    for (net::PeerIndex seat = 1; seat < 6; ++seat) {
        if (seat == 4) continue;
        expect(last_survivors(rig, seat) == seats_of({1, 2, 3, 5}), "seat " + std::to_string(seat) + " agreed the mesh without seats 0 and 4");
    }
    const auto lost_at = rig.now;
    cut_off(rig, 2);
    cut_off(rig, 3);
    rig.run(400'000);
    for (const net::PeerIndex seat : {1U, 2U, 3U, 5U}) {
        expect(rig.stopped[seat], "seat " + std::to_string(seat) + " ends: no half of the mesh decides alone");
        expect(rig.left_at[seat] - lost_at <= 300'000, "seat " + std::to_string(seat) + " ends within five minutes of the loss: "
            + std::to_string((rig.left_at[seat] - lost_at) / 1000) + " s");
        std::cout << "half the mesh falls away: seat " << seat << " ended " << (rig.left_at[seat] - lost_at) / 1000.0 << " s after the loss\n";
    }
    expect(rig.leavers("EAWR-NET-1780") >= 2, "the seats with no majority leave with the no-majority code");
    for (const auto& error : rig.errors) expect(error.empty(), "no protocol error: " + error);
}

// The shape of the owner's log, seen from the one seat that stays: the host, then peer 4, then peers 2 and 3 about 13 s later,
// then peer 5 a minute and a half after that. The lone seat can never get a majority; it must end, in bounded time, with the
// no-majority code (which is where the game ends the match and offers the local save of the last agreed tick).
void lone_survivor_of_a_cascade_ends_in_bounded_time() {
    Cascade rig(6);
    rig.run(1'000);
    const auto start = rig.now;
    cut_off(rig, 0);
    cut_off(rig, 4, 1'000);
    cut_off(rig, 2, 13'000);
    cut_off(rig, 3, 13'000);
    cut_off(rig, 5, 90'000);
    rig.run(600'000);
    expect(rig.stopped[1], "the seat left alone ends");
    expect(rig.left_at[1] - start <= 400'000, "the seat left alone ends within the bound: " + std::to_string((rig.left_at[1] - start) / 1000) + " s");
    std::cout << "lone survivor of a cascade ended " << (rig.left_at[1] - start) / 1000.0 << " s after the host's loss, code="
        << [&] { for (const auto& result : rig.results[1]) if (result.kind == Kind::leave) return result.code; return std::string("none"); }() << '\n';
    for (net::PeerIndex seat = 0; seat < 6; ++seat) expect(rig.stopped[seat], "seat " + std::to_string(seat) + " ends: nobody keeps a majority");
    for (const auto& error : rig.errors) expect(error.empty(), "no protocol error: " + error);
}
} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "silent-seat") {
        silent_seat(true);
        silent_seat(false);
        return failures == 0 ? 0 : 1;
    }
    explore = argc > 1 && std::string(argv[1]) == "x";
    if (argc > 3 && std::string(argv[1]) == "fuzz") {
        unsigned bad{}, most{};
        const std::uint64_t gap = std::strtoull(argv[2], nullptr, 10) * 1000;
        const unsigned burst = static_cast<unsigned>(std::strtoul(argv[3], nullptr, 10));
        for (std::uint32_t seed = 1; seed <= 40; ++seed) {
            Cascade rig(9);
            fuzz(rig, seed, gap, 60'000, burst);
            rig.run(200'000);
            const auto undecided = rig.leavers("EAWR-NET-1780") + rig.leavers("EAWR-NET-1781");
            if (undecided != 0) ++bad;
            if (undecided * 2 >= rig.count) ++most;
            if (rig.leavers()) std::cout << "seed " << seed << ": leavers=" << rig.leavers() << " 1780=" << rig.leavers("EAWR-NET-1780")
                << " 1781=" << rig.leavers("EAWR-NET-1781") << " restorations=" << rig.restorations() << std::endl;
        }
        std::cout << "runs with a 1780/1781: " << bad << " of 40, with half the seats or more: " << most << std::endl;
        return 0;
    }
    if (argc > 4 && std::string(argv[1]) == "seed") {
        explore = true;
        const std::uint32_t seed = static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10));
        Cascade rig(9);
        fuzz(rig, seed, std::strtoull(argv[3], nullptr, 10) * 1000, 60'000, static_cast<unsigned>(std::strtoul(argv[4], nullptr, 10)));
        for (const auto& event : rig.events)
            std::cout << "event t=" << event.at / 1000.0 << " " << (event.what == Event::Do::silent ? "silent" : event.what == Event::Do::cut ? "cut" : "heal")
                << " " << event.a << "-" << event.b << std::endl;
        rig.trace = true;
        rig.run(120'000);
        return 0;
    }
    silent_pair_during_pending_restoration(9);
    consecutive_incidents_with_a_late_confirmation();
    silent_pair_during_pending_restoration(6);
    churn_overruns_the_first_window();
    dead_pair_amid_churn();
    healed_stretch_resets_repair_grace();
    host_drop_then_peers_one_by_one();
    half_the_mesh_falls_away();
    lone_survivor_of_a_cascade_ends_in_bounded_time();
    seeded_cascades();
    if (failures != 0) return 1;
    std::cout << "mesh cascade contracts passed" << std::endl;
    return 0;
}
