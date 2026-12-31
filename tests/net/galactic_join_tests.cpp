#include "eawr/net/galactic_join.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/net/match_chat.hpp"
#include "eawr/net/match_ping.hpp"

#include <functional>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Hot join C3: the messages for a new person on a free seat. A frame either decodes to exactly what was sent or is refused.
namespace {
namespace net = eawr::net;
unsigned failures{};
void expect(const bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}
net::RejoinNonce key(const std::uint8_t fill) { net::RejoinNonce value{}; value.fill(fill); return value; }
using Bytes = std::vector<std::uint8_t>;

template <class Decode> void refuses_damage(const Bytes& good, const Decode& decode, const std::string& what) {
    expect(static_cast<bool>(decode(good)), what + ": the frame itself decodes");
    for (std::size_t size = 0; size < good.size(); ++size)
        expect(!decode(std::span(good).first(size)), what + ": cut to " + std::to_string(size) + " bytes is refused");
    auto longer = good; longer.push_back(0);
    expect(!decode(longer), what + ": a trailing byte is refused");
    auto other = good; other.front() = 98;
    expect(!decode(other), what + ": another kind is refused");
}

net::GalacticSeatHandover handover() { return {7, 1234, 2, {3}, true, "newcomer-nova", "Nova", 5, key(9), 3}; }
net::GalacticSeatEntry entry() {
    net::GalacticSeatEntry value;
    value.epoch = 7; value.self = 2; value.room_slots = 6; value.match_identity.fill(1); value.lineage.fill(2); value.input_delay = 3;
    value.rows = {{0, {1}, "host", "Host", 0, false, key(1)}, {4, {2}, "away-player", "Away", 1, true, key(2)},
        {2, {3}, "newcomer-nova", "Nova", 5, false, {}, 2}, {1, {4}, "", "Gone", 3, true, {}}};
    return value;
}

void kinds() {
    for (unsigned kind = 0; kind < 256; ++kind) {
        const bool recovery = (kind >= 90 && kind <= 98) || (kind >= 111 && kind <= 115);
        expect(net::galactic_recovery_kind(static_cast<std::uint8_t>(kind)) == recovery, "kind " + std::to_string(kind) + " goes to the right handler");
        // The lobby's and the match's other messages travel on the same streams.
        const bool other = kind == net::lobby_mod_prompt_kind || net::MatchPingService::handles(static_cast<std::uint8_t>(kind))
            || net::MatchChatService::handles(static_cast<std::uint8_t>(kind));
        expect(!(recovery && other), "kind " + std::to_string(kind) + " has one meaning");
    }
}
void handovers() {
    const auto sent = handover();
    const auto bytes = net::encode_galactic_seat_handover(sent);
    expect(static_cast<bool>(bytes), "a handover encodes");
    if (!bytes) return;
    const auto got = net::decode_galactic_seat_handover(bytes.value());
    expect(got && got.value().epoch == 7 && got.value().tick == 1234 && got.value().peer == 2 && got.value().seat == eawr::sim::SeatId{3} && got.value().take
        && got.value().identity == sent.identity && got.value().name == sent.name && got.value().colour == 5 && got.value().key == sent.key && got.value().player == 3, "a handover survives the wire");
    refuses_damage(bytes.value(), net::decode_galactic_seat_handover, "handover");
    const std::vector<std::pair<std::string, std::function<void(net::GalacticSeatHandover&)>>> bad{
        {"the epoch every pair has", [](auto& row) { row.epoch = net::galactic_pair_epoch; }},
        {"an epoch past the limit", [](auto& row) { row.epoch = net::max_handover_epoch + 1; }},
        {"the host's seat", [](auto& row) { row.peer = 0; }},
        {"a peer outside every match", [](auto& row) { row.peer = net::max_match_seats; }},
        {"no logical seat", [](auto& row) { row.seat = {}; }},
        {"a take without a key", [](auto& row) { row.key = {}; }},
        {"a question that carries a key", [](auto& row) { row.take = false; }},
        {"an identity with a space", [](auto& row) { row.identity = "a b"; }},
        {"an identity that is too long", [](auto& row) { row.identity = std::string(32, 'x'); }},
        {"no name", [](auto& row) { row.name.clear(); }},
        {"a name with a line break", [](auto& row) { row.name = "a\nb"; }},
        {"a name that is too long", [](auto& row) { row.name = std::string(65, 'x'); }}};
    for (const auto& [what, damage] : bad) {
        auto row = handover(); damage(row);
        expect(!net::encode_galactic_seat_handover(row), "refused: " + what);
    }
    auto flag = bytes.value(); flag[22] = 2; // the take flag
    expect(!net::decode_galactic_seat_handover(flag), "refused: a take flag that is neither yes nor no");
}
void answers_and_ends() {
    const auto answer = net::encode_galactic_seat_answer({7, 2, true, net::GalacticSeatRefusal::seat_taken});
    expect(static_cast<bool>(answer), "an answer encodes");
    if (answer) {
        const auto got = net::decode_galactic_seat_answer(answer.value());
        expect(got && got.value().epoch == 7 && got.value().peer == 2 && got.value().take && got.value().refusal == net::GalacticSeatRefusal::seat_taken, "an answer survives the wire");
        refuses_damage(answer.value(), net::decode_galactic_seat_answer, "answer");
        auto unknown = answer.value(); unknown.back() = static_cast<std::uint8_t>(net::GalacticSeatRefusal::count);
        expect(!net::decode_galactic_seat_answer(unknown), "refused: an unknown reason");
    }
    const auto end = net::encode_galactic_seat_end({7, 2, net::GalacticSeatRefusal::cancelled});
    expect(static_cast<bool>(end), "an end encodes");
    if (end) {
        const auto got = net::decode_galactic_seat_end(end.value());
        expect(got && got.value().epoch == 7 && got.value().peer == 2 && got.value().reason == net::GalacticSeatRefusal::cancelled, "an end survives the wire");
        refuses_damage(end.value(), net::decode_galactic_seat_end, "end");
    }
    const auto came_in = net::encode_galactic_seat_end({7, 2, net::GalacticSeatRefusal::none});
    expect(came_in && net::decode_galactic_seat_end(came_in.value()) && net::decode_galactic_seat_end(came_in.value()).value().reason == net::GalacticSeatRefusal::none,
        "an entry that was completed survives the wire");
    std::set<std::string> words;
    for (unsigned value = 0; value < static_cast<unsigned>(net::GalacticSeatRefusal::count); ++value)
        words.insert(std::string(net::galactic_seat_refusal_reason(static_cast<net::GalacticSeatRefusal>(value))));
    expect(words.size() == static_cast<std::size_t>(net::GalacticSeatRefusal::count), "every refusal has its own word");
}
void entries() {
    const auto sent = entry();
    const auto bytes = net::encode_galactic_seat_entry(sent);
    expect(static_cast<bool>(bytes), "an entry encodes");
    if (!bytes) return;
    const auto got = net::decode_galactic_seat_entry(bytes.value());
    expect(got && got.value().rows.size() == 4 && got.value().self == 2 && got.value().room_slots == 6 && got.value().rows[2].player == 2 && got.value().rows[3].player == 0 && got.value().lineage == sent.lineage
        && got.value().match_identity == sent.match_identity && got.value().rows[1].slot == 4 && got.value().rows[1].away && got.value().rows[1].key == key(2)
        && got.value().rows[3].identity.empty() && got.value().rows[2].name == "Nova", "an entry survives the wire");
    refuses_damage(bytes.value(), net::decode_galactic_seat_entry, "entry");
    const std::vector<std::pair<std::string, std::function<void(net::GalacticSeatEntry&)>>> bad{
        {"the host as the new person", [](auto& row) { row.self = 0; }},
        {"a new person outside the table", [](auto& row) { row.self = 4; }},
        {"more seats than room slots", [](auto& row) { row.room_slots = 3; }},
        {"a slot outside the room", [](auto& row) { row.rows[1].slot = 6; }},
        {"a slot twice", [](auto& row) { row.rows[1].slot = 1; }},
        {"a seat twice", [](auto& row) { row.rows[1].seat = {1}; }},
        {"a person twice", [](auto& row) { row.rows[1].identity = "host"; }},
        {"a key twice", [](auto& row) { row.rows[1].key = key(1); }},
        {"a person without a key", [](auto& row) { row.rows[1].key = {}; }},
        {"a key for nobody", [](auto& row) { row.rows[3].key = key(3); }},
        {"a key for the new person itself", [](auto& row) { row.rows[2].key = key(3); }},
        {"a seat in play without a person", [](auto& row) { row.rows[3].away = false; }},
        {"a host who is away", [](auto& row) { row.rows[0].away = true; }},
        {"a host in another slot", [](auto& row) { row.rows[0].slot = 3; }},
        {"no match identity", [](auto& row) { row.match_identity = {}; }},
        {"no lineage", [](auto& row) { row.lineage = {}; }}};
    for (const auto& [what, damage] : bad) {
        auto row = entry(); damage(row);
        expect(!net::encode_galactic_seat_entry(row) && !net::galactic_entry_keys(row), "refused: " + what);
    }
    const auto keys = net::galactic_entry_keys(sent);
    expect(static_cast<bool>(keys), "an entry gives the transport its keys");
    if (!keys) return;
    const auto& value = keys.value();
    expect(value.pair_epoch == 7 && value.auth.epoch == net::galactic_pair_epoch && value.auth.match_identity == sent.match_identity, "with both epochs");
    expect(value.identities == std::vector<std::string>({"host", "", "newcomer-nova", "", "away-player", ""}), "the names are listed by room slot");
    expect(value.auth.seat_tokens.size() == 6 && value.auth.seat_tokens[0] == key(1) && value.auth.seat_tokens[4] == key(2)
        && net::valid_reconnect_tokens(value.auth.seat_tokens, 2, 6), "so are the keys, with a filler where nobody is");
}
} // namespace

int main() {
    kinds();
    handovers();
    answers_and_ends();
    entries();
    if (failures == 0) std::cout << "galactic join messages: ok\n";
    return failures == 0 ? 0 : 1;
}
