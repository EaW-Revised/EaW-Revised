// Wiring contracts of the match chat hub (#9181): chained handler, handoff, alliance as a value, bystanders, departed
// seats, monotonic clock, catch-up retry, and the determinism check through the session's real handler path.
#include "../support/check.hpp"
#include "../support/result_require.hpp"
#include "fake_transport.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/net/lockstep_session.hpp"
#include "eawr/net/match_chat_hub.hpp"
#include "eawr/platform/cheat_announcement.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {
namespace net = eawr::net;
using eawr::testing::FakeNetwork;
using eawr::testing::FakeTransport;
using eawr::testing::result_code_colon::require;
eawr::testing::Checker checker;
void expect(bool value, const std::string& message) { checker.check(value, message, std::cerr); }

class Adapter final : public net::SessionAdapter {
public:
    std::uint64_t tick{};
    std::vector<std::uint8_t> history;
    bool checkpoint_requested() const override { return false; }
    std::uint64_t completed_tick() const override { return tick; }
    std::string state_hash() const override { return eawr::core::sha256_hex(canonical_state()); }
    std::vector<std::uint8_t> canonical_state() const override { auto bytes = history; bytes.push_back(static_cast<std::uint8_t>(tick)); return bytes; }
    eawr::core::Result<void> validate(const net::SeatInput& input) const override {
        if (input.bytes.size() == 1 && input.bytes.front() == input.key.seat.value) return eawr::core::Result<void>::success();
        eawr::core::Diagnostic error; error.code = net::session_errors::admission; error.message = "refused";
        return eawr::core::Result<void>::failure(std::move(error));
    }
    eawr::core::Result<void> install(std::span<const net::SeatInput> commands) override {
        for (const auto& input : commands) history.insert(history.end(), input.bytes.begin(), input.bytes.end());
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<std::vector<std::uint8_t>> canonical_input() const override { return eawr::core::Result<std::vector<std::uint8_t>>::success({}); }
    eawr::core::Result<net::CompletedTick> step() override { ++tick; return eawr::core::Result<net::CompletedTick>::success({tick, state_hash()}); }
    bool is_departure(const net::SeatInput&) const override { return false; }
};

// One lockstep session per peer over its own fake network (a galaxy, then a child battle, then a galaxy again), with the
// hub of each peer chained into it. Rounds are fake milliseconds.
struct Match {
    FakeNetwork network;
    std::vector<std::unique_ptr<Adapter>> adapters;
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    std::vector<std::vector<std::uint8_t>> previous_kinds; // what each peer's ORIGINAL handler saw
    std::uint64_t ticks;
    Match(std::uint32_t count, std::vector<net::MatchChatHub*> hubs, std::uint64_t final_ticks = 4'000, std::uint64_t first_round = 0)
        : network(count), previous_kinds(count), ticks(final_ticks) {
        const std::vector<net::PeerSeat> seats = [&] {
            std::vector<net::PeerSeat> out;
            for (std::uint32_t peer = 0; peer < count; ++peer) out.push_back({{peer + 1}, true});
            return out;
        }();
        network.round = first_round;
        for (std::uint32_t peer = 0; peer < count; ++peer) {
            adapters.push_back(std::make_unique<Adapter>());
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            net::SessionOptions options; options.final_tick_count = final_ticks; options.completeness_timeout_ms = 60'000;
            sessions.push_back(require(net::LockstepSession::create(*adapters[peer], *transports[peer], seats, options)));
            // The session's own handler (the setup runtime's, here a recorder), which the chat chain must keep.
            sessions.back().set_message_handler([this, peer](net::Received received) {
                previous_kinds[peer].push_back(received.frame.front());
                return eawr::core::Result<void>::success();
            });
            require(sessions.back().submit([peer](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({static_cast<std::uint8_t>(peer + 1)}); }));
        }
        for (std::uint32_t peer = 0; peer < count; ++peer)
            if (peer < hubs.size() && hubs[peer]) hubs[peer]->attach(sessions[peer], *transports[peer], first_round);
    }
    void run(std::vector<net::MatchChatHub*> hubs, std::uint64_t rounds) {
        for (std::uint64_t i = 0; i < rounds; ++i) {
            const auto now = ++network.round;
            for (std::uint32_t peer = 0; peer < sessions.size(); ++peer) {
                if (peer < hubs.size() && hubs[peer]) hubs[peer]->pump(now);
                require(sessions[peer].pump(now));
            }
        }
    }
};

net::MatchChatHub::Options options_for(net::PeerIndex self, std::uint32_t count, bool bystander_last = false) {
    net::MatchChatHub::Options options;
    options.self = self; options.host = 0;
    options.roles.assign(count, net::ChatRole::player);
    if (bystander_last) options.roles.back() = net::ChatRole::bystander;
    for (std::uint32_t peer = 0; peer < count; ++peer) options.seats.push_back({"P" + std::to_string(peer), peer});
    return options;
}
// Peers {0,1} vs {2,3}.
net::ChatAllianceTable two_teams(std::size_t seats) {
    net::ChatAllianceTable table(seats);
    for (net::PeerIndex a = 0; a < seats; ++a) for (net::PeerIndex b = 0; b < seats; ++b) table.set(a, b, a / 2 == b / 2);
    return table;
}
std::vector<std::string> texts(const net::ChatSnapshot& snapshot) {
    std::vector<std::string> out;
    for (const auto& line : snapshot.lines) out.push_back(line.cheat ? "cheat:" + std::to_string(line.sender) + ":" + line.text + ":" + std::to_string(line.announcement)
        : line.system ? "sys:" + std::to_string(line.sender) : std::to_string(line.sequence) + ":" + std::to_string(line.sender) + ":" + line.text);
    return out;
}
std::vector<net::MatchChatHub*> raw(std::vector<std::unique_ptr<net::MatchChatHub>>& hubs) {
    std::vector<net::MatchChatHub*> out;
    for (auto& hub : hubs) out.push_back(hub.get());
    return out;
}
std::vector<std::unique_ptr<net::MatchChatHub>> make_hubs(std::uint32_t count, bool bystander_last = false) {
    std::vector<std::unique_ptr<net::MatchChatHub>> hubs;
    for (std::uint32_t peer = 0; peer < count; ++peer) {
        hubs.push_back(std::make_unique<net::MatchChatHub>(options_for(peer, count, bystander_last)));
        hubs.back()->set_alliance(two_teams(count));
    }
    return hubs;
}

void chat_chains_in_front_and_keeps_the_existing_handler() {
    auto hubs = make_hubs(2);
    Match match(2, raw(hubs));
    // Another kind in the lobby range still reaches the handler that was installed first; chat does not.
    require(match.transports[0]->send(1, std::vector<std::uint8_t>{80, 1, 2}));
    expect(hubs[0]->submit("hello", net::ChatChannel::all), "queued");
    match.run(raw(hubs), 40);
    expect(match.previous_kinds[1] == std::vector<std::uint8_t>{80}, "the original handler still gets its own kind and never chat");
    expect(hubs[1]->snapshot()->lines.size() == 1 && hubs[1]->snapshot()->lines[0].text == "hello", "chat reached the hub instead");
    // A chat frame sent to a session with no hub chained in front is not fatal either way (counted, dropped by the previous handler).
}

void alliance_is_a_value_and_team_lines_follow_it() {
    auto hubs = make_hubs(4);
    Match match(4, raw(hubs));
    expect(hubs[1]->submit("team only", net::ChatChannel::allies), "queued");
    match.run(raw(hubs), 60);
    expect(hubs[0]->snapshot()->lines.size() == 1, "an ally sees the team line");
    expect(hubs[1]->snapshot()->lines.size() == 1, "the sender sees it");
    expect(hubs[2]->snapshot()->lines.empty() && hubs[3]->snapshot()->lines.empty(), "enemies do not see it (display filter)");
    expect(hubs[2]->snapshot()->lines.empty() && hubs[2]->snapshot()->refused_frames == 0, "enemy still received the tagged line, nothing refused");
    // Live alliance change: the driver refreshes the table; no pointer into a dead session is involved.
    net::ChatAllianceTable all(4);
    for (net::PeerIndex a = 0; a < 4; ++a) for (net::PeerIndex b = 0; b < 4; ++b) all.set(a, b, true);
    hubs[2]->set_alliance(all);
    expect(hubs[2]->snapshot()->lines.size() == 1, "an alliance made later shows the earlier team line");
    const auto before = hubs[2]->revision();
    hubs[2]->set_alliance(all);
    expect(hubs[2]->revision() == before, "an unchanged alliance republishes nothing");
}

void spectator_all_only_and_tagged() {
    auto hubs = make_hubs(4, true); // peer 3 is a bystander
    Match match(4, raw(hubs));
    expect(hubs[3]->submit("secret", net::ChatChannel::allies), "queued");
    expect(hubs[3]->submit("hi from the stands", net::ChatChannel::all), "queued");
    match.run(raw(hubs), 60);
    const auto notices = hubs[3]->take_notices();
    expect(notices.size() == 1 && notices[0] == net::ChatPostResult::not_allowed, "ALLIES from a spectator is refused locally with a notice");
    for (std::size_t peer = 0; peer < 4; ++peer) {
        const auto snapshot = hubs[peer]->snapshot();
        expect(snapshot->lines.size() == 1 && snapshot->lines[0].sender == 3 && snapshot->lines[0].sender_role == net::ChatRole::bystander
            && snapshot->lines[0].channel == net::ChatChannel::all, "the spectator's ALL line carries the bystander role for the [Spec] tag");
    }
    expect(hubs[3]->snapshot()->self_role == net::ChatRole::bystander, "the local snapshot knows it is a spectator");
    // A player's team line is never shown to the spectator.
    expect(hubs[1]->submit("allies", net::ChatChannel::allies), "queued");
    match.run(raw(hubs), 60);
    expect(hubs[3]->snapshot()->lines.size() == 1, "the spectator does not see ALLIES");
}

void departed_seat_is_refused() {
    auto hubs = make_hubs(3);
    Match match(3, raw(hubs));
    expect(hubs[2]->submit("before leaving", net::ChatChannel::all), "queued");
    match.run(raw(hubs), 40);
    expect(hubs[0]->snapshot()->lines.size() == 1, "the line before the departure arrived");
    for (auto& hub : hubs) hub->depart(2);
    // A departed seat that still has a live stream sends chat: the host refuses it, like sealed input from a departed seat.
    expect(hubs[2]->submit("ghost", net::ChatChannel::all), "queued");
    match.run(raw(hubs), 3'000);
    const auto snapshot = hubs[0]->snapshot();
    const auto lines = texts(*snapshot);
    expect(lines.size() == 2 && lines[0] == "1:2:before leaving" && lines[1] == "sys:2", "the old line, then one 'left the game' line, nothing from the ghost");
    expect(snapshot->refused_frames >= 1, "the refused frame is counted");
    expect(hubs[1]->snapshot()->lines.size() == 2, "a guest shows the same");
}

// Hot join: somebody else takes the seat of a player who left. The old lines stay the old player's, the new ones are the new one's.
void a_replaced_player_keeps_their_old_lines() {
    auto hubs = make_hubs(3);
    Match match(3, raw(hubs));
    expect(hubs[2]->submit("old line", net::ChatChannel::all), "queued");
    match.run(raw(hubs), 40);
    auto& hub = *hubs[0];
    hub.announce_cheat(2, 1, "money");
    hub.depart(2);
    expect(!hub.snapshot()->lines[0].former, "nothing is marked while the seat has its player");
    hubs[1]->depart(2);
    for (auto* each : {hubs[0].get(), hubs[1].get()}) { each->come_back(2); each->replace_player(2, {"Nova", 7}); }
    expect(hub.snapshot()->seats[2] == net::ChatSeatLabel{"Nova", 7}, "the seat has the new name and colour");
    match.run(raw(hubs), 3'000); // the rate window of the former player is over
    expect(hubs[2]->submit("new line", net::ChatChannel::all), "queued");
    match.run(raw(hubs), 40);
    hub.announce_cheat(2, 2, "spawn");
    hub.depart(2);
    const auto lines = hub.snapshot()->lines;
    const net::ChatSeatLabel old{"P2", 2};
    std::size_t before{}, after{};
    std::vector<std::uint64_t> departures;
    for (const auto& line : lines) {
        const bool first = line.text == "old line" || line.text == "money" || (line.system && !line.cheat && departures.empty());
        if (line.system && !line.cheat) departures.push_back(line.announcement);
        if (first) { ++before; expect(line.former == old, "the former player's line keeps their name and colour: " + line.text); }
        else { ++after; expect(!line.former, "the new player's line reads the seat: " + line.text); }
    }
    expect(before == 3 && after == 3 && departures.size() == 2 && departures[0] != departures[1], "three lines of each, and two departures a window can tell apart");
    // A third person: each keeps what is theirs.
    hub.replace_player(2, {"Orion", 4});
    const auto last = hub.snapshot()->lines;
    expect(std::all_of(last.begin(), last.end(), [](const auto& line) { return line.former.has_value(); })
        && last.front().former == old && last.back().former == net::ChatSeatLabel{"Nova", 7}, "the lines of both former players keep their own names");
}

// DC-7 #8374: every peer announces an executed cheat locally from the same recorded command: one line per id, nothing sent,
// so a peer's announcement never reaches another peer and a recovered session that replays its record adds no duplicate.
void cheat_announcement_is_local_deduplicated_and_never_networked() {
    auto hubs = make_hubs(3);
    Match match(3, raw(hubs));
    expect(hubs[1]->submit("gg", net::ChatChannel::all), "queued");
    match.run(raw(hubs), 40);
    for (auto& hub : hubs) hub->announce_cheat(1, 1, "money");
    for (auto& hub : hubs) hub->announce_cheat(1, 1, "money"); // a replayed record: still one line
    for (auto& hub : hubs) hub->announce_cheat(2, 2, "spawn");
    match.run(raw(hubs), 400);
    for (const auto& hub : hubs) {
        const auto lines = texts(*hub->snapshot());
        expect(lines.size() == 3 && lines[0] == "1:1:gg" && lines[1] == "cheat:1:money:1" && lines[2] == "cheat:2:spawn:2",
            "each peer shows the chat line, then one announcement per cheat, in order");
        expect(hub->snapshot()->lines[1].system && hub->snapshot()->lines[1].sequence == 0, "an announcement is a local system line");
    }
    // A hub that announces alone puts nothing on the others' windows.
    hubs[0]->announce_cheat(0, 3, "reveal");
    match.run(raw(hubs), 400);
    expect(hubs[0]->snapshot()->lines.size() == 4 && hubs[1]->snapshot()->lines.size() == 3 && hubs[2]->snapshot()->lines.size() == 3,
        "an announcement is never sent over the network");
}

// DC-7 #8374: the shared announcement helper (a live battle and a watched replay use it): a record is announced once its tick
// completed, a command refused at execution (an order_rejected of that tick for the same issuer and sequence) never is, and a
// replay watcher's hub is local-only: it shows the lines and refuses every post.
void announcement_helper_skips_refused_commands_and_a_replay_hub_is_local_only() {
    namespace tactical = eawr::sim::tactical;
    net::MatchChatHub::Options options = options_for(0, 2);
    net::MatchChatHub hub(std::move(options));
    hub.attach_local();
    expect(hub.snapshot()->attached, "a replay watcher's window is shown");
    expect(!hub.submit("hello", net::ChatChannel::all), "a replay watcher cannot post");
    expect(hub.snapshot()->local_only && !hub.submit_ping({net::MatchPingTarget::battle_spectator, 0, {}}), "a replay watcher cannot ping");
    // Each record carries the simulation's own result (accepted), taken when its tick committed: the refused spawn (second) is
    // never announced, and nothing about when the caller asks changes that (no snapshot or event of its tick is needed).
    const std::array<tactical::DebugUseRecord, 3> records{{{0, 4, 7, 1, "money", true}, {1, 4, 8, 2, "spawn", false}, {2, 9, 7, 3, "reveal", true}}};
    const auto seat_of = [](const tactical::PlayerId player) -> std::optional<net::PeerIndex> {
        if (player == 7) return 0;
        if (player == 8) return 1;
        return std::nullopt;
    };
    // A presentation that stalled across the refused command's tick: the first ask comes long after, with only the records.
    auto cursor = eawr::platform::announce_executed_cheats(hub, std::span<const tactical::DebugUseRecord>(records).first(2), seat_of, 0);
    auto lines = texts(*hub.snapshot());
    expect(cursor == 2 && lines.size() == 1 && lines[0] == "cheat:0:money:1", "the refused spawn is not announced after a stall, the executed money is");
    cursor = eawr::platform::announce_executed_cheats(hub, std::span<const tactical::DebugUseRecord>(records).first(2), seat_of, cursor);
    expect(cursor == 2 && hub.snapshot()->lines.size() == 1, "asking again adds nothing");
    cursor = eawr::platform::announce_executed_cheats(hub, records, seat_of, cursor);
    expect(cursor == 3 && hub.snapshot()->lines.size() == 2, "the later record is announced once");
    // A record whose result the session never saw (accepted stays false, e.g. a restored session's past command) is not announced.
    const std::array<tactical::DebugUseRecord, 1> unknown{{{3, 2, 7, 9, "money"}}};
    cursor = eawr::platform::announce_executed_cheats(hub, unknown, seat_of, cursor);
    expect(cursor == 4 && hub.snapshot()->lines.size() == 2, "a command with no known result is not announced");
}

void handoff_keeps_order_and_drops_chat_on_the_old_session() {
    auto hubs = make_hubs(3);
    auto first = std::make_unique<Match>(3, raw(hubs));
    expect(hubs[1]->submit("galaxy one", net::ChatChannel::all), "queued");
    first->run(raw(hubs), 40);
    for (auto& hub : hubs) hub->detach(); // the galaxy session ends
    expect(!hubs[0]->snapshot()->attached, "unbound while no session runs");
    expect(hubs[0]->submit("between sessions", net::ChatChannel::all), "queued");
    first->run(raw(hubs), 40); // nobody to send to: the host still stamps it once attached again
    // The child battle: a new session over new transports; the match clock of the new session restarts at 0.
    Match battle(3, raw(hubs), 4'000, 0);
    for (auto& hub : hubs) expect(hub->snapshot()->attached, "rebound to the battle's session");
    expect(hubs[2]->submit("in the battle", net::ChatChannel::all), "queued");
    battle.run(raw(hubs), 60);
    for (auto& hub : hubs) hub->detach();
    Match galaxy(3, raw(hubs), 4'000, 0);
    expect(hubs[1]->submit("back in the galaxy", net::ChatChannel::all), "queued");
    galaxy.run(raw(hubs), 3'000);
    const auto reference = texts(*hubs[0]->snapshot());
    expect(reference.size() == 4 && reference[0] == "1:1:galaxy one" && reference[1] == "2:0:between sessions"
        && reference[2] == "3:2:in the battle" && reference[3] == "4:1:back in the galaxy", "one continuous, ordered log across both handoffs");
    expect(texts(*hubs[1]->snapshot()) == reference && texts(*hubs[2]->snapshot()) == reference, "every peer shows the same order");
    // The old session no longer feeds the hub: a chat frame sent through the first match's streams after the handoff is dropped.
    const auto size = hubs[1]->snapshot()->lines.size();
    std::vector<std::uint8_t> late{net::match_chat_line_kind, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 'x'};
    require(first->transports[0]->send(1, late));
    first->run({}, 10);
    expect(hubs[1]->snapshot()->lines.size() == size, "chat on a replaced session is dropped");
}

void quiet_room_catch_up_retry_and_monotonic_clock() {
    auto hubs = make_hubs(3);
    Match match(3, raw(hubs));
    // Every chat line to peer 2 is lost in flight for the first moments (the stream stays open, so the attach-time catch-up
    // answer is lost too); nothing else is said afterwards.
    bool dropped = false;
    bool losing = true;
    match.network.fault = [&dropped, &losing](net::PeerIndex, net::PeerIndex to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery delivery;
        if (losing && to == 2 && !bytes.empty() && bytes.front() == net::match_chat_line_kind) { dropped = true; delivery.drop = true; }
        return delivery;
    };
    expect(hubs[0]->submit("lost to peer 2", net::ChatChannel::all), "queued");
    match.run(raw(hubs), 20);
    expect(dropped && hubs[2]->snapshot()->lines.empty(), "peer 2 missed the line");
    losing = false;
    match.run(raw(hubs), net::MatchChatHub::catch_up_interval_ms + 50);
    expect(hubs[2]->snapshot()->lines.size() == 1, "the periodic catch-up recovered it with no further traffic");
    // The clock: four lines fill the rate window, then the session clock restarts at 0 (a new session); the window still
    // expires after two seconds of match time and does not stay frozen.
    for (int i = 0; i < 4; ++i) { expect(hubs[1]->submit("burst", net::ChatChannel::all), "queued"); match.run(raw(hubs), 5); }
    expect(hubs[1]->submit("over the cap", net::ChatChannel::all), "queued");
    match.run(raw(hubs), 5);
    auto notices = hubs[1]->take_notices();
    expect(notices.size() == 1 && notices[0] == net::ChatPostResult::rate_limited, "the fifth line in the window is refused with a notice");
    for (auto& hub : hubs) hub->detach();
    Match next(3, raw(hubs), 4'000, 0);
    next.run(raw(hubs), 2'100);
    expect(hubs[1]->submit("after the window", net::ChatChannel::all), "queued");
    next.run(raw(hubs), 20);
    expect(hubs[1]->take_notices().empty() && hubs[0]->snapshot()->lines.back().text == "after the window",
        "after a session restart the window still expires, the sender is not frozen");
}

// The harness seam: a host hub bound to a bare transport takes a guest's request frame and stamps it (no session).
void harness_seam_feeds_a_host_without_a_session() {
    FakeNetwork network(3);
    FakeTransport transport(network, 0);
    net::MatchChatHub host(options_for(0, 3));
    host.set_alliance(two_teams(3));
    host.attach(transport, 0);
    std::vector<std::uint8_t> request{net::match_chat_request_kind, 0, 5, 0, 'h', 'e', 'l', 'l', 'o'};
    host.receive_frame(net::Received{2, request});
    const auto snapshot = host.snapshot();
    expect(snapshot->lines.size() == 1 && snapshot->lines[0].sender == 2 && snapshot->lines[0].text == "hello" && snapshot->lines[0].sequence == 1,
        "a request fed to a host hub is stamped and shown");
    host.detach();
    host.receive_frame(net::Received{2, request});
    expect(host.snapshot()->lines.size() == 1, "a detached hub takes no more frames");
}

// Determinism through the real handler path: chat (queued presentation posts, host stamping, catch-up fetches) never
// changes executed state, state hashes or tick progress.
struct Outcome { std::vector<std::string> hashes; std::vector<std::vector<std::uint8_t>> histories; std::vector<std::array<std::uint64_t, 3>> progress; std::size_t lines{}; };
Outcome run_lockstep(bool chat) {
    auto hubs = make_hubs(3);
    Match match(3, raw(hubs), 40);
    Outcome out;
    for (std::uint64_t round = 0; round < 900; ++round) {
        if (chat && round % 4 == 0) (void)hubs[round / 4 % 3]->submit("chatter " + std::to_string(round), round % 8 == 0 ? net::ChatChannel::all : net::ChatChannel::allies);
        match.run(raw(hubs), 1);
        out.progress.push_back({match.adapters[0]->tick, match.adapters[1]->tick, match.adapters[2]->tick});
        if (match.adapters[0]->tick == 40 && match.adapters[1]->tick == 40 && match.adapters[2]->tick == 40) break;
    }
    for (const auto& adapter : match.adapters) { out.hashes.push_back(adapter->state_hash()); out.histories.push_back(adapter->history); expect(adapter->tick == 40, "the lockstep run finished"); }
    out.lines = hubs[0]->snapshot()->lines.size();
    return out;
}
void chat_never_changes_the_simulation_or_its_timing() {
    const auto quiet = run_lockstep(false);
    const auto loud = run_lockstep(true);
    expect(quiet.lines == 0 && loud.lines > 3, "the loud run carried chat");
    expect(quiet.hashes == loud.hashes && quiet.histories == loud.histories, "identical state hashes and executed inputs with UI chat traffic");
    expect(quiet.progress == loud.progress, "identical per-round tick progress with UI chat traffic");
    expect(quiet.hashes[0] == quiet.hashes[1] && quiet.hashes[1] == quiet.hashes[2], "all peers agree");
}

void ping_uses_the_hub_without_changing_text_chat() {
    auto hubs = make_hubs(4);
    const std::vector<net::MatchPingService::Seat> roster{{1, false}, {2, false}, {3, false}, {4, false}};
    for (auto& hub : hubs) hub->set_ping_roster(roster);
    Match match(4, raw(hubs));
    const net::MatchPingPayload ping{net::MatchPingTarget::planet, 19, {1.0F, 2.0F, 3.0F}};
    expect(hubs[1]->submit_ping(ping), "ping is queued");
    expect(hubs[1]->submit("hello", net::ChatChannel::all), "chat is queued independently");
    match.run(raw(hubs), 40);
    expect(hubs[0]->ping_snapshot().size() == 1 && hubs[1]->ping_snapshot().size() == 1,
           "host and ally receive the ordered ping");
    expect(hubs[2]->ping_snapshot().empty() && hubs[3]->ping_snapshot().empty(), "enemies receive no ping");
    expect(hubs[2]->snapshot()->lines.size() == 1 && hubs[2]->snapshot()->lines[0].text == "hello",
           "ordinary text chat remains unchanged");
}
} // namespace

// #10655: the host leaves a match that goes on. The next seat orders the chat, also when the others saw one line more than it
// did, and a line that still has nowhere to go says why.
void chat_goes_on_after_the_host_left() {
    auto hubs = make_hubs(4);
    Match match(4, raw(hubs));
    expect(hubs[2]->submit("before", net::ChatChannel::all), "submit");
    match.run(raw(hubs), 20);
    // Seat 1, the next to order, misses the host's last line.
    match.network.fail_send = [](net::PeerIndex from, net::PeerIndex to, std::span<const std::uint8_t> frame) {
        return from == 0 && to == 1 && frame.front() == net::match_chat_line_kind;
    };
    expect(hubs[2]->submit("last from the old host", net::ChatChannel::all), "submit");
    match.run(raw(hubs), 20);
    // The host is gone: nothing of the chat reaches it any more.
    match.network.fail_send = [](net::PeerIndex, net::PeerIndex to, std::span<const std::uint8_t> frame) {
        return to == 0 && net::MatchChatService::handles(frame.front());
    };
    const std::vector<net::MatchChatHub*> left{nullptr, hubs[1].get(), hubs[2].get(), hubs[3].get()};
    expect(hubs[3]->submit("too early", net::ChatChannel::all), "submit");
    for (std::uint32_t peer = 1; peer < 4; ++peer) hubs[peer]->pump(1'000);
    const auto causes = hubs[3]->take_refusals();
    expect(causes.size() == 1 && causes.front().starts_with("cause=transport code=") && causes.front().ends_with(" host=0")
        && causes.front().find("too early") == std::string::npos, "a failed send names its cause and not the text");
    for (std::uint32_t peer = 1; peer < 4; ++peer) hubs[peer]->depart(0);
    std::uint64_t now = 5'000; // one clock for all of it: a session refuses a time that goes back
    for (const std::uint32_t sender : {2U, 1U, 3U}) {
        const auto text = "after " + std::to_string(sender);
        expect(hubs[sender]->submit(text, net::ChatChannel::all), "submit");
        for (const auto end = now + 40; now < end; ++now) {
            match.network.round = now;
            for (std::uint32_t peer = 1; peer < 4; ++peer) { hubs[peer]->pump(now); require(match.sessions[peer].pump(now)); }
        }
        for (std::uint32_t peer = 1; peer < 4; ++peer) {
            const auto lines = hubs[peer]->snapshot()->lines;
            expect(std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return line.text == text; }),
                text + " is shown to peer " + std::to_string(peer));
        }
    }
    expect(hubs[2]->take_refusals().empty(), "nothing is refused once the next seat orders the chat");
}

// #10655: the host's game is gone but the match still holds its seat (no departure yet). The others can still talk, and the
// host is back in charge when it returns, although it numbers behind what they have seen.
void chat_goes_on_while_the_host_is_away() {
    FakeNetwork network(3);
    std::vector<std::unique_ptr<FakeTransport>> transports;
    auto hubs = make_hubs(3);
    for (std::uint32_t peer = 0; peer < 3; ++peer) {
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        hubs[peer]->attach(*transports[peer], 0);
    }
    std::uint64_t now = 0;
    const auto say = [&](std::uint32_t sender, const std::string& text, std::vector<std::uint32_t> shown) {
        expect(hubs[sender]->submit(text, net::ChatChannel::all), "submit");
        for (const auto end = now + 20; now < end; ++now) {
            network.round = now;
            for (std::uint32_t peer = 0; peer < 3; ++peer) {
                if (!network.open[peer]) continue;
                while (auto received = transports[peer]->poll()) hubs[peer]->receive_frame(std::move(*received));
                hubs[peer]->pump(now);
            }
        }
        for (const auto peer : shown) {
            const auto lines = hubs[peer]->snapshot()->lines;
            expect(std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return line.text == text; }),
                text + " is shown to peer " + std::to_string(peer));
        }
    };
    say(2, "all here", {0, 1, 2});
    network.open[0] = false;
    say(2, "host away", {1, 2});
    say(1, "host still away", {1, 2});
    network.open[0] = true;
    say(2, "host back", {0, 1, 2});
    // Peers notice the loss at different moments. A line sent to a host that no longer answers goes out again to the next one.
    const auto lost = network.open;
    const auto drive = [&](std::uint32_t first) {
        for (const auto end = now + 20; now < end; ++now) {
            network.round = now;
            for (std::uint32_t peer = first; peer < 3; ++peer) {
                if (!network.open[peer]) continue;
                while (auto received = transports[peer]->poll()) hubs[peer]->receive_frame(std::move(*received));
                hubs[peer]->pump(now);
            }
        }
    };
    now += net::match_chat_window_ms;
    expect(hubs[2]->submit("sent to a silent host", net::ChatChannel::all), "submit");
    drive(1); // the host takes nothing in
    network.open[0] = false;
    drive(1);
    for (const std::uint32_t peer : {1U, 2U}) {
        const auto lines = hubs[peer]->snapshot()->lines;
        expect(std::count_if(lines.begin(), lines.end(), [](const auto& line) { return line.text == "sent to a silent host"; }) == 1,
            "the unanswered line is shown once to peer " + std::to_string(peer));
    }
    network.open = lost;
    say(2, "host back again", {0, 1, 2});
    // And the next one may be asked before it knows: it keeps the request until it takes over.
    const std::string early = "asked before taking over";
    std::vector<std::uint8_t> request{net::match_chat_request_kind, static_cast<std::uint8_t>(net::ChatChannel::all),
        static_cast<std::uint8_t>(early.size()), 0};
    request.insert(request.end(), early.begin(), early.end());
    hubs[1]->receive_frame(net::Received{2, request});
    now += net::match_chat_window_ms;
    network.open[0] = false;
    drive(1);
    for (const std::uint32_t peer : {1U, 2U}) {
        const auto lines = hubs[peer]->snapshot()->lines;
        expect(std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return line.text == early; }),
            "the kept request is shown to peer " + std::to_string(peer));
    }
    network.open = lost;
    now += net::match_chat_window_ms;
    say(0, "from the host", {0, 1, 2});
}

// #9382 with #10655: the pings go on through the same peer that orders the chat while the host's game is gone, and the host is
// back in charge when it returns, although it numbers behind what the others have seen.
void pings_follow_the_peer_that_orders_the_chat() {
    FakeNetwork network(3);
    std::vector<std::unique_ptr<FakeTransport>> transports;
    auto hubs = make_hubs(3);
    net::ChatAllianceTable all(3);
    for (net::PeerIndex a = 0; a < 3; ++a) for (net::PeerIndex b = 0; b < 3; ++b) all.set(a, b, true);
    for (std::uint32_t peer = 0; peer < 3; ++peer) {
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        hubs[peer]->set_alliance(all);
        hubs[peer]->set_ping_roster({{1, false}, {2, false}, {3, false}});
        hubs[peer]->attach(*transports[peer], 0);
    }
    std::uint64_t now = 0;
    const auto ping = [&](std::uint32_t sender, std::uint64_t planet, std::vector<std::uint32_t> shown) {
        expect(hubs[sender]->submit_ping({net::MatchPingTarget::planet, planet, {}}), "ping is queued");
        for (const auto end = now + 20; now < end; ++now) {
            network.round = now;
            for (std::uint32_t peer = 0; peer < 3; ++peer) {
                if (!network.open[peer]) continue;
                while (auto received = transports[peer]->poll()) hubs[peer]->receive_frame(std::move(*received));
                hubs[peer]->pump(now);
            }
        }
        for (const auto peer : shown) {
            const auto pings = hubs[peer]->ping_snapshot();
            expect(std::any_of(pings.begin(), pings.end(), [&](const auto& entry) {
                return entry.message.seat == sender && entry.message.payload.object == planet; }),
                "ping " + std::to_string(planet) + " is shown to peer " + std::to_string(peer));
        }
    };
    ping(2, 11, {0, 1, 2});
    network.open[0] = false;
    ping(2, 12, {1, 2});
    ping(1, 13, {1, 2});
    ping(2, 14, {1, 2});
    network.open[0] = true;
    ping(2, 15, {0, 1, 2});
    ping(0, 16, {0, 1, 2});
}

int main() {
    try {
        chat_chains_in_front_and_keeps_the_existing_handler();
        alliance_is_a_value_and_team_lines_follow_it();
        spectator_all_only_and_tagged();
        departed_seat_is_refused();
        a_replaced_player_keeps_their_old_lines();
        chat_goes_on_while_the_host_is_away();
        chat_goes_on_after_the_host_left();
        pings_follow_the_peer_that_orders_the_chat();
        cheat_announcement_is_local_deduplicated_and_never_networked();
        announcement_helper_skips_refused_commands_and_a_replay_hub_is_local_only();
        handoff_keeps_order_and_drops_chat_on_the_old_session();
        quiet_room_catch_up_retry_and_monotonic_clock();
        harness_seam_feeds_a_host_without_a_session();
        chat_never_changes_the_simulation_or_its_timing();
        ping_uses_the_hub_without_changing_text_chat();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    if (checker.failures == 0) std::cout << "Match chat hub contracts passed\n";
    return checker.finish();
}
