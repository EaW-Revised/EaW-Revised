#include "../support/check.hpp"
#include "../support/result_require.hpp"
#include "fake_transport.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/net/lockstep_session.hpp"
#include "eawr/net/match_chat.hpp"

#include <array>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace net = eawr::net;
using eawr::testing::FakeNetwork;
using eawr::testing::FakeTransport;
using eawr::testing::result_code_colon::require;
eawr::testing::Checker checker;
void expect(bool value, const std::string& message) { checker.check(value, message, std::cerr); }

struct Teams final : net::ChatAllianceSource {
    bool allied(net::PeerIndex a, net::PeerIndex b) const override { return a / 2 == b / 2; }
};
struct Everyone final : net::ChatAllianceSource {
    bool allied(net::PeerIndex, net::PeerIndex) const override { return true; }
};

// A match of N peers: peer 0 hosts. Teams: peers {0,1} vs {2,3}; the last peer may be a bystander.
struct Room {
    Teams teams;
    FakeNetwork network;
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<std::unique_ptr<net::MatchChatService>> chat;
    std::uint64_t now{};
    explicit Room(std::uint32_t count, bool bystander_last = false) : network(count) {
        std::vector<net::ChatRole> roles(count, net::ChatRole::player);
        if (bystander_last) roles.back() = net::ChatRole::bystander;
        for (std::uint32_t peer = 0; peer < count; ++peer) {
            transports.push_back(std::make_unique<FakeTransport>(network, peer));
            net::MatchChatOptions options{peer, 0, roles, &teams};
            chat.push_back(std::make_unique<net::MatchChatService>(options));
            chat.back()->bind(*transports.back());
        }
    }
    net::ChatPostResult say(net::PeerIndex peer, std::string_view text, net::ChatChannel channel) { return chat[peer]->post(text, channel, now); }
    // One fake millisecond per round; every peer drains its inbox through the service.
    void run(std::uint64_t rounds) {
        for (std::uint64_t i = 0; i < rounds; ++i, ++now, network.round = now)
            for (std::size_t peer = 0; peer < chat.size(); ++peer)
                while (auto frame = transports[peer]->poll())
                    if (net::MatchChatService::handles(frame->frame.front())) static_cast<void>(chat[peer]->receive(*frame, now));
    }
};
std::vector<std::string> texts(const net::MatchChatService& service) {
    std::vector<std::string> out;
    for (const auto& line : service.log()) out.push_back(std::to_string(line.sequence) + ":" + std::to_string(line.sender) + ":" + line.text);
    return out;
}

void ordering_across_senders() {
    Room room(4);
    // Three guests and the host talk at once, on different channels; the host's stamp is the one order.
    for (int round = 0; round < 6; ++round) {
        for (net::PeerIndex sender : {3U, 1U, 2U, 0U}) {
            room.say(sender, "m" + std::to_string(round) + "-" + std::to_string(sender), net::ChatChannel::all);
            room.run(1);
        }
        room.run(2'500); // stay under the rate cap
    }
    room.run(20);
    const auto reference = texts(*room.chat[0]);
    expect(reference.size() == 24, "every message was stamped once");
    for (std::size_t peer = 1; peer < 4; ++peer)
        expect(texts(*room.chat[peer]) == reference, "peer " + std::to_string(peer) + " sees the host's order");
    for (std::size_t i = 0; i < reference.size(); ++i)
        expect(room.chat[0]->log()[i].sequence == i + 1, "sequence is contiguous from 1");
}

void allies_tag_and_visibility() {
    Room room(4, true); // peer 3 is a bystander
    room.say(1, "for my team", net::ChatChannel::allies);
    room.run(10);
    for (std::size_t peer = 0; peer < 4; ++peer)
        expect(room.chat[peer]->log().size() == 1 && room.chat[peer]->log().front().channel == net::ChatChannel::allies,
            "the ALLIES tag travels to every peer (privacy is presentation)");
    const auto& line = room.chat[0]->log().front();
    expect(room.chat[0]->visible_to(line, 0), "teammate sees ALLIES");
    expect(room.chat[1]->visible_to(line, 1), "sender sees own ALLIES");
    expect(!room.chat[2]->visible_to(line, 2), "enemy hides ALLIES");
    expect(!room.chat[3]->visible_to(line, 3), "bystander hides ALLIES");
    room.say(2, "hello all", net::ChatChannel::all);
    room.run(10);
    for (net::PeerIndex viewer = 0; viewer < 4; ++viewer)
        expect(room.chat[viewer]->visible_to(room.chat[viewer]->log().back(), viewer), "ALL is visible to everyone");
    // Alliance changes follow the live source (GC relations change).
    Everyone everyone;
    room.chat[2]->set_alliance(&everyone);
    expect(room.chat[2]->visible_to(line, 2), "a new alliance shows earlier ALLIES lines");
}

void spectator_allies_rejected() {
    Room room(4, true);
    expect(room.say(3, "secret", net::ChatChannel::allies) == net::ChatPostResult::not_allowed,
        "the bystander's own client refuses ALLIES");
    // A modified client skips that check; the host refuses and never relays it.
    std::vector<std::uint8_t> forged{net::match_chat_request_kind, 1, 6, 0, 's', 'e', 'c', 'r', 'e', 't'};
    require(room.transports[3]->send(0, forged));
    room.run(10);
    expect(room.chat[0]->refused_requests() == 1, "host counts the refused request");
    for (std::size_t peer = 0; peer < 3; ++peer) expect(room.chat[peer]->log().empty(), "ALLIES from a bystander is never relayed");
    expect(room.say(3, "hi", net::ChatChannel::all) == net::ChatPostResult::sent, "bystander may chat to ALL");
    room.run(10);
    expect(room.chat[1]->log().size() == 1 && room.chat[1]->log().front().sender == 3, "ALL from a bystander is relayed");
}

void limits() {
    Room room(3);
    expect(room.say(1, "a", net::ChatChannel::all) == net::ChatPostResult::sent, "first send");
    for (int i = 1; i < 4; ++i) { room.run(10); room.say(1, "b", net::ChatChannel::all); }
    room.run(10);
    expect(room.say(1, "over", net::ChatChannel::all) == net::ChatPostResult::rate_limited, "5th in the window is dropped locally");
    room.run(2'000);
    expect(room.say(1, "later", net::ChatChannel::all) == net::ChatPostResult::sent, "the window reopens");
    expect(room.say(1, "   ", net::ChatChannel::all) == net::ChatPostResult::empty, "blank text is dropped");
    expect(room.say(1, std::string(129, 'x'), net::ChatChannel::all) == net::ChatPostResult::too_long, "129 characters is too long");
    expect(room.say(1, std::string(128, 'x'), net::ChatChannel::all) == net::ChatPostResult::sent, "128 characters is allowed");
    room.run(2'500);
    std::string wide;
    for (int i = 0; i < 128; ++i) wide += "\xC3\xA9"; // 128 two-byte characters
    expect(room.say(1, wide, net::ChatChannel::all) == net::ChatPostResult::sent, "the cap counts characters, not bytes");
    // A modified client ignores the local cap: the host drops, nobody is disconnected and no frame loops back.
    room.run(10);
    const auto before = room.chat[0]->log().size();
    for (int i = 0; i < 10; ++i) {
        std::vector<std::uint8_t> frame{net::match_chat_request_kind, 0, 1, 0, 'z'};
        require(room.transports[2]->send(0, frame));
    }
    room.run(10);
    expect(room.chat[0]->log().size() == before + net::match_chat_messages_per_window, "the host caps a flooding sender per window");
    expect(room.chat[0]->refused_requests() == 10 - net::match_chat_messages_per_window, "excess is counted, not relayed");
    expect(room.network.open[2] && room.network.open[0], "over-limit never closes a link");
    // Malformed frames are counted and change nothing.
    const auto size = room.chat[0]->log().size();
    net::Received bad{2, {net::match_chat_request_kind, 0, 9, 0, 'x'}};
    expect(static_cast<bool>(room.chat[0]->receive(bad, 99'000)), "a wrong length is swallowed");
    net::Received control{2, {net::match_chat_request_kind, 0, 2, 0, 'o', 7}};
    expect(static_cast<bool>(room.chat[0]->receive(control, 99'000)), "a control character is swallowed");
    expect(room.chat[0]->log().size() == size, "refused frames add nothing");
}

void refused_frames_and_failed_fetch() {
    Room room(3);
    room.chat[0]->set_roles({net::ChatRole::player});
    const net::Received unknown{2, {net::match_chat_request_kind, 1, 1, 0, 'x'}};
    require(room.chat[0]->receive(unknown, 0));
    expect(room.chat[0]->refused_requests() == 1 && room.chat[0]->log().empty(), "unknown role cannot send ALLIES");
    const net::Received unauthorized{2, {net::match_chat_line_kind}};
    require(room.chat[1]->receive(unauthorized, 0));
    expect(room.chat[1]->refused_requests() == 1, "unauthorized line is counted");
    // A valid live line past the gap tries a fetch while the guest link is closed.
    room.network.open[0] = false;
    const net::Received gap{0, {net::match_chat_line_kind, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 'x'}};
    require(room.chat[1]->receive(gap, 0));
    expect(room.chat[1]->refused_requests() == 2 && room.chat[1]->next_expected_sequence() == 1,
        "failed fetch is counted and leaves the gap pending");
    room.network.open[0] = true;
    require(room.chat[1]->receive(gap, 1));
    expect(room.chat[1]->refused_requests() == 2, "the same live line can retry the failed fetch");
}

void history_gap_recovery_after_reconnect() {
    Room room(3);
    room.say(0, "one", net::ChatChannel::all);
    room.run(10);
    expect(room.chat[2]->log().size() == 1, "peer 2 saw line 1");
    // Peer 2's stream breaks: lines 2..4 are lost to it (a closed or full pair).
    room.network.open[2] = false;
    for (int i = 2; i <= 4; ++i) { room.say(0, "line" + std::to_string(i), net::ChatChannel::all); room.run(600); }
    room.network.open[2] = true;
    room.run(200); // let the host's four-message rate window expire
    // A live line after the break shows the gap; the service fetches the missing lines and keeps order, without duplicates.
    expect(room.say(0, "five", net::ChatChannel::all) == net::ChatPostResult::sent, "the gap-triggering line is sent");
    room.run(30);
    expect(texts(*room.chat[2]) == texts(*room.chat[0]), "the reconnected peer recovered the missing lines in order");
    expect(room.chat[2]->lost_lines() == 0, "nothing was lost");
    // A reconnecting peer with no live traffic asks explicitly.
    room.network.open[1] = false;
    room.run(600);
    room.say(0, "six", net::ChatChannel::all);
    room.run(3);
    room.network.open[1] = true;
    require(room.chat[1]->request_catch_up());
    room.run(30);
    expect(texts(*room.chat[1]) == texts(*room.chat[0]), "an explicit catch-up fills the tail");
    // History is bounded: a peer away longer than the bound recovers the newest lines and is told how many were lost.
    const auto seen_by_two = room.chat[2]->next_expected_sequence();
    room.network.open[2] = false;
    for (std::size_t i = 0; i < net::match_chat_history_limit + 10; ++i) {
        room.say(0, "x" + std::to_string(i), net::ChatChannel::all);
        room.run(600);
    }
    room.network.open[2] = true;
    require(room.chat[2]->request_catch_up());
    room.run(30);
    const auto newest = room.chat[0]->log().back().sequence;
    expect(room.chat[0]->log().size() == net::match_chat_history_limit, "host history is bounded");
    expect(room.chat[2]->lost_lines() == newest - net::match_chat_history_limit + 1 - seen_by_two,
        "lines older than the host history are reported as lost, exactly");
    expect(room.chat[2]->log().back().sequence == newest, "the newest line is current");
}

void pump_all(std::vector<std::unique_ptr<FakeTransport>>& transports, FakeNetwork& network, Room& room, std::uint64_t rounds) {
    for (std::uint64_t i = 0; i < rounds; ++i, ++network.round, ++room.now)
        for (std::uint32_t peer = 0; peer < transports.size(); ++peer)
            while (auto frame = transports[peer]->poll())
                if (net::MatchChatService::handles(frame->frame.front())) static_cast<void>(room.chat[peer]->receive(*frame, room.now));
}
void survives_galaxy_battle_galaxy_handoff() {
    // The match owns one service; each session (galaxy, child battle, galaxy) brings its own transport over the same peers.
    Room room(3);
    room.say(0, "in the galaxy", net::ChatChannel::all);
    room.run(10);
    for (auto& service : room.chat) service->unbind(); // the galaxy session ends; the battle's is not up yet
    room.say(0, "between sessions", net::ChatChannel::all); // host keeps stamping with nobody to send to
    room.run(3);
    FakeNetwork battle(3);
    std::vector<std::unique_ptr<FakeTransport>> battle_transports;
    for (std::uint32_t peer = 0; peer < 3; ++peer) {
        battle_transports.push_back(std::make_unique<FakeTransport>(battle, peer));
        room.chat[peer]->bind(*battle_transports.back());
    }
    room.say(2, "hello from the battle", net::ChatChannel::all); // guest request on the new transport
    pump_all(battle_transports, battle, room, 20);
    for (std::uint32_t peer = 1; peer < 3; ++peer) require(room.chat[peer]->request_catch_up());
    pump_all(battle_transports, battle, room, 40);
    expect(texts(*room.chat[1]) == texts(*room.chat[0]) && texts(*room.chat[2]) == texts(*room.chat[0]),
        "after the handoff every peer has the same log, including the line posted between sessions");
    expect(room.chat[0]->log().size() == 3 && room.chat[0]->log().back().sequence == 3, "the sequence continued across the handoff");
    // And back to a galaxy transport.
    for (auto& service : room.chat) service->unbind();
    FakeNetwork galaxy(3);
    std::vector<std::unique_ptr<FakeTransport>> galaxy_transports;
    for (std::uint32_t peer = 0; peer < 3; ++peer) {
        galaxy_transports.push_back(std::make_unique<FakeTransport>(galaxy, peer));
        room.chat[peer]->bind(*galaxy_transports.back());
    }
    room.now += 2'500;
    room.say(0, "back in the galaxy", net::ChatChannel::all);
    pump_all(galaxy_transports, galaxy, room, 20);
    expect(texts(*room.chat[1]) == texts(*room.chat[0]) && room.chat[1]->log().size() == 4, "the second handoff keeps one continuous log");
}

// Chat frames share a stream with the sealed input but never enter it: two runs of the same lockstep match, one with
// heavy chat traffic through the session's message handler, finish with identical state, inputs and executed commands.
class Adapter final : public net::SessionAdapter {
public:
    std::uint64_t tick{};
    std::vector<std::uint8_t> history;
    std::vector<net::SeatInput> executed;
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
        for (const auto& input : commands) { executed.push_back(input); history.insert(history.end(), input.bytes.begin(), input.bytes.end()); }
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<std::vector<std::uint8_t>> canonical_input() const override { return eawr::core::Result<std::vector<std::uint8_t>>::success({}); }
    eawr::core::Result<net::CompletedTick> step() override { ++tick; return eawr::core::Result<net::CompletedTick>::success({tick, state_hash()}); }
    bool is_departure(const net::SeatInput&) const override { return false; }
};

struct MatchOutcome { std::vector<std::string> hashes; std::vector<std::vector<std::uint8_t>> histories; std::size_t chat_lines{}; std::vector<std::array<std::uint64_t, 3>> progress; std::uint64_t refused{}; };
MatchOutcome run_match(bool with_chat, bool malformed = false) {
    constexpr std::uint32_t peers = 3;
    FakeNetwork network(peers);
    std::array<Adapter, peers> adapters;
    std::vector<std::unique_ptr<FakeTransport>> transports;
    std::vector<net::LockstepSession> sessions;
    std::vector<std::unique_ptr<net::MatchChatService>> chat;
    const std::vector<net::PeerSeat> seats{{{1}, true}, {{2}, true}, {{3}, true}};
    std::uint64_t clock{};
    for (std::uint32_t peer = 0; peer < peers; ++peer) {
        net::SessionOptions options; options.final_tick_count = 40; options.completeness_timeout_ms = 500;
        transports.push_back(std::make_unique<FakeTransport>(network, peer));
        sessions.push_back(require(net::LockstepSession::create(adapters[peer], *transports.back(), seats, options)));
        chat.push_back(std::make_unique<net::MatchChatService>(net::MatchChatOptions{peer, 0, {}, {}}));
        chat.back()->bind(*transports.back());
        auto* service = chat.back().get();
        sessions.back().set_message_handler([service, &clock](net::Received received) {
            if (net::MatchChatService::handles(received.frame.front())) return service->receive(received, clock);
            return eawr::core::Result<void>::success();
        });
        require(sessions.back().submit([peer](auto) { return eawr::core::Result<std::vector<std::uint8_t>>::success({static_cast<std::uint8_t>(peer + 1)}); }));
    }
    MatchOutcome out;
    if (malformed) require(transports[0]->send(1, std::vector<std::uint8_t>{net::match_chat_line_kind}));
    for (std::uint64_t round = 0; round < 800; ++round) {
        network.round = round; clock = round * 1'000;
        if (with_chat && round % 3 == 0) chat[round / 3 % peers]->post("chatter " + std::to_string(round), net::ChatChannel::all, clock);
        for (std::uint32_t peer = 0; peer < peers; ++peer) require(sessions[peer].pump(round));
        out.progress.push_back({adapters[0].tick, adapters[1].tick, adapters[2].tick});
        if (adapters[0].tick == 40 && adapters[1].tick == 40 && adapters[2].tick == 40) break;
    }
    out.refused = chat[1]->refused_requests();
    for (const auto& adapter : adapters) { out.hashes.push_back(adapter.state_hash()); out.histories.push_back(adapter.history); }
    out.chat_lines = chat[0]->log().size();
    for (const auto& adapter : adapters) expect(adapter.tick == 40, "the lockstep run finished");
    return out;
}

void chat_never_changes_the_simulation() {
    const auto quiet = run_match(false);
    const auto loud = run_match(true);
    const auto bad = run_match(false, true);
    expect(quiet.chat_lines == 0 && loud.chat_lines > 3, "the loud run carried chat, the quiet one none");
    expect(quiet.hashes == loud.hashes, "identical sim hashes with and without chat");
    expect(quiet.progress == loud.progress, "identical per-round tick progress with chat");
    expect(bad.refused == 1 && bad.hashes == quiet.hashes && bad.progress == quiet.progress, "malformed chat is counted and the match continues");
    expect(quiet.histories == loud.histories, "identical executed inputs with and without chat");
    expect(quiet.hashes[0] == quiet.hashes[1] && quiet.hashes[1] == quiet.hashes[2], "all peers agree");
}
} // namespace

int main() {
    try {
        ordering_across_senders();
        allies_tag_and_visibility();
        spectator_allies_rejected();
        limits();
        refused_frames_and_failed_fetch();
        history_gap_recovery_after_reconnect();
        survives_galaxy_battle_galaxy_handoff();
        chat_never_changes_the_simulation();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    if (checker.failures == 0) std::cout << "Match chat service contracts passed\n";
    return checker.finish();
}
