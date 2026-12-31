// Included inside TcpTransport::Mesh, on the I/O owner's thread. Hot join on a LAN (C7): somebody asks for a seat of a started match at the
// host's own listener, which stays open after Start. The rules are the relay's (relay_claim.hpp): the host turns it on, one claim at a
// time, ten a minute, a minute's wait for an address that was refused, got no answer or withdrew, and only the host's yes moves a seat.
// Controls, little endian (strings: u32 length first):
//   seat_claim   newcomer -> host   u32 own listener port, string advertised address (empty: as the host sees it), string identity,
//                                   string name, string content, u32 faction (0: only tell me what can be played), u32 kind (how that
//                                   faction was on offer, SeatOfferKind); at most 1 KiB
//   seat_offers  host -> newcomer   relay claim_offers payload (including its version and big-endian encoding). The answer to faction 0
//   seat_parked  host -> newcomer   u32 time the host has to answer, ms
//   seat_grant   host -> newcomer   u32 seats, u32 own seat, per seat from 1: string address, u32 port (0: nobody), then per seat the
//                                   16-byte pair secret. A no is an ordinary refusal with the relay's number
//   seat_moved   host -> guest      u32 seat, u32 port, string address, string identity, 16-byte pair secret of that pair
// The pair secret only names a stream; what lets anybody into the match is the key of the match's own handover (hand_over).
struct SeatClaim { // no member initializers here: the enclosing class is still incomplete
    std::uint32_t number;
    std::unique_ptr<Impl> link;
    std::string identity, address;
    JoinEndpoint endpoint;
    Clock::time_point ends;
};
// Host: a seat that changed its person, for every guest whose stream has not carried it yet (one that was away hears it on return). The
// grant is the number of the claim. A pair's word belongs to the other seat and the grant its person came with (0: the person of Start), so
// a seat that is given back finds the words of its former person again.
struct PairWord { PairSecret secret; std::uint64_t told; };
struct MovedSeat { std::uint32_t grant; JoinEndpoint endpoint; std::map<std::pair<PeerIndex, std::uint32_t>, PairWord> pairs; };
// `before`: this seat's row without the grant, for a person who is gone before the match hands the seat over.
struct Arrival { std::unique_ptr<Impl> link; Clock::time_point since; std::optional<MovedSeat> before; };
// Guest: where a seat's new person is. The seat's pair changes with the match's handover, so a person who never gets that far changes nothing.
struct MovedTo { JoinEndpoint endpoint; PairSecret secret; };
static constexpr std::size_t looks_kept = 256;
static constexpr std::chrono::seconds arrival_limit{30}; // the host's yes to the match's handover

bool claims_on{};
std::uint32_t claim_seats{}, claim_sequence{};
SeatOfferList claim_offers; // what the host says can be played now
std::optional<SeatClaim> claim;
std::deque<Clock::time_point> claims_seen;
std::deque<std::pair<std::string, Clock::time_point>> looks_seen; // of the last minute: who looked, or asked for what is not on offer
std::deque<std::pair<std::string, Clock::time_point>> paused_addresses;
std::deque<SeatClaimNotice> claim_notices;
std::deque<SeatClaimClosed> claims_ended;
std::map<PeerIndex, Arrival> arriving;
std::map<PeerIndex, MovedSeat> moved_seats;
std::map<PeerIndex, MovedTo> moved_to;
// Who the room shows on a seat, and whom its pair was handed to; empty: the person who was there at Start.
std::array<std::string, max_match_seats> shown, seated;
std::array<std::uint64_t, max_match_seats> pair_epoch{}; // zero: the epoch the match armed all pairs with
// The newcomer's own side.
std::optional<TcpSeatClaim> asking;
std::optional<SeatOfferList> offered;
bool parked{}, granted{};

[[nodiscard]] TcpRejoinAuth pair_auth(const PeerIndex remote) const {
    auto credentials = *auth;
    if (pair_epoch[remote] != 0) credentials.epoch = pair_epoch[remote];
    return credentials;
}
[[nodiscard]] std::string person(const std::array<std::string, max_match_seats>& names, const PeerIndex seat) const {
    if (seat >= options.peers) return {};
    if (!names[seat].empty()) return names[seat];
    return frozen_mask & (1U << seat) ? "lan-" + std::to_string(seat) : std::string{};
}
static bool valid_endpoint(const std::string& host, const std::uint32_t port) {
    return !host.empty() && host.size() <= 128 && host.find_first_of(" \t\r\n[]") == std::string::npos && port != 0 && port <= 65535;
}
static void refuse_claim_with(Impl& link, const unsigned reason) {
    const auto why = relay::claim_refusal(reason);
    link.refuse(why.code, why.message);
}

// ---- host ----
void park_claim(std::unique_ptr<Impl>& candidate, std::span<const std::uint8_t> body) {
    const auto now = Clock::now();
    std::uint32_t port{}, faction{}, kind{};
    std::string advertised, identity, name, content;
    if (body.size() > relay::claim_frame_max || !read_word(body, port) || !string(body, advertised, 128) || !string(body, identity, gns_identity_max_bytes)
        || !string(body, name, 20) || !string(body, content, 128) || !read_word(body, faction) || !read_word(body, kind)
        || kind > static_cast<std::uint32_t>(SeatOfferKind::computer) || !body.empty() || !relay::identity_valid(identity)
        || name.empty() || !relay::claim_text_valid(name, 20) || !relay::claim_text_valid(content, 128)) {
        candidate->refuse("EAWR-NET-1300", "Invalid request for a seat"); return;
    }
    const auto address = socket::peer_address(candidate->stream);
    if (advertised.empty()) advertised = address;
    if (address.empty() || !valid_endpoint(advertised, port)) { candidate->refuse("EAWR-NET-1300", "Cannot determine the mesh endpoint"); return; }
    const auto refuse = [&](const unsigned reason) { refuse_claim_with(*candidate, reason); };
    if (!opened || !claims_on) return refuse(relay::claim_not_taking);
    if (claim_seats == 0) return refuse(1545);
    while (!claims_seen.empty() && now - claims_seen.front() >= std::chrono::minutes(1)) claims_seen.pop_front();
    const bool looks = faction == 0; // asks nobody, so somebody else's open claim is not in its way
    if (!looks && (claim || claims_seen.size() >= relay::claims_per_room_per_minute)) return refuse(relay::claim_busy);
    if (std::any_of(paused_addresses.begin(), paused_addresses.end(), [&](const auto& row) { return row.first == address && now < row.second; })) return refuse(1547);
    for (PeerIndex seat = 0; seat < options.peers; ++seat)
        if (person(shown, seat) == identity || person(seated, seat) == identity) return refuse(1774);
    // Not on the host's list, or not that way any more: the host is not asked, and it does not count as one of the room's claims. Like a look
    // it asks nobody, so both share a limit per address.
    if (looks || !relay::offers_that(claim_offers.rows, faction, static_cast<SeatOfferKind>(kind))) {
        while (!looks_seen.empty() && now - looks_seen.front().second >= std::chrono::minutes(1)) looks_seen.pop_front();
        if (std::count_if(looks_seen.begin(), looks_seen.end(), [&](const auto& row) { return row.first == address; })
            >= static_cast<std::ptrdiff_t>(relay::claim_looks_per_minute)) return refuse(1547);
        if (looks_seen.size() >= looks_kept) looks_seen.pop_front();
        looks_seen.emplace_back(address, now);
        if (!looks) return refuse(relay::claim_seat_taken);
        // The connection stays among the unbound ones, whose short deadline ends it if the newcomer does not.
        Bytes list{static_cast<std::uint8_t>(TcpMessage::seat_offers)};
        relay::put_offer_reply(list, claim_offers);
        static_cast<void>(queue(*candidate, std::move(list), true));
        return;
    }
    Bytes reply{static_cast<std::uint8_t>(TcpMessage::seat_parked)};
    u32(reply, static_cast<std::uint32_t>(relay::claim_answer_time.count()));
    if (!queue(*candidate, std::move(reply), true)) return;
    claims_seen.push_back(now);
    claim_notices.push_back({++claim_sequence, identity, name, options.build_identity, content, faction, static_cast<SeatOfferKind>(kind)}); // the hello compared the builds
    claim = SeatClaim{claim_sequence, std::move(candidate), std::move(identity), address, {std::move(advertised), static_cast<std::uint16_t>(port)},
        now + relay::claim_answer_time};
}
void pause_address(const std::string& address) {
    if (paused_addresses.size() >= relay::claim_refused_prefixes) paused_addresses.pop_front();
    paused_addresses.emplace_back(address, Clock::now() + relay::claim_refused_pause);
}
// The open claim is over without a seat. A refusal still drains among the other unbound streams.
void end_claim(const unsigned reason, const bool pause) {
    if (!claim) return;
    auto ended = std::move(*claim); claim.reset();
    if (pause) pause_address(ended.address);
    claims_ended.push_back({ended.number, relay::claim_refusal(reason).code, 0});
    if (ended.link->stream == socket::invalid || ended.link->closing) return;
    refuse_claim_with(*ended.link, reason);
    pending.push_back(std::move(ended.link));
}
void allow_claims(const bool on, const std::uint32_t seats, SeatOfferList offers) {
    claims_on = on; claim_seats = seats; claim_offers = std::move(offers);
    if (!on) end_claim(relay::claim_not_taking, false);
}
void answer_claim(const std::uint32_t number, const std::optional<PeerIndex> seat, const unsigned reason) {
    if (!claim || claim->number != number) { claims_ended.push_back({number, relay::claim_refusal(relay::claim_gone).code, 0}); return; }
    if (!seat) return end_claim(reason, reason != relay::claim_seat_taken); // only the faction was gone: another one may be asked for at once
    if (*seat == 0 || *seat >= options.peers || (links[*seat] && links[*seat]->state != LinkState::closed && links[*seat]->authenticated()))
        return end_claim(relay::claim_seat_taken, false);
    if (!grant_seat(*seat)) return end_claim(relay::claim_gone, false);
    tell_moved_seats(); // now: on every stream it goes ahead of the match's own handover
    claims_ended.push_back({number, {}, *seat});
}
// The grant the seat's person came with; 0: who was there at Start.
[[nodiscard]] std::uint32_t grant_of(const PeerIndex seat) const {
    const auto moved = moved_seats.find(seat);
    return moved == moved_seats.end() ? 0U : moved->second.grant;
}
// The seat shows the new person from here on, to the host and to every guest it can reach. Its pairs change with the match's handover.
bool grant_seat(const PeerIndex seat) {
    give_back_seat(seat); // somebody the match never handed it over to
    std::vector<PairSecret> fresh(options.peers);
    Bytes reply{static_cast<std::uint8_t>(TcpMessage::seat_grant)}; u32(reply, options.peers); u32(reply, seat);
    for (PeerIndex peer = 1; peer < options.peers; ++peer) {
        const bool there = peer != seat && (frozen_mask & (1U << peer)) != 0;
        string(reply, there ? endpoints[peer].host : std::string{}, 128); u32(reply, there ? endpoints[peer].port : 0U);
        if (!there) continue;
        auto random = options.pair_secret_source();
        if (!random) return false; // no key, no seat: nothing has changed yet
        std::copy_n(random.value().begin(), fresh[peer].size(), fresh[peer].begin());
        erase_reconnect_secret(random.value());
    }
    for (const auto& secret : fresh) reply.insert(reply.end(), secret.begin(), secret.end());
    if (!queue(*claim->link, std::move(reply), true)) return false;
    shown[seat] = claim->identity;
    MovedSeat moved{claim->number, claim->endpoint, {}};
    for (PeerIndex peer = 1; peer < options.peers; ++peer) if (peer != seat) moved.pairs.insert_or_assign(std::pair{peer, grant_of(peer)}, PairWord{fresh[peer], 0});
    for (auto& [other, row] : moved_seats) if (other != seat) row.pairs.insert_or_assign(std::pair{seat, moved.grant}, PairWord{fresh[other], 0});
    std::optional<MovedSeat> before;
    if (const auto held = moved_seats.find(seat); held != moved_seats.end()) before = std::move(held->second);
    arriving.insert_or_assign(seat, Arrival{std::move(claim->link), Clock::now(), std::move(before)});
    claim.reset();
    moved_seats.insert_or_assign(seat, std::move(moved));
    return true;
}
// The person of a grant did not come as far as the handover: the seat is its former player's again. No other seat changes, also not one that
// was granted later: its person was given a secret for this seat, and shares it with the former player from here on.
void give_back_seat(const PeerIndex seat) {
    const auto at = arriving.find(seat);
    if (at == arriving.end()) return;
    const auto unused = grant_of(seat);
    auto former = std::move(at->second.before);
    const auto grant = former ? former->grant : 0U;
    for (auto& [other, row] : moved_seats) {
        const auto held = row.pairs.find(std::pair{seat, unused});
        if (other == seat || held == row.pairs.end()) continue;
        const auto secret = held->second.secret;
        row.pairs.erase(held);
        const bool later = row.pairs.try_emplace(std::pair{seat, grant}, PairWord{secret, 0}).second;
        if (later && former) former->pairs.insert_or_assign(std::pair{other, row.grant}, PairWord{secret, 0});
    }
    if (former) moved_seats.insert_or_assign(seat, std::move(*former)); else moved_seats.erase(seat);
    shown[seat] = seated[seat];
    arriving.erase(at);
}
void tell_moved_seats() {
    for (auto& [seat, row] : moved_seats) for (PeerIndex peer = 1; peer < options.peers; ++peer) {
        const auto word = row.pairs.find(std::pair{peer, grant_of(peer)});
        if (word == row.pairs.end() || !links[peer] || links[peer]->state != LinkState::open || !links[peer]->authenticated()
            || word->second.told == links[peer]->edge_identity || shown[peer] != seated[peer]) continue;
        Bytes bytes{static_cast<std::uint8_t>(TcpMessage::seat_moved)};
        u32(bytes, seat); u32(bytes, row.endpoint.port); string(bytes, row.endpoint.host, 128); string(bytes, shown[seat], gns_identity_max_bytes);
        bytes.insert(bytes.end(), word->second.secret.begin(), word->second.secret.end());
        if (queue(*links[peer], std::move(bytes), true)) word->second.told = links[peer]->edge_identity;
    }
}
void pump_claims() {
    const auto now = Clock::now();
    while (!paused_addresses.empty() && now >= paused_addresses.front().second) paused_addresses.pop_front();
    if (claim) {
        auto& link = *claim->link;
        link.pump();
        if (link.state != LinkState::open) end_claim(relay::claim_gone, true); // withdrawn
        else if (!link.controls.empty() || !link.inbound.empty()) end_claim(relay::claim_refused, true); // nothing to say before the answer
        else if (now >= claim->ends) end_claim(relay::claim_unanswered, true);
    }
    std::vector<PeerIndex> late;
    for (auto& [seat, row] : arriving) { row.link->pump(); if (now - row.since >= arrival_limit) late.push_back(seat); }
    for (const auto seat : late) give_back_seat(seat); // a closed link waits for the handover, which then fails at once
    if (hosting && opened) tell_moved_seats();
}
void drop_claims() { claim.reset(); arriving.clear(); claims_on = false; }

// ---- newcomer and guests ----
Bytes claim_frame() const {
    Bytes bytes{static_cast<std::uint8_t>(TcpMessage::seat_claim)};
    u32(bytes, bound_port); string(bytes, options.mesh_advertise, 128); string(bytes, asking->identity, gns_identity_max_bytes);
    string(bytes, asking->name, 20); string(bytes, asking->content, 128); u32(bytes, asking->faction);
    u32(bytes, static_cast<std::uint32_t>(asking->kind));
    return bytes;
}
void take_offers(std::span<const std::uint8_t> body) {
    relay::Reader reader{body};
    if (offered || parked || granted || asking->faction != 0 || reader.u32() != relay::claim_version) { fail("Invalid list of factions"); return; }
    auto list = relay::parse_offers(reader);
    if (!list || !reader.done()) { fail("Invalid list of factions"); return; }
    offered = std::move(*list);
}
void take_grant(std::span<const std::uint8_t> body) {
    std::uint32_t count{}, seat{};
    if (granted || asking->faction == 0 || !read_word(body, count) || !read_word(body, seat) || count != options.peers || seat == 0 || seat >= count) { fail("Invalid seat grant"); return; }
    for (PeerIndex peer = 1; peer < count; ++peer) {
        std::string host; std::uint32_t port{};
        if (!string(body, host, 128) || !read_word(body, port) || (port != 0 && !valid_endpoint(host, port))) { fail("Invalid endpoint in the seat grant"); return; }
        endpoints[peer] = {std::move(host), static_cast<std::uint16_t>(port)};
    }
    if (body.size() != count * PairSecret{}.size()) { fail("Invalid pair secrets in the seat grant"); return; }
    for (auto& secret : secrets) { std::copy_n(body.begin(), secret.size(), secret.begin()); body = body.subspan(secret.size()); }
    // Nobody but the host is known before enter(): its entry says who plays.
    index = seat; frozen_mask = 1U | (1U << seat);
    assigned = roster_seen = ready_sent = opened = granted = true; confirmed[0] = pair_sent[0] = true;
}
void take_moved_seat(std::span<const std::uint8_t> body) {
    std::uint32_t seat{}, port{};
    std::string host, identity;
    if (!read_word(body, seat) || !read_word(body, port) || !string(body, host, 128) || !string(body, identity, gns_identity_max_bytes)
        || body.size() != PairSecret{}.size() || seat == 0 || seat >= options.peers || seat == index || !valid_endpoint(host, port)
        || !relay::identity_valid(identity)) return;
    MovedTo moved{{std::move(host), static_cast<std::uint16_t>(port)}, {}};
    std::copy_n(body.begin(), moved.secret.size(), moved.secret.begin());
    moved_to.insert_or_assign(seat, std::move(moved)); shown[seat] = std::move(identity);
}
// The controls of a stream that belongs to a running match: only the host's word on a seat means anything there.
void running_controls(const PeerIndex from, Impl& link) {
    for (auto& bytes : link.controls)
        if (!hosting && from == 0 && link.authenticated() && link.state == LinkState::open && static_cast<TcpMessage>(bytes.front()) == TcpMessage::seat_moved)
            take_moved_seat(std::span<const std::uint8_t>(bytes).subspan(1));
    link.controls.clear();
}
core::Result<void> enter(const TcpRejoinAuth& keys, const std::uint64_t epoch, std::vector<std::string> identities) {
    const auto bad = [](std::string message) { return core::Result<void>::failure(error("EAWR-NET-1790", std::move(message))); };
    if (!granted || stopping || !links[0] || links[0]->state != LinkState::open) return bad("Only a newcomer with an open host link enters a match");
    if (auth) return bad("This newcomer already entered");
    if (epoch <= keys.epoch || identities.size() != options.peers || identities[0].empty() || identities[index] != asking->identity)
        return bad("The host's player list does not fit this room");
    for (PeerIndex seat = 0; seat < options.peers; ++seat) {
        pair_epoch[seat] = epoch;
        if (!identities[seat].empty() && seat != 0 && seat != index && endpoints[seat].port == 0) return bad("The host named a player it gave no address of");
        if (!identities[seat].empty()) frozen_mask |= 1U << seat;
        // The room's word on a seat the host named nobody for may have come first: somebody else is on the way in there.
        if (!identities[seat].empty()) shown[seat] = identities[seat];
        seated[seat] = std::move(identities[seat]);
    }
    return core::Result<void>::success();
}
core::Result<void> hand_over(const TcpSeatHandover& row) {
    const auto bad = [](std::string message) { return core::Result<void>::failure(error("EAWR-NET-1790", std::move(message))); };
    if (!opened || stopping || row.seat == 0 || row.seat >= options.peers || row.seat == index || !relay::identity_valid(row.identity)) return bad("Invalid seat handover");
    if (row.epoch == pair_epoch[row.seat] && seated[row.seat] == row.identity) return core::Result<void>::success();
    const bool unused = !hosting && asking && seated[row.seat].empty() && row.epoch == pair_epoch[row.seat]; // as GnsTransport::Mesh::hand_over
    if (row.epoch <= pair_epoch[row.seat] && !unused) return bad("The seat handover is not newer than the seat's last one");
    if (shown[row.seat] != row.identity) return bad("The room does not show the new player on this seat");
    const auto arrived = arriving.find(row.seat);
    const auto granted_seat = moved_seats.find(row.seat);
    if (hosting && (arrived == arriving.end() || granted_seat == moved_seats.end() || arrived->second.link->state != LinkState::open)) { give_back_seat(row.seat); return bad("The new player's connection is gone"); }
    // Nothing of the former person stays: its stream, one that was still proving itself, and its key.
    std::erase_if(pending, [&](const auto& candidate) { return candidate && candidate->auth && candidate->auth_remote == row.seat; });
    links[row.seat].reset(); confirmed[row.seat] = pair_sent[row.seat] = false;
    seated[row.seat] = row.identity; pair_epoch[row.seat] = row.epoch; frozen_mask |= 1U << row.seat;
    if (auth && row.seat < auth->seat_tokens.size()) auth->seat_tokens[row.seat] = row.key;
    if (hosting) {
        endpoints[row.seat] = granted_seat->second.endpoint; secrets[row.seat] = {};
        links[row.seat] = std::move(arrived->second.link); arriving.erase(arrived);
        links[row.seat]->index = row.seat; confirmed[row.seat] = ready[row.seat] = true;
    } else if (const auto moved = moved_to.find(row.seat); moved != moved_to.end()) {
        endpoints[row.seat] = std::move(moved->second.endpoint); secrets[row.seat] = moved->second.secret;
        moved_to.erase(moved);
    }
    return core::Result<void>::success();
}
