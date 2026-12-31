// Contracts of seat claims (hot join C2, src/net/relay_claim.hpp): a new person takes a seat of a started match.
// Part A drives RoomService and the real Directory with a fake sink and clock. Part B runs both clients against the TLS server.

#include "relay_room_fixture.hpp"
#include "relay_claim.hpp"

#include <array>

namespace {
using namespace relay_room_test;

ClaimRequest person(const std::string& room, const std::string& identity) {
    ClaimRequest c; c.room = room; c.identity = identity; c.name = "Newcomer"; c.build = "build-hash"; c.content = "content-tag"; c.faction = 1; return c;
}
// What the host offers in these tests: a seat a player left, a place beside players and the computer's faction.
const std::vector<SeatOffer> on_offer{{1, "REBEL", SeatOfferKind::free_seat}, {2, "EMPIRE", SeatOfferKind::beside_players}, {3, "UNDERWORLD", SeatOfferKind::computer}};
const SeatOfferList listing{"Outer Rim", "build-hash", "content-tag", on_offer};
Bytes allow_message(bool on, std::uint32_t seats, const std::vector<SeatOffer>& offers = on_offer) { return claim_allow_message(on, seats, {listing.campaign, listing.build, listing.content, offers}); }
Bytes yes_message(std::uint32_t number, std::uint32_t seat) { return claim_numbers_message(Kind::claim_answer, {number, 1, seat, 0}); }
Bytes no_message(std::uint32_t number, unsigned reason = claim_refused) { return claim_numbers_message(Kind::claim_answer, {number, 0, 0, reason}); }
ClaimResult result_of(const Bytes& bytes) {
    expect(kind_of(bytes) == Kind::claim_result, "Claim result kind");
    const auto result = parse_claim_result(Reader{std::span(bytes).subspan(2)});
    expect(result.has_value(), "Claim result layout"); return *result;
}
std::array<std::uint32_t, 3> closed_of(const Bytes& bytes) {
    Reader reader{std::span(bytes).subspan(2)}; const std::array<std::uint32_t, 3> v{reader.u32(), reader.u32(), reader.u32()};
    expect(kind_of(bytes) == Kind::claim_closed && reader.done(), "Claim closed layout"); return v;
}
using Closed = std::array<std::uint32_t, 3>;

// A started match: the host and two guests (seats 1 and 2) of `capacity`, open to newcomers.
struct Match {
    World w;
    Host h;
    Guest a, b;
    explicit Match(std::uint32_t capacity = 5, const std::string& password = {}, bool open = true, RoomOptions options = {}) : w(options) {
        h = w.host(capacity, password);
        a = w.member(h, "Guest1", "peer-1"); b = w.member(h, "Guest2", "peer-2");
        w.send(h.conn, h.prefix, message(Kind::room_lock));
        if (open) allow(true, capacity - 1);
    }
    void allow(bool on, std::uint32_t seats, const std::vector<SeatOffer>& offers = on_offer) {
        w.send(h.conn, h.prefix, allow_message(on, seats, offers));
        expect(got(w.sink.take(h.conn, Kind::claim_allowed)) == claim_numbers_message(Kind::claim_allowed, {on ? 1U : 0U, seats}), "The relay confirms what the host allows");
    }
    std::uint64_t ask(const ClaimRequest& c, std::string prefix = {}) {
        if (prefix.empty()) prefix = w.fresh_prefix();
        const auto id = w.add(prefix);
        w.rooms->claim(id, prefix, claim_seat_message(c), w.now);
        return id;
    }
    std::uint64_t ask(const std::string& identity) { return ask(person(h.room, identity)); }
    // The newest frame of this kind the host got; older ones nobody looked at are dropped.
    Bytes newest(Kind kind) {
        auto frame = got(w.sink.take(h.conn, kind));
        while (auto later = w.sink.take(h.conn, kind)) frame = std::move(*later);
        return frame;
    }
    SeatClaimNotice notice() {
        const auto frame = newest(Kind::claim_notice);
        const auto parsed = parse_claim_notice(Reader{std::span(frame).subspan(2)});
        expect(parsed.has_value(), "Claim notice layout"); return *parsed;
    }
    std::vector<SeatOffer> offered(std::uint64_t id) {
        expect(w.sink.closed.contains(id) && kind_of(w.sink.closed.at(id)) == Kind::claim_offers, "The relay says what can be played and closes");
        Reader reader{std::span(w.sink.closed.at(id)).subspan(2)};
        expect(reader.u32() == claim_version, "Offer list version");
        const auto offers = parse_offers(reader);
        expect(offers && reader.done() && offers->campaign == listing.campaign && offers->build == listing.build
            && offers->content == listing.content, "Offer list layout"); return offers->rows;
    }
    bool parked(std::uint64_t id) { return w.sink.take(id, Kind::claim_parked).has_value(); }
    unsigned refused(std::uint64_t id) {
        expect(w.sink.closed.contains(id) && !w.sink.failed.contains(id), "The claim was refused with a result");
        const auto result = result_of(w.sink.closed.at(id)); expect(result.reason != 0, "The result is a refusal"); return result.reason;
    }
    SeatClaimGrant granted(std::uint64_t id) {
        expect(w.sink.closed.contains(id), "The claim was answered");
        const auto result = result_of(w.sink.closed.at(id)); expect(result.reason == 0, "The result is a seat"); return result.grant;
    }
    Closed closed() { return closed_of(newest(Kind::claim_closed)); }
    void answer(const Bytes& bytes) { w.send(h.conn, h.prefix, bytes); w.reap(); }
    SeatClaimGrant take(const std::string& identity, std::uint32_t seat) {
        const auto id = ask(identity); expect(parked(id), "The claim waits for the host");
        const auto n = notice(); answer(yes_message(n.number, seat));
        const auto grant = granted(id);
        expect(closed() == Closed{n.number, 0, seat}, "The host hears that the seat was handed over");
        return grant;
    }
    std::optional<Attached> attach(const SeatClaimGrant& grant, const std::string& identity, std::uint64_t* conn = nullptr) {
        const auto prefix = w.fresh_prefix(); const auto id = w.add(prefix); if (conn) *conn = id;
        w.send(id, prefix, attach_request(Kind::room_reattach, grant.room, grant.capability, identity)); w.settle_all();
        if (auto frame = w.sink.take(id, Kind::room_attached)) return attached_of(*frame);
        return {};
    }
    std::pair<std::uint32_t, std::string> seat(std::uint32_t index) { return w.roster(h.conn).slots[index]; }
    void drop(const Guest& g) { w.rooms->disconnect(g.conn, w.now); }
};
constexpr std::uint32_t vacant = 0, attached = 2, held = 3, left = 4;

void a_newcomer_takes_a_left_seat() {
    Match m; auto& w = m.w;
    w.send(m.a.conn, m.a.prefix, message(Kind::room_leave)); w.reap();
    expect(m.seat(1) == std::pair<std::uint32_t, std::string>{left, "peer-1"}, "A player left");
    auto c = person(m.h.room, "peer-new"); c.faction = 2; c.kind = SeatOfferKind::beside_players;
    const auto id = m.ask(c);
    expect(got(w.sink.take(id, Kind::claim_parked)) == claim_numbers_message(Kind::claim_parked, {60000}), "The newcomer hears how long the host has");
    const auto n = m.notice();
    expect(n.number == 1 && n.identity == "peer-new" && n.name == "Newcomer" && n.build == "build-hash" && n.content == "content-tag" && n.faction == 2 && n.kind == SeatOfferKind::beside_players,
        "The host hears who asks, with which game, for which faction");
    expect(m.seat(1).first == left && w.rooms->claims() == 1 && !w.sink.closed.contains(id), "Nothing moves before the host answers");
    for (const auto& guest : {m.b}) expect(w.sink.count(guest.conn, Kind::claim_notice) == 0, "The other players are not asked");
    const auto before = w.rooms->totals();
    m.answer(yes_message(n.number, 1));
    expect(w.sink.count(m.h.conn, Kind::claim_closed) == 1, "The host hears of the end once");
    const auto grant = m.granted(id);
    expect(grant.room == m.h.room && grant.seat == 1 && code_valid(grant.capability) && grant.capability != m.a.attached.capability, "A fresh capability for the seat");
    expect(m.closed() == Closed{1, 0, 1} && w.rooms->claims() == 0, "The claim is over");
    expect(m.seat(1) == std::pair<std::uint32_t, std::string>{held, "peer-new"} && w.roster(m.b.conn).slots[1].second == "peer-new",
        "Every player sees the new identity on the seat");
    std::uint64_t conn{};
    const auto in = m.attach(grant, "peer-new", &conn);
    expect(in && in->slot == 1 && in->capability == grant.capability && !in->turn.username.empty(), "The newcomer attaches with relay credentials of its own");
    expect(w.roster(conn).state == 1 && w.roster(conn).slots[2].second == "peer-2" && m.seat(1).first == attached, "It is in the locked room");
    w.send(conn, "x", signal_request(2, {1, 2, 3}));
    expect(forwarded_of(got(w.sink.take(m.b.conn, Kind::room_forwarded))).identity == "peer-new", "Its signals carry the new identity");
    const auto after = w.rooms->totals();
    expect(after.joins == before.joins + 1 && after.reconnects == before.reconnects && after.rooms == before.rooms && after.matches == before.matches,
        "A newcomer is a join in the statistics, not a reconnect");
    // From here on it is a player like any other: it drops, is held and comes back.
    w.rooms->disconnect(conn, w.now); w.tick(400s);
    expect(m.seat(1).first == held, "Its seat is held for it while others play");
    expect(m.attach(grant, "peer-new").has_value() && w.rooms->totals().reconnects == before.reconnects + 1, "Its return is a reconnect");
}

void the_former_player_is_out() {
    Match m; auto& w = m.w;
    m.drop(m.a);
    expect(m.seat(1).first == held, "The seat waits for its player");
    const auto grant = m.take("peer-new", 1);
    expect(std::count(w.sink.revoked.begin(), w.sink.revoked.end(), m.a.attached.turn.username) == 1, "The former player's relay credentials are revoked");
    const auto old = w.add(m.a.prefix);
    w.send(old, m.a.prefix, attach_request(Kind::room_reattach, m.h.room, m.a.attached.capability, "peer-1"));
    expect(w.failure_of(old) == room_capability, "The former player's capability is dead before the newcomer is even there");
    const auto mixed = w.add(m.a.prefix);
    w.send(mixed, m.a.prefix, attach_request(Kind::room_reattach, m.h.room, m.a.attached.capability, "peer-new"));
    expect(w.failure_of(mixed) == room_capability, "Also under the new identity");
    const auto stolen = w.add(m.a.prefix);
    w.send(stolen, m.a.prefix, attach_request(Kind::room_reattach, m.h.room, grant.capability, "peer-1"));
    expect(w.failure_of(stolen) == room_capability, "And the new capability is worth nothing under another identity");
    // What the players still send to the seat goes nowhere until the newcomer is attached.
    const auto dropped = w.rooms->dropped_signals();
    w.send(m.b.conn, m.b.prefix, signal_request(1, {7}));
    expect(w.rooms->dropped_signals() == dropped + 1, "A signal to the seat is dropped meanwhile");
    std::uint64_t conn{}; expect(m.attach(grant, "peer-new", &conn).has_value() && w.sink.count(conn, Kind::room_forwarded) == 0, "The newcomer never sees it");
    // The former player may ask again as a new person.
    expect(m.parked(m.ask("peer-1-again")), "Somebody who lost the seat can ask for another");
}

void only_free_seats_move() {
    Match m; auto& w = m.w;
    auto refuse_seat = [&](std::uint32_t seat, const std::string& identity, const char* reason) {
        const auto id = m.ask(identity); const auto n = m.notice();
        m.answer(yes_message(n.number, seat));
        expect(m.refused(id) == claim_seat_taken && m.closed() == Closed{n.number, claim_seat_taken, 0}, reason);
    };
    refuse_seat(1, "peer-x1", "A seat somebody is attached to is taken");
    // The former player comes back while the host still thinks: the return wins.
    m.drop(m.a);
    const auto id = m.ask("peer-x2"); const auto n = m.notice();
    w.sink.manual = true;
    const auto back = w.add(m.a.prefix);
    w.send(back, m.a.prefix, attach_request(Kind::room_reattach, m.h.room, m.a.attached.capability, "peer-1"));
    m.answer(yes_message(n.number, 1));
    expect(m.refused(id) == claim_seat_taken, "Also while the return is still attaching");
    w.sink.manual = false; w.settle_all();
    expect(w.sink.take(back, Kind::room_attached).has_value() && m.seat(1) == std::pair<std::uint32_t, std::string>{attached, "peer-1"}, "The returning player has the seat");
    expect(m.take("peer-new", 3).seat == 3 && m.seat(3).first == held, "A seat nobody ever had can be given");
    // Protocol violations of the host: its own seat and one outside the room.
    for (const auto seat : {0U, 5U}) {
        Match bad; bad.ask("peer-new"); bad.answer(yes_message(bad.notice().number, seat));
        expect(bad.w.failure_of(bad.h.conn) == 1521, "Seat 0 and seats outside the room are malformed");
    }
}

void who_is_refused_before_the_host_is_asked() {
    Match m; auto& w = m.w;
    const auto quiet = [&](unsigned reason, std::uint64_t id, const char* text) {
        expect(m.refused(id) == reason, text); expect(w.sink.count(m.h.conn, Kind::claim_notice) == 0, "The host was not asked");
    };
    quiet(room_unavailable, m.ask("peer-2"), "An identity of a player");
    m.drop(m.a);
    quiet(room_unavailable, m.ask("peer-1"), "An identity of a player who is away");
    w.send(m.h.conn, m.h.prefix, slot_request(Kind::room_kick, 2)); w.reap();
    quiet(room_denied, m.ask("peer-2"), "A kicked identity");
    quiet(room_unknown, m.ask(person(std::string(32, 'a'), "peer-new")), "An unknown room");
    quiet(1523, m.ask(person("ZZZZ", "peer-new")), "An unknown code");
    m.allow(true, 0);
    quiet(1545, m.ask("peer-new"), "No free seat");
    m.allow(false, 3);
    quiet(claim_not_taking, m.ask("peer-new"), "The host takes nobody");
    Match closed(4, {}, false);
    expect(closed.refused(closed.ask("peer-new")) == claim_not_taking, "A host that never opted in");
    World lobby; auto& h = lobby.host(4);
    lobby.send(h.conn, h.prefix, allow_message(true, 3));
    const auto early = lobby.add("203.0.113.9");
    lobby.rooms->claim(early, "203.0.113.9", claim_seat_message(person(h.room, "peer-new")), lobby.now);
    expect(result_of(lobby.sink.closed.at(early)).reason == claim_not_taking, "Before Start people join the normal way");
}

void malformed_claims_end_the_connection() {
    Match m; auto& w = m.w;
    const auto malformed = [&](const Bytes& bytes, const char* reason) {
        const auto prefix = w.fresh_prefix(); const auto id = w.add(prefix);
        w.rooms->claim(id, prefix, bytes, w.now);
        expect(w.failure_of(id) == 1521 && w.rooms->claims() == 0 && w.sink.count(m.h.conn, Kind::claim_notice) == 0, reason);
    };
    const auto with = [&](auto change) { auto c = person(m.h.room, "peer-new"); change(c); return claim_seat_message(c); };
    malformed(with([](auto& c) { c.identity = "two words"; }), "A bad identity");
    malformed(with([](auto& c) { c.identity.clear(); }), "No identity");
    malformed(with([](auto& c) { c.name.clear(); }), "No name");
    malformed(with([](auto& c) { c.name = "line\nbreak"; }), "Control characters in a name");
    malformed(with([](auto& c) { c.name = std::string(21, 'n'); }), "A long name");
    malformed(with([](auto& c) { c.build.clear(); }), "No build");
    malformed(with([](auto& c) { c.content = std::string(129, 'c'); }), "A long content text");
    malformed(with([](auto& c) { c.password = std::string(129, 'p'); }), "A long password");
    malformed(with([](auto& c) { c.room = "abc"; }), "Neither a room ID nor a code");
    malformed(with([](auto& c) { c.kind = static_cast<SeatOfferKind>(3); }), "A kind of offer that does not exist");
    auto first_version = with([](auto&) {}); first_version.resize(first_version.size() - 4); malformed(first_version, "A claim of the first version, which had no kind");
    auto trailing = with([](auto&) {}); trailing.push_back(0); malformed(trailing, "Trailing bytes");
    auto large = with([](auto&) {}); large.resize(claim_frame_max + 1); malformed(large, "More than a claim can hold");
    malformed(message(Kind::claim_seat), "An empty claim");
    // A member connection and a connection that is already asking.
    w.rooms->claim(m.b.conn, m.b.prefix, claim_seat_message(person(m.h.room, "peer-new")), w.now);
    expect(w.failure_of(m.b.conn) == 1521, "A player cannot ask on the player connection");
    const auto id = m.ask("peer-new"); expect(m.parked(id), "Parked");
    w.rooms->claim(id, "x", claim_seat_message(person(m.h.room, "peer-other")), w.now);
    expect(w.failure_of(id) == 1521, "One claim per connection");
    w.reap(); expect(w.rooms->claims() == 0, "...and it ends with the connection");
}

void only_the_host_decides() {
    for (const auto& bytes : {allow_message(true, 1), yes_message(1, 1), no_message(1)}) {
        Match m; const auto id = m.ask("peer-new"); expect(m.parked(id), "Parked");
        m.w.send(m.b.conn, m.b.prefix, bytes);
        expect(m.w.failure_of(m.b.conn) == room_capability && !m.w.sink.closed.contains(id), "A guest neither opens the match nor answers");
        const auto outside = m.w.add("203.0.113.7"); m.w.send(outside, "203.0.113.7", bytes);
        expect(m.w.failure_of(outside) == room_capability, "Nor does a stranger");
    }
    const SeatOffer rebel{1, "REBEL", SeatOfferKind::free_seat};
    const std::vector<SeatOffer> many(max_seat_offers + 1, rebel);
    const std::vector<std::vector<SeatOffer>> bad{{{0, "REBEL", {}}}, {{1, "", {}}}, {{1, "line\nbreak", {}}}, {{1, std::string(seat_offer_name_max + 1, 'n'), {}}}, {rebel, rebel},
             {{1, "REBEL", static_cast<SeatOfferKind>(3)}}, many};
    for (const auto& offers : bad) {
        Match m; m.w.send(m.h.conn, m.h.prefix, allow_message(true, 1, offers)); expect(m.w.failure_of(m.h.conn) == 1521, "Malformed offers");
    }
    for (const auto& bytes : {claim_numbers_message(Kind::claim_allow, {claim_version, 2, 1, 0}), claim_numbers_message(Kind::claim_allow, {claim_version, 1, 5, 0}),
             claim_numbers_message(Kind::claim_allow, {claim_version, 1, 1}), claim_numbers_message(Kind::claim_allow, {claim_version}), claim_numbers_message(Kind::claim_answer, {1, 2, 1, 0}), claim_numbers_message(Kind::claim_answer, {1, 1})}) {
        Match m; m.w.send(m.h.conn, m.h.prefix, bytes); expect(m.w.failure_of(m.h.conn) == 1521, "Malformed host messages");
    }
}

// The relay is deployed apart from the game: a host of another version keeps its room, and nobody new comes in.
void a_host_of_another_version() {
    static_assert(claim_version == 3);
    for (const auto& bytes : {claim_numbers_message(Kind::claim_allow, {1, 2}), claim_numbers_message(Kind::claim_allow, {claim_version + 1, 1, 2, 0, 7})}) {
        Match m; auto& w = m.w; const auto open = m.ask("peer-new"); expect(m.parked(open), "Somebody asks"); const auto n = m.notice();
        w.send(m.h.conn, m.h.prefix, bytes);
        expect(got(w.sink.take(m.h.conn, Kind::claim_allowed)) == claim_numbers_message(Kind::claim_allowed, {0, 0}) && !w.sink.failed.contains(m.h.conn), "The host hears that nobody is let in, and stays");
        expect(m.refused(open) == claim_not_taking && m.closed() == Closed{n.number, claim_not_taking, 0}, "The open claim ends");
        expect(m.refused(m.ask("peer-late")) == claim_not_taking, "Nor does anybody else come in");
        w.send(m.a.conn, m.a.prefix, bytes); expect(w.failure_of(m.a.conn) == room_capability, "Still only the host's to say");
        m.allow(true, 2); expect(m.parked(m.ask("peer-late")), "The version this relay knows opens the match");
    }
}
// Whoever only looks asks nobody, so the room's ten claims do not stop it: the address has a limit of its own.
void looks_have_a_limit() {
    Match m; auto& w = m.w; const std::string prefix = "203.0.113.41";
    const auto look = [&](std::uint32_t faction = 0, SeatOfferKind kind = {}) { auto c = person(m.h.room, "peer-new"); c.faction = faction; c.kind = kind; return m.ask(c, prefix); };
    for (std::size_t i = 0; i + 2 < claim_looks_per_minute; ++i) expect(m.offered(look()) == on_offer, "A look");
    expect(m.refused(look(9)) == claim_seat_taken && m.refused(look(3, SeatOfferKind::free_seat)) == claim_seat_taken, "A claim for what is not on offer tells as much and counts too");
    expect(m.refused(look()) == 1547 && m.refused(look(9)) == 1547, "Then this address waits");
    expect(m.offered([&] { auto c = person(m.h.room, "peer-other"); c.faction = 0; return m.ask(c); }()) == on_offer, "Another one does not");
    const auto asks = look(1); expect(m.parked(asks), "And it may still ask the host");
    m.answer(no_message(m.notice().number, claim_seat_taken)); expect(m.refused(asks) == claim_seat_taken, "Its claim ends");
    w.now += std::chrono::minutes(1); expect(m.offered(look()) == on_offer, "A minute later it looks again");
}
// The newcomer chooses a faction: it looks first, asks for one that is on offer, and may choose again when that one is gone.
void the_newcomer_chooses() {
    Match m; auto& w = m.w;
    const std::string prefix = "203.0.113.40";
    const auto want = [&](const std::string& identity, std::uint32_t faction) { auto c = person(m.h.room, identity); c.faction = faction; if (faction >= 1 && faction <= on_offer.size()) c.kind = on_offer[faction - 1].kind; return c; };
    expect(m.offered(m.ask(want("peer-new", 0), prefix)) == on_offer, "What the host offers, as the host said it");
    expect(w.rooms->claims() == 0 && w.sink.count(m.h.conn, Kind::claim_notice) == 0, "Nobody is asked for a look");
    expect(m.refused(m.ask(want("peer-new", 9), prefix)) == claim_seat_taken && w.sink.count(m.h.conn, Kind::claim_notice) == 0, "A faction that is not on offer never reaches the host");
    auto other_way = want("peer-new", 3); other_way.kind = SeatOfferKind::beside_players;
    expect(m.refused(m.ask(other_way, prefix)) == claim_seat_taken && w.sink.count(m.h.conn, Kind::claim_notice) == 0, "Nor does one that was on offer in another way");
    auto id = m.ask(want("peer-new", 3), prefix); expect(m.parked(id), "One that is does, at once");
    auto n = m.notice(); expect(n.faction == 3 && n.kind == SeatOfferKind::computer, "The host hears which, and how it was on offer");
    expect(m.offered(m.ask(want("peer-other", 0))) == on_offer, "Somebody else may look meanwhile");
    expect(m.refused(m.ask(want("peer-other", 1))) == claim_busy, "But not ask");
    // Somebody took it: the host's game says so.
    m.allow(true, 3, {on_offer[0], on_offer[1]}); m.answer(no_message(n.number, claim_seat_taken));
    expect(m.refused(id) == claim_seat_taken && m.closed() == Closed{n.number, claim_seat_taken, 0}, "The newcomer hears that the faction is gone");
    expect(m.offered(m.ask(want("peer-new", 0), prefix)).size() == 2, "It reads the new list at once, without a wait");
    id = m.ask(want("peer-new", 2), prefix); expect(m.parked(id), "And asks for another faction");
    n = m.notice(); m.answer(no_message(n.number)); expect(m.refused(id) == claim_refused, "The host's own no");
    expect(m.refused(m.ask(want("peer-new", 0), prefix)) == 1547 && m.refused(m.ask(want("peer-new", 1), prefix)) == 1547, "Still makes the address wait, for a look too");
    // A look passes the same checks as a claim.
    m.allow(true, 0); expect(m.refused(m.ask(want("peer-late", 0))) == 1545, "Nothing free");
    m.allow(false, 2); expect(m.refused(m.ask(want("peer-late", 0))) == claim_not_taking, "The host takes nobody");
    Match secret(5, "secret"); auto look = person(secret.h.room, "peer-new"); look.faction = 0;
    expect(secret.refused(secret.ask(look)) == 1546, "A private match tells nothing without its password");
    look.password = "secret"; expect(secret.offered(secret.ask(look)) == on_offer, "And everything with it");
    // Many asks for a faction that is not there cost nobody else a turn.
    Match full; for (int i = 0; i < 20; ++i) { auto c = person(full.h.room, "asker-" + std::to_string(i)); c.faction = 9; expect(full.refused(full.ask(c)) == claim_seat_taken, "Not on offer"); }
    expect(full.parked(full.ask("honest")), "They are no claims of this minute");
}
void names_that_cannot_travel() {
    const auto rows = wire_offers({{0, "NOBODY", {}}, {1, std::string(65, 'n'), {}}, {1, "AGAIN", {}}, {2, "", SeatOfferKind::computer}, {3, "tab\there", {}}, {4, "HUTTS", SeatOfferKind::beside_players}});
    expect(rows == std::vector<SeatOffer>{{1, "Faction 1", {}}, {2, "Faction 2", SeatOfferKind::computer}, {3, "Faction 3", {}}, {4, "HUTTS", SeatOfferKind::beside_players}}, "Each faction once, with a name the wire takes");
    std::vector<SeatOffer> many; for (std::uint32_t i = 1; i <= 40; ++i) many.push_back({i, "F" + std::to_string(i), {}});
    expect(wire_offers(many).size() == max_seat_offers, "And no more than fit");
}

void the_host_says_no() {
    Match m; auto& w = m.w;
    for (const auto& [sent, heard] : std::vector<std::pair<unsigned, unsigned>>{{claim_refused, claim_refused}, {claim_other_build, claim_other_build},
             {claim_other_content, claim_other_content}, {claim_not_now, claim_not_now}, {claim_gone, claim_refused}, {0, claim_refused}, {99999, claim_refused}}) {
        const auto id = m.ask("peer-new"); const auto n = m.notice();
        m.answer(no_message(n.number, sent));
        expect(m.refused(id) == heard && m.closed() == Closed{n.number, heard, 0}, "The newcomer hears the host's reason, or a plain no for one the relay does not know");
    }
    // The same address waits a minute for this room; other addresses do not.
    const std::string prefix = "203.0.113.20";
    const auto id = m.ask(person(m.h.room, "peer-a"), prefix); m.answer(no_message(m.notice().number)); expect(m.refused(id) == claim_refused, "No");
    expect(m.refused(m.ask(person(m.h.room, "peer-b"), prefix)) == 1547, "Asking again at once under another identity is refused by the relay");
    const auto other = m.ask("peer-c"); expect(m.parked(other), "Somebody else can ask"); m.answer(no_message(m.notice().number));
    w.tick(61s);
    expect(m.parked(m.ask(person(m.h.room, "peer-b"), prefix)), "A minute later the address may ask again");
    w.tick(1s); m.notice(); m.allow(false, 0);
    expect(m.closed()[1] == claim_not_taking && w.rooms->claims() == 0, "Closing the match ends an open claim");
}

void claims_that_end_on_their_own() {
    Match m; auto& w = m.w;
    // No answer.
    const std::string prefix = "203.0.113.30";
    auto id = m.ask(person(m.h.room, "peer-new"), prefix); auto n = m.notice();
    w.tick(59s); expect(!w.sink.closed.contains(id), "The host still has a second");
    w.tick(1s); expect(m.refused(id) == claim_unanswered && m.closed() == Closed{n.number, claim_unanswered, 0}, "No answer in a minute is a no");
    m.answer(yes_message(n.number, 3));
    expect(m.closed() == Closed{n.number, claim_gone, 0} && m.seat(3).first == vacant, "An answer that comes too late moves nothing");
    expect(m.refused(m.ask(person(m.h.room, "peer-new"), prefix)) == 1547, "And the address waits, as after a no");
    // The newcomer goes away.
    id = m.ask("peer-new"); n = m.notice(); w.rooms->disconnect(id, w.now);
    expect(m.closed() == Closed{n.number, claim_gone, 0}, "The host hears that the newcomer left");
    m.answer(yes_message(n.number, 3)); expect(m.closed()[1] == claim_gone && m.seat(3).first == vacant, "Its yes finds nobody");
    // An old number never answers a new claim.
    id = m.ask("peer-new"); const auto next = m.notice(); expect(next.number == n.number + 1, "Numbers are not used twice");
    m.answer(yes_message(n.number, 3)); expect(m.closed()[0] == n.number && !w.sink.closed.contains(id), "The new claim still waits");
    // The host's connection goes.
    w.rooms->disconnect(m.h.conn, w.now);
    expect(m.refused(id) == claim_host_away && w.rooms->claims() == 0, "No host, no newcomer");
    expect(m.refused(m.ask("peer-late")) == claim_host_away, "Nobody can ask while the host is away");
    const auto back = w.add(m.h.prefix);
    w.send(back, m.h.prefix, attach_request(Kind::room_reattach, m.h.room, m.h.opened.capability, "host-id")); w.settle_all();
    expect(w.sink.take(back, Kind::room_attached).has_value(), "The host returns"); m.h.conn = back;
    id = m.ask("peer-late"); n = m.notice(); expect(m.parked(id), "And takes newcomers again without asking the relay anew");
    // The host repairs its connection while the old one still looks alive.
    const auto repaired = w.add(m.h.prefix);
    w.send(repaired, m.h.prefix, attach_request(Kind::room_reattach, m.h.room, m.h.opened.capability, "host-id")); w.settle_all();
    expect(m.refused(id) == claim_host_away, "A claim the host may not have seen ends with the old connection"); m.h.conn = repaired;
    id = m.ask("peer-late"); w.send(m.h.conn, m.h.prefix, message(Kind::room_leave));
    expect(m.refused(id) == claim_host_away, "Also when the host leaves the match");
}

// An address that asks and goes away waits like one the host refused. Without that it could use up the match's ten claims a minute
// and keep everybody else out.
void withdrawing_does_not_skip_the_wait() {
    Match m; auto& w = m.w;
    const std::string one = "192.0.2.1", other = "192.0.2.2";
    const auto asked_by_one = [&](int times, const std::string& name) {
        int asked{};
        for (int i = 0; i < times; ++i) {
            const auto id = m.ask(person(m.h.room, name + std::to_string(i)), one);
            if (m.parked(id)) ++asked; else expect(m.refused(id) == 1547, "The address has to wait");
            w.rooms->disconnect(id, w.now); // the newcomer goes away at once
        }
        return asked;
    };
    expect(asked_by_one(12, "x-") == 1 && w.sink.count(m.h.conn, Kind::claim_notice) == 1, "The host is asked once");
    auto id = m.ask(person(m.h.room, "honest"), other); expect(m.parked(id), "Another address still gets through");
    m.answer(no_message(m.notice().number));
    for (int minute = 0; minute < 5; ++minute) {
        w.tick(60s);
        expect(asked_by_one(10, "y-") == 1, "Once a minute, however long it goes on");
        id = m.ask(person(m.h.room, "honest"), other); expect(m.parked(id), "And the other address gets through every time");
        m.answer(no_message(m.notice().number));
    }
    // A newcomer whose connection ends just before the host's time is over (the idle limit is as long) waits too.
    w.tick(60s);
    id = m.ask(person(m.h.room, "silent"), one); expect(m.parked(id), "Parked"); w.tick(59s); w.rooms->disconnect(id, w.now); w.tick(2s);
    expect(m.refused(m.ask(person(m.h.room, "silent"), one)) == 1547, "Going away late is no way around it");
    w.tick(58s); expect(m.parked(m.ask(person(m.h.room, "silent"), one)), "A minute after it left the address may ask again");
}

void a_newcomer_can_be_kicked() {
    Match m; auto& w = m.w;
    const auto grant = m.take("peer-new", 3);
    w.send(m.h.conn, m.h.prefix, slot_request(Kind::room_kick, 3)); w.reap();
    expect(!m.attach(grant, "peer-new") && m.seat(3).first == left, "A newcomer kicked before attaching stays out");
    expect(m.refused(m.ask("peer-new")) == room_denied, "Its identity is denied");
    expect(m.take("peer-other", 3).seat == 3, "The seat itself can be given to somebody else");
}

void a_newcomer_that_never_comes() {
    Match m; auto& w = m.w;
    auto grant = m.take("peer-new", 3);
    w.tick(29s); expect(m.seat(3).first == held, "Half a minute to attach");
    w.tick(1s); expect(m.seat(3) == std::pair<std::uint32_t, std::string>{vacant, ""}, "Then the seat is free again");
    expect(!m.attach(grant, "peer-new"), "The grant is worth nothing any more");
    // An attach that breaks off does not extend the time.
    grant = m.take("peer-new", 3); w.sink.manual = true;
    const auto half = w.add("203.0.113.40");
    w.send(half, "203.0.113.40", attach_request(Kind::room_reattach, grant.room, grant.capability, "peer-new"));
    w.tick(1s); w.rooms->disconnect(half, w.now); w.sink.manual = false; w.sink.pending.clear();
    expect(m.seat(3).first == held, "A broken attach keeps the seat");
    w.tick(29s); expect(m.seat(3).first == vacant, "...until the same half minute is over");
    expect(m.attach(m.take("peer-new", 3), "peer-new").has_value(), "The same person can be let in again");
    w.tick(60s); expect(m.seat(3).first == attached, "Once attached the limit is gone");
}

void limits() {
    {
        Match m; const auto first = m.ask("peer-1st"); expect(m.parked(first), "The first waits");
        expect(m.refused(m.ask("peer-2nd")) == claim_busy && !m.w.sink.closed.contains(first), "One claim per match at a time");
    }
    {   // Ten a minute reach the host, whoever sends them.
        Match m;
        for (int i = 0; i < 10; ++i) { expect(m.parked(m.ask("peer-" + std::to_string(100 + i))), "Within the limit"); m.answer(no_message(m.notice().number)); }
        expect(m.refused(m.ask("peer-new")) == claim_busy, "The eleventh is refused by the relay");
        m.w.tick(60s); expect(m.parked(m.ask("peer-new")), "The next minute starts afresh");
    }
    {   // Two open claims per address, over all rooms.
        World w; std::vector<Host> hosts;
        for (int i = 0; i < 3; ++i) {
            auto h = w.host(4); w.member(h, "Guest1", "peer-1"); w.send(h.conn, h.prefix, message(Kind::room_lock)); w.send(h.conn, h.prefix, allow_message(true, 2)); hosts.push_back(h);
        }
        const std::string prefix = "203.0.113.50"; std::vector<std::uint64_t> ids;
        for (const auto& h : hosts) { ids.push_back(w.add(prefix)); w.rooms->claim(ids.back(), prefix, claim_seat_message(person(h.room, "peer-new")), w.now); }
        expect(w.rooms->claims() == 2 && result_of(w.sink.closed.at(ids[2])).reason == 1527, "The third open claim of one address is refused");
    }
    {   // Guessing: five wrong rooms or codes and the address waits, also with a right one.
        for (const auto& wrong : {std::string(32, 'a'), std::string("ZZZZ")}) {
            Match m; const std::string prefix = "203.0.113.60";
            for (int i = 0; i < 5; ++i) expect(m.refused(m.ask(person(wrong, "peer-new"), prefix)) == (wrong.size() == 4 ? 1523U : room_unknown), "A wrong guess");
            expect(m.refused(m.ask(person(m.h.room, "peer-new"), prefix)) == 1547 && m.refused(m.ask(person(m.h.opened.alias, "peer-new"), prefix)) == 1532, "Cooldown");
            expect(m.parked(m.ask(person(m.h.opened.alias, "peer-new"))), "Another address is free to ask, by code too");
            m.answer(yes_message(m.notice().number, 3));
        }
    }
    {   // A host whose queue is full loses the claim, not its place.
        Match m; m.w.sink.full.insert(m.h.conn);
        expect(m.refused(m.ask("peer-new")) == claim_host_away && m.w.rooms->claims() == 0 && !m.w.dead(m.h.conn), "A claim never costs the host its connection");
    }
    {   // The host's own messages spend its member budget.
        RoomOptions options; options.operations_per_member = 12; Match m(5, {}, true, options);
        for (int i = 0; i < 12 && !m.w.dead(m.h.conn); ++i) m.w.send(m.h.conn, m.h.prefix, allow_message(true, 1));
        expect(m.w.failure_of(m.h.conn) == room_budget, "Within the member budget");
    }
}

void private_rooms() {
    Match m(5, "secret"); auto& w = m.w;
    auto c = person(m.h.room, "peer-new");
    const std::string guesser = "203.0.113.70";
    expect(m.refused(m.ask(c, guesser)) == 1546, "No password");
    c.password = "wrong"; expect(m.refused(m.ask(c, guesser)) == 1546 && w.sink.count(m.h.conn, Kind::claim_notice) == 0, "A wrong one; the host is not asked");
    // The list entry goes 30 s after its last heartbeat. The password still counts.
    for (auto& [room, host] : w.hosts) { (void)room; host.beating = false; }
    w.tick(40s); expect(!w.directory.listing(m.h.room), "The directory row is gone");
    c.password.clear(); expect(m.refused(m.ask(c)) == 1546, "Still no way in without the password");
    c.password = "secret"; const auto id = m.ask(c); expect(m.parked(id), "The right password reaches the host");
    const auto frame = got(w.sink.take(m.h.conn, Kind::claim_notice));
    expect(std::search(frame.begin(), frame.end(), c.password.begin(), c.password.end()) == frame.end(), "The host's notice does not carry it");
    w.rooms->disconnect(id, w.now); w.sink.out[m.h.conn].clear();
    // The server hashes off its thread: the same frame comes back with the result.
    const auto prefix = w.fresh_prefix(); const auto late = w.add(prefix);
    std::optional<PasswordHashInput> pending; const auto bytes = claim_seat_message(c);
    w.rooms->claim(late, prefix, bytes, w.now, &pending);
    expect(pending && pending->password == "secret" && !w.dead(late) && w.rooms->claims() == 0, "Waiting for the hash holds nothing");
    PasswordHashOutput done{pending->salt, password_hash(pending->password, pending->salt)};
    w.rooms->claim(late, prefix, bytes, w.now, nullptr, &done);
    expect(m.parked(late), "The finished hash parks the claim"); m.answer(no_message(m.notice().number));
    const auto forged = w.add("203.0.113.71"); done.salt = std::string(32, '0');
    w.rooms->claim(forged, "203.0.113.71", bytes, w.now, nullptr, &done);
    expect(m.refused(forged) == 1550, "A hash for another salt is no proof");
    // Hashing is the expensive part: four a minute per address, right or wrong.
    Match busy(5, "secret"); c.room = busy.h.room; const std::string same = "203.0.113.72";
    for (int i = 0; i < 4; ++i) { // the host closes and opens the match, which ends a claim without a wait for its address
        const auto next = busy.ask(c, same); expect(busy.parked(next), "Right password"); busy.allow(false, 0); busy.allow(true, 4);
        expect(busy.refused(next) == claim_not_taking, "Closed");
    }
    expect(busy.refused(busy.ask(c, same)) == 1547, "The fifth check in a minute is refused");
}

void password_records_are_overwritten() {
    PasswordRecord kept{std::string(32, 'a'), std::string(64, 'b')};
    auto copy = kept; wipe(copy.salt); wipe(copy.hash);
    expect(copy.salt == std::string(32, '\0') && copy.hash == std::string(64, '\0'), "Overwritten in place");
    expect(kept.salt == std::string(32, 'a') && kept.hash == std::string(64, 'b'), "Each copy on its own");
    copy = kept; const auto moved = std::move(copy);
    expect(moved.salt == kept.salt && moved.hash == kept.hash, "Copied and moved whole");
}

void rooms_that_end() {
    Match m; auto& w = m.w; const auto id = m.ask("peer-new"); expect(m.parked(id), "Parked");
    RoomOptions options; options.session_lifetime = 30s; options.renewal_window = 5s;
    Match shorter(5, {}, true, options); const auto waiting = shorter.ask("peer-new"); shorter.w.tick(40s);
    expect(shorter.w.rooms->rooms() == 0 && shorter.w.rooms->claims() == 0 && shorter.refused(waiting) == room_unknown, "A claim ends with its room");
    w.rooms->disconnect(id, w.now); expect(w.rooms->claims() == 0, "Nothing is left behind");
}

std::vector<RunningGameRow> running(const World& w, std::string* next = nullptr, const std::string& after = {}, std::uint32_t limit = 50) {
    auto page = require(running_page_decode(w.rooms->running_page(after, limit)));
    if (next) *next = page.next;
    return page.games;
}
void bounded_campaign() {
    Match m;
    auto long_name = listing;
    long_name.campaign = std::string(campaign_name_max - 1, 'a') + "\xc3\xa9";
    const auto clean = wire_list(long_name);
    expect(clean.campaign == std::string(campaign_name_max - 1, 'a'), "No partial character on the wire");
    m.w.send(m.h.conn, m.h.prefix, claim_allow_message(true, 1, clean));
    const auto rows = running(m.w);
    expect(rows.size() == 1 && rows.front().metadata.map == clean.campaign, "The running list uses that same bounded title");
    auto frame = m.w.rooms->running_page({}, 50);
    frame[5] ^= 1;
    const auto old = running_page_decode(frame);
    expect(!old && old.error().code == "EAWR-NET-1521", "An unknown running list version is never parsed");
    m.w.send(m.h.conn, m.h.prefix, claim_allow_message(true, 1, long_name));
    expect(m.w.failure_of(m.h.conn) == 1521, "The relay rejects an oversized campaign name");
}
void running_games() {
    Match m(5, "secret"); auto& w = m.w;
    m.allow(true, 2);
    const auto rows = running(w);
    expect(rows.size() == 1 && rows[0].room == m.h.room && rows[0].passworded && rows[0].free_seats == 2, "A started match with free seats is listed, a private one as private");
    auto shown = info(5); shown.starting = true; shown.occupancy = 3; shown.host_name = running_host_name;
    shown.map = listing.campaign; shown.build = listing.build; shown.content = listing.content;
    expect(rows[0].metadata == shown, "With the text the host published and how many are there now, but no player's name");
    for (auto& [room, host] : w.hosts) { (void)room; host.beating = false; }
    w.tick(40s); expect(running(w).size() == 1, "Also when the directory row is gone");
    m.allow(true, 0); expect(running(w).empty(), "No free seat, no row");
    m.allow(false, 2); expect(running(w).empty(), "Nor when the host takes nobody");
    m.allow(true, 2); w.rooms->disconnect(m.h.conn, w.now); expect(running(w).empty(), "Nor while the host is away");
    // Rooms that did not opt in, or have not started, never show; pages follow the room ID.
    World many; std::set<std::string> open;
    for (int i = 0; i < 5; ++i) {
        auto h = many.host(4); many.member(h, "Guest1", "peer-1");
        if (i != 0) many.send(h.conn, h.prefix, message(Kind::room_lock));
        if (i != 1) { many.send(h.conn, h.prefix, allow_message(true, 1)); if (i != 0) open.insert(h.room); }
    }
    std::string next; std::set<std::string> seen;
    for (int page = 0; page < 3; ++page) { for (const auto& row : running(many, &next, next, 1)) seen.insert(row.room); expect(next.empty() == (page == 2), "One row a page"); }
    expect(seen == open && open.size() == 3, "Exactly the open matches, each once");
}

// Released clients end their connection on a message they do not know. None may reach a room whose host did not opt in.
void rooms_of_released_clients_see_nothing_new() {
    Match open; auto& w = open.w;
    auto old = w.host(4); auto one = w.member(old, "Guest1", "old-1"); auto two = w.member(old, "Guest2", "old-2");
    w.send(old.conn, old.prefix, message(Kind::room_lock));
    const auto id = w.add("203.0.113.80"); w.rooms->claim(id, "203.0.113.80", claim_seat_message(person(old.room, "peer-new")), w.now);
    expect(result_of(w.sink.closed.at(id)).reason == claim_not_taking, "Their match takes nobody");
    expect(open.attach(open.take("peer-new", 3), "peer-new").has_value(), "Next to it somebody joins another match");
    w.rooms->disconnect(one.conn, w.now); w.tick(400s);
    std::size_t frames{};
    for (const auto conn : {old.conn, one.conn, two.conn}) for (const auto& frame : w.sink.out[conn]) {
        ++frames; expect(!claim_kind(static_cast<unsigned>(kind_of(frame))), "No new message reaches a released client");
    }
    expect(frames > 5 && !w.dead(old.conn) && !w.dead(two.conn), "They play on");
    expect(w.roster(old.conn).slots[1] == std::pair<std::uint32_t, std::string>{held, "old-1"}, "The seat still waits for its own player");
    for (const auto conn : {open.a.conn, open.b.conn}) for (const auto& frame : w.sink.out[conn])
        expect(!claim_kind(static_cast<unsigned>(kind_of(frame))), "The guests of an open match get only the roster");
}

// ---- Part B: both clients against the TLS server ---------------------------------------------------------------------
struct Started {
    Fixture& f;
    NetworkOnlineLobby host_lobby, guest_lobby;
    OnlineRoomPublication publication;
    std::shared_ptr<NetworkGnsRoom> host, guest;
    Started(Fixture& fixture, const std::string& password = {}) : f(fixture), host_lobby(f.client), guest_lobby(f.client) {
        publication = require(host_lobby.publish(info(3), password));
        host = require(NetworkGnsRoom::open(f.client, publication, host_lobby.principal(), "host-peer", true));
        guest = require(NetworkGnsRoom::attach(f.client, require(guest_lobby.join(publication.room, password, "Guest1")), "guest-one"));
        until([&] { return attached_count(host->roster()) == 2; }, "The guest is in");
        require(host->lock());
        until([&] { return host->roster().state == GnsRoomState::locked && guest->roster().state == GnsRoomState::locked; }, "Start");
    }
    void open(std::uint32_t seats) {
        require(host->allow_claims(require(NetworkSeatClaim::probe(f.client)), true, seats, listing));
        until([&] { return host->claims_allowed() == std::optional(std::pair{true, seats}); }, "The relay confirms");
    }
    SeatClaimRequest person(const std::string& identity) const {
        SeatClaimRequest c; c.room = publication.room; c.identity = identity; c.name = "Newcomer"; c.build = "build-hash"; c.content = "content-tag"; c.faction = 1; return c;
    }
    SeatClaimNotice notice() {
        std::optional<SeatClaimNotice> n; until([&] { n = host->next_claim(); return n.has_value(); }, "The host is asked"); return *n;
    }
    SeatClaimClosed closed() {
        std::optional<SeatClaimClosed> c; until([&] { c = host->next_claim_closed(); return c.has_value(); }, "The host hears the end"); return *c;
    }
};
template<class R> std::string refusal(const R& result) { return result ? std::string("accepted") : result.error().code; }

void other_claim_version(const std::string& certificate, const std::string& key) {
    const auto listener = eawr::net::socket::listen("127.0.0.1", 0);
    expect(listener.handle != eawr::net::socket::invalid, "Version fixture listens");
    auto context = require(server_context(certificate, key));
    std::vector<Bytes> received;
    std::jthread worker([&](std::stop_token stop) {
        std::vector<std::unique_ptr<TlsStream>> clients;
        while (!stop.stop_requested()) {
            const auto handle = eawr::net::socket::accept(listener.handle);
            if (handle != eawr::net::socket::invalid) clients.push_back(std::make_unique<TlsStream>(context, handle, true, "", "", 262144, 64));
            for (auto& client : clients) {
                client->pump();
                if (auto frame = client->receive()) {
                    received.push_back(std::move(*frame));
                    client->queue(claim_numbers_message(Kind::claim_ready, {claim_version + 1}));
                }
            }
            std::this_thread::sleep_for(1ms);
        }
    });
    NetworkIntroductionOptions options;
    options.address = "127.0.0.1"; options.port = listener.port; options.ca_file = certificate; options.certificate_name = "localhost";
    SeatClaimRequest request;
    request.room = "ABCD"; request.identity = "new-peer"; request.name = "Nova"; request.build = listing.build; request.content = listing.content;
    const auto result = NetworkSeatClaim::offers(options, request);
    worker.request_stop(); worker.join(); eawr::net::socket::close(listener.handle);
    expect(!result && result.error().code == "EAWR-NET-1521" && result.error().message.find("this version") != std::string::npos,
        "An incompatible relay is explained to the newcomer");
    expect(received == std::vector<Bytes>{message(Kind::claim_probe)}, "One probe, no retry and no claim");
}

void loopback_hand_over(const std::string& certificate, const std::string& key) {
    Fixture f(server_options(), certificate, key); Started s(f);
    expect(refusal(NetworkSeatClaim::submit(f.client, s.person("new-peer"))) == "EAWR-NET-1820", "Closed until the host opts in");
    s.open(2);
    expect(refusal(s.guest->allow_claims(require(NetworkSeatClaim::probe(f.client)), true, 1, listing)) == "EAWR-NET-1773", "A guest cannot open the match");
    const auto games = require(NetworkSeatClaim::running(f.client));
    expect(games.games.size() == 1 && games.games[0].room == s.publication.room && games.games[0].free_seats == 2 && games.games[0].metadata.host_name == "Host",
        "The match is on the list of running games");
    expect(require(s.guest_lobby.list()).rooms.empty(), "And not on the list released clients read");
    // Somebody leaves; a stranger asks by code and gets the seat.
    const auto old_capability = s.guest->capability();
    require(s.guest->leave()); until([&] { return s.host->roster().slots[1].state == GnsRoomSlotState::left; }, "The guest left");
    auto request = s.person("new-peer"); request.room = s.host->alias(); request.faction = 3; request.kind = SeatOfferKind::computer;
    expect(require(NetworkSeatClaim::offers(f.client, request)) == listing && !s.host->next_claim(), "The stranger reads what can be played; the host is not asked");
    request.faction = 0; expect(refusal(NetworkSeatClaim::submit(f.client, request)) == "EAWR-NET-1519", "A claim names a faction"); request.faction = 3;
    auto claim = require(NetworkSeatClaim::submit(f.client, request));
    const auto n = s.notice();
    expect(n.identity == "new-peer" && n.name == "Newcomer" && n.faction == 3 && n.kind == SeatOfferKind::computer && !require(claim->result()), "The newcomer waits for the host");
    require(s.host->accept_claim(n.number, 1));
    std::optional<SeatClaimGrant> grant; until([&] { grant = require(claim->result()); return grant.has_value(); }, "The seat is granted");
    const auto end = s.closed(); expect(end.number == n.number && end.reason.empty() && end.seat == 1, "The host hears it too");
    expect(grant->room == s.publication.room && grant->seat == 1, "A code joiner learns the room ID with the grant");
    expect(refusal(NetworkGnsRoom::reattach(f.client, s.publication.room, old_capability, "guest-one")) == "EAWR-NET-1773", "The former player is out");
    auto in = require(NetworkGnsRoom::reattach(f.client, grant->room, grant->capability, "new-peer"));
    expect(in->local_slot() == 1 && in->turn_credentials(), "The newcomer is in, with relay credentials");
    until([&] { return s.host->roster().slots[1].state == GnsRoomSlotState::attached && in->roster().state == GnsRoomState::locked; }, "Everybody sees it");
    require(in->send(0, Bytes{1, 2})); require(s.host->send(1, Bytes{3}));
    const auto up = wait_signal(*s.host), down = wait_signal(*in);
    expect(up.from_identity == "new-peer" && up.bytes == Bytes({1, 2}) && down.from_identity == "host-peer", "Signals run both ways");
    // The faction is gone: no wait. Then a no with a reason.
    claim = require(NetworkSeatClaim::submit(f.client, s.person("other-peer")));
    require(s.host->refuse_claim(s.notice().number, SeatClaimRefusal::faction_taken));
    until([&] { return refusal(claim->result()) == "EAWR-NET-1825"; }, "The newcomer hears that it is taken"); expect(s.closed().reason == "EAWR-NET-1825", "So does the host");
    claim = require(NetworkSeatClaim::submit(f.client, s.person("other-peer")));
    require(s.host->refuse_claim(s.notice().number, SeatClaimRefusal::other_build));
    until([&] { return refusal(claim->result()) == "EAWR-NET-1826"; }, "The newcomer hears why"); expect(s.closed().reason == "EAWR-NET-1826", "So does the host");
    expect(refusal(NetworkSeatClaim::submit(f.client, s.person("other-peer"))) == "EAWR-NET-1547", "Asking again at once is refused");
    require(s.host->status()); require(in->status());
}

void loopback_ends(const std::string& certificate, const std::string& key) {
    auto options = server_options(); options.idle_timeout = 30min; // the clock jumps past the wait of an address
    Fixture f(options, certificate, key); Started s(f); s.open(1);
    auto claim = require(NetworkSeatClaim::submit(f.client, s.person("new-peer")));
    const auto n = s.notice(); claim.reset();
    const auto end = s.closed(); expect(end.number == n.number && end.reason == "EAWR-NET-1829", "Dropping the claim withdraws it");
    expect(refusal(NetworkSeatClaim::submit(f.client, s.person("new-peer"))) == "EAWR-NET-1547", "Its address waits a minute");
    millis += 61000; std::this_thread::sleep_for(20ms);
    claim = require(NetworkSeatClaim::submit(f.client, s.person("new-peer"))); const auto second = s.notice();
    until([&] { return require(s.host->repair_attachment(1)); }, "The host repairs its connection");
    expect(s.closed().number == second.number, "Which ends an open claim for the host");
    until([&] { return refusal(claim->result()) == "EAWR-NET-1824"; }, "And for the newcomer");
    until([&] { return s.host->claims_allowed() == std::optional(std::pair{true, 1U}); }, "And the match is open again by itself");
    claim = require(NetworkSeatClaim::submit(f.client, s.person("new-peer")));
    expect(s.notice().number == second.number + 1, "The next one asks as usual");
}

void loopback_private_room(const std::string& certificate, const std::string& key) {
    Fixture f(server_options(), certificate, key); Started s(f, "secret"); s.open(1);
    auto request = s.person("new-peer");
    expect(refusal(NetworkSeatClaim::submit(f.client, request)) == "EAWR-NET-1546", "No password");
    request.password = "wrong"; expect(refusal(NetworkSeatClaim::submit(f.client, request)) == "EAWR-NET-1546" && !s.host->next_claim(), "A wrong password never reaches the host");
    request.password = "secret"; const auto claim = require(NetworkSeatClaim::submit(f.client, request));
    require(s.host->accept_claim(s.notice().number, 2));
    until([&] { return require(claim->result()).has_value(); }, "The right one does, and the host decides");
}

void connections_keep_to_their_purpose(const std::string& certificate, const std::string& key) {
    Fixture f(server_options(), certificate, key);
    const auto talk = [&](const std::vector<Bytes>& frames) {
        auto context = require(client_context(certificate, ""));
        TlsStream stream(std::move(context), socket::connect("127.0.0.1", f.client.port), false, "localhost", "", 256 * 1024, 64);
        std::vector<Bytes> replies;
        for (const auto& frame : frames) {
            expect(stream.queue(frame), "Queued"); std::optional<Bytes> reply;
            until([&] { stream.pump(); reply = stream.receive(); return reply.has_value() || stream.failed(); }, "The relay answers");
            if (!reply) break;
            replies.push_back(std::move(*reply));
        }
        return replies;
    };
    const auto refused = [&](const std::vector<Bytes>& frames, unsigned reason, const char* text) { expect(number_of(talk(frames).back()) == reason, text); };
    const auto probe = message(Kind::claim_probe); auto list = message(Kind::running_list); string(list, ""); u32(list, 50);
    const auto ready = talk({probe, probe, list});
    expect(ready.size() == 3 && ready[1] == claim_numbers_message(Kind::claim_ready, {claim_version}) && kind_of(ready[2]) == Kind::running_page, "Probe and list on one connection");
    refused({list, list}, 1542, "One list a second");
    refused({list, open_principal()}, 1521, "Such a connection is no directory connection");
    refused({list, claim_numbers_message(Kind::claim_allow, {1, 1, 0})}, 1521, "Nor the host's");
    refused({open_principal(), probe}, 1540, "A directory connection asks for no seat");
    refused({claim_numbers_message(Kind::claim_answer, {1, 1, 1, 0})}, 1521, "Only a room connection answers");
    millis += 60001; std::this_thread::sleep_for(20ms); // the address's connections per minute
    auto extra = probe; extra.push_back(0); refused({extra}, 1521, "A probe is empty");
    refused({message(static_cast<Kind>(claim_kind_last + 1))}, 1521, "Numbers after the range stay unknown");
    refused({message(Kind::claim_result)}, 1521, "The relay's own messages are refused");
}

int failures = 0; // every case runs, so one log shows everything that is wrong
template<class F> void run(const char* name, F test) {
    try { test(); std::cout << name << " passed" << std::endl; }
    catch (const std::exception& e) { ++failures; std::cout << name << " FAILED: " << e.what() << std::endl; }
}
} // namespace

int main(int argc, char** argv) {
    try {
        expect(argc == 2, "Artifact directory argument");
        run("a_newcomer_takes_a_left_seat", a_newcomer_takes_a_left_seat); run("the_former_player_is_out", the_former_player_is_out);
        run("only_free_seats_move", only_free_seats_move); run("refused_before_the_host", who_is_refused_before_the_host_is_asked);
        run("malformed_claims", malformed_claims_end_the_connection); run("only_the_host_decides", only_the_host_decides);
        run("a_host_of_another_version", a_host_of_another_version); run("looks_have_a_limit", looks_have_a_limit);
        run("the_newcomer_chooses", the_newcomer_chooses); run("names_that_cannot_travel", names_that_cannot_travel);
        run("the_host_says_no", the_host_says_no); run("claims_that_end", claims_that_end_on_their_own);
        run("withdrawing", withdrawing_does_not_skip_the_wait); run("password_record", password_records_are_overwritten);
        run("kick", a_newcomer_can_be_kicked); run("never_comes", a_newcomer_that_never_comes); run("limits", limits);
        run("private_rooms", private_rooms); run("rooms_that_end", rooms_that_end); run("running_games", running_games);
        run("released_clients", rooms_of_released_clients_see_nothing_new);
        const auto directory = std::filesystem::path(argv[1]) / require(random_code());
        std::filesystem::create_directories(directory);
        const auto cert = (directory / "certificate.pem").string(), key = (directory / "key.pem").string();
        require(create_certificate(cert, key));
        run("bounded_campaign", bounded_campaign);
        run("other_claim_version", [&] { other_claim_version(cert, key); });
        run("loopback_hand_over", [&] { loopback_hand_over(cert, key); });
        run("loopback_ends", [&] { loopback_ends(cert, key); });
        run("loopback_private_room", [&] { loopback_private_room(cert, key); });
        run("connections_keep_to_their_purpose", [&] { connections_keep_to_their_purpose(cert, key); });
        std::filesystem::remove_all(directory);
        std::cout << (failures == 0 ? "Seat claim contracts passed\n" : "Seat claim contracts failed\n"); return failures == 0 ? 0 : 1;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
