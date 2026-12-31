#pragma once

#include "relay_directory_codec.hpp"
#include "eawr/net/seat_claim.hpp"

#include <algorithm>
#include <chrono>
#include <initializer_list>
#include <optional>

// Seat claims of the introduction service (hot join, Kind 58..70): a new person takes a seat of a started match.
// Layouts (all integers big endian):
//   claim_probe    client  -> service   empty, on a connection of its own. A service without claims refuses it with 1521
//   claim_ready    service -> client    u32 claim version (3). Another version than the client's own: it does not use claims
//   claim_allow    host    -> service   u32 claim version, u32 on (0/1), u32 free seats, string campaign, string build, string content, u32 count, count x { u32 faction, string name,
//                                       u32 kind (0 a free seat, 1 beside players, 2 the computer's) }. On the host's room connection;
//                                       ask with a probe first. Another version is answered with claim_allowed 0, 0: the room stays
//   claim_allowed  service -> host      the first two values, now in force
//   claim_seat     newcomer-> service   string room ID or 4-character code, string password, string identity, string name,
//                                       string build, string content, u32 faction (0: only tell me what can be played), u32 kind (how
//                                       that faction was on offer)
//   claim_offers   service -> newcomer  u32 claim version, string campaign, string build, string content, u32 count, count x { u32 faction, string name, u32 kind }, as the host told it. The answer to
//                                       faction 0; the connection closes after it
//   claim_parked   service -> newcomer  u32 time the host has to answer, ms
//   claim_notice   service -> host      u32 number, string identity, string name, string build, string content, u32 faction,
//                                       u32 kind
//   claim_answer   host    -> service   u32 number, u32 yes (0/1), u32 seat, u32 reason (when no)
//   claim_closed   service -> host      u32 number, u32 reason (0: the seat was handed over), u32 seat
//   claim_result   service -> newcomer  u32 reason, and when 0: string room ID, u32 seat, string capability. The connection
//                                       closes after it; the newcomer attaches with room_reattach on a new one
//   running_list   client  -> service   string cursor, u32 limit (1..50), at most once a second per connection
//   running_page   service -> client    u32 list version, string next, u32 count, count x { string room ID, metadata, u32 passworded, u32 free }
// Rules:
//  * Only a started room whose host opted in and is attached takes claims; one claim per room at a time.
//  * Only the host's yes moves a seat, and only one that nobody is attached to. A return that comes first wins.
//  * A look (faction 0) passes the same checks as a claim, but nobody is asked and no claim is open. A claim for a faction that is not on
//    the host's list, or not of that kind any more, is refused (1825) before the host hears of it; the host's game checks it again.
//  * Looks and claims for something that is not on the list ask nobody, so they do not count for the room. They have a limit of their own per
//    address prefix (1547).
//  * The host answers 1825 only when the faction cannot be given as it was chosen: its list has changed, or no seat is left for it. The address
//    does not wait after it, so any other no with this number would let one person ask the host again and again.
//  * Whoever changes a layout raises claim_version: the service is deployed apart from the game.
//  * Every claim the host was told of ends with exactly one claim_closed; an answer to a number that is not open gets one too.
//  * The service passes build and content on without comparing them. It never sends an address or the password to the host.
namespace eawr::net::relay {
inline constexpr std::uint32_t claim_version = 3;
// Distinct from an unversioned page, which began with a short cursor length.
inline constexpr std::uint32_t running_list_version = 0x484a0001;
inline constexpr std::size_t campaign_name_max = 128; // same as the map field in directory metadata
inline constexpr std::size_t claim_frame_max = 1024;     // refused unread beyond this
inline constexpr std::size_t claim_refused_prefixes = 16; // per room
inline constexpr std::size_t claims_per_room_per_minute = 10, claims_per_prefix = 2, claim_passwords_per_room = 30;
inline constexpr std::size_t claim_looks_per_minute = 10; // per address prefix, over all rooms
// Traffic of claim connections per address prefix, apart from the room budget: asking for a seat never costs players theirs.
inline constexpr std::size_t claim_operations_per_minute = 512, claim_bytes_per_minute = 4 * 1024 * 1024;
inline constexpr std::chrono::milliseconds claim_answer_time{60000}, claim_refused_pause{60000};

// Typed reasons, EAWR-NET-1820..1829. Existing reasons keep their numbers: 1523/1772 unknown code/room, 1546 wrong password,
// 1532/1547 cooldown (1547 also for a minute after a no, no answer or a withdrawn claim), 1545 no free seat, 1774 this identity
// is already in the room, 1776 kicked.
inline constexpr unsigned claim_not_taking = 1820;    // not started, or the host takes no new players
inline constexpr unsigned claim_busy = 1821;          // somebody else is asking, or too many asked in the last minute
inline constexpr unsigned claim_refused = 1822;       // the host said no
inline constexpr unsigned claim_unanswered = 1823;    // the host did not answer in time
inline constexpr unsigned claim_host_away = 1824;     // the host is not connected
inline constexpr unsigned claim_seat_taken = 1825;    // its player is back, somebody is attached to it, or the faction is not on offer (that way) any more
inline constexpr unsigned claim_other_build = 1826;   // the host's game: another version
inline constexpr unsigned claim_other_content = 1827; // the host's game: other mods or data
inline constexpr unsigned claim_not_now = 1828;       // the host's game: try again later
inline constexpr unsigned claim_gone = 1829;          // to the host only: the newcomer left, or this claim is no longer open
inline bool claim_error_number(unsigned number) { return room_error_number(number) || (number >= claim_not_taking && number <= claim_gone); }

// What the newcomer reads, over the relay and on a LAN.
inline core::Diagnostic claim_refusal(unsigned number) {
    switch (number) {
    case 1521: return error(number, "The relay server does not support joining a running game with this version of the game.");
    case 1545: return error(number, "This game has no free seat.");
    case 1546: return error(number, "The password of this game is missing or wrong. Choose the game in the list to type it.");
    case 1547: return error(number, "Too many requests to join. Wait a minute and try again.");
    case claim_not_taking: return error(number, "This game takes no new players.");
    case claim_busy: return error(number, "Somebody else is asking to join this game. Try again in a moment.");
    case claim_refused: return error(number, "The host declined.");
    case claim_unanswered: return error(number, "The host did not answer.");
    case claim_host_away: return error(number, "The host of this game is not connected.");
    case claim_seat_taken: return error(number, "That faction is taken.");
    case claim_other_build: return error(number, "The host plays another version of the game.");
    case claim_other_content: return error(number, "The host plays with other mods or data.");
    case claim_not_now: return error(number, "The host cannot let anybody in right now. Try again later.");
    default: return error(number, "The request to join was refused.");
    }
}
inline unsigned claim_refusal_number(const SeatClaimRefusal reason) {
    return reason == SeatClaimRefusal::other_build ? claim_other_build : reason == SeatClaimRefusal::other_content ? claim_other_content
        : reason == SeatClaimRefusal::not_now ? claim_not_now : reason == SeatClaimRefusal::faction_taken ? claim_seat_taken : claim_refused;
}
struct ClaimRequest { std::string room, password, identity, name, build, content; std::uint32_t faction{}; SeatOfferKind kind{}; };
inline SeatOfferKind offer_kind(Reader& reader) {
    const auto kind = reader.u32();
    if (kind > static_cast<std::uint32_t>(SeatOfferKind::computer)) reader.valid = false;
    return reader.valid ? static_cast<SeatOfferKind>(kind) : SeatOfferKind{};
}
inline Bytes claim_seat_message(const ClaimRequest& claim) {
    auto bytes = message(Kind::claim_seat);
    for (const auto* text : {&claim.room, &claim.password, &claim.identity, &claim.name, &claim.build, &claim.content}) string(bytes, *text);
    u32(bytes, claim.faction); u32(bytes, static_cast<std::uint32_t>(claim.kind)); return bytes;
}
inline bool claim_text_valid(const std::string& text, std::size_t limit) { return text.size() <= limit && clean_text(text, limit) == text; }
inline bool offer_valid(const SeatOffer& offer, const std::vector<SeatOffer>& before) {
    return offer.faction != 0 && !offer.name.empty() && claim_text_valid(offer.name, seat_offer_name_max) && offer.kind <= SeatOfferKind::computer
        && std::none_of(before.begin(), before.end(), [&](const auto& other) { return other.faction == offer.faction; });
}
// What the host's own list may carry. A name the wire cannot take becomes a plain number: a mod's file never costs the host its room.
inline std::vector<SeatOffer> wire_offers(const std::vector<SeatOffer>& offers) {
    std::vector<SeatOffer> rows;
    for (auto offer : offers) {
        if (rows.size() == max_seat_offers) break;
        if (offer.name.empty() || !claim_text_valid(offer.name, seat_offer_name_max)) offer.name = "Faction " + std::to_string(offer.faction);
        if (offer_valid(offer, rows)) rows.push_back(std::move(offer));
    }
    return rows;
}
inline SeatOfferList wire_list(const SeatOfferList& list) {
    return {clean_text(list.campaign, campaign_name_max), list.build, list.content, wire_offers(list.rows)};
}
inline bool offers_that(const std::vector<SeatOffer>& offers, const std::uint32_t faction, const SeatOfferKind kind) {
    return faction != 0 && std::any_of(offers.begin(), offers.end(), [&](const auto& offer) { return offer.faction == faction && offer.kind == kind; });
}
inline void put_offers(Bytes& bytes, const SeatOfferList& list) {
    string(bytes, list.campaign); string(bytes, list.build); string(bytes, list.content);
    const auto& offers = list.rows;
    u32(bytes, static_cast<std::uint32_t>(offers.size()));
    for (const auto& offer : offers) { u32(bytes, offer.faction); string(bytes, offer.name); u32(bytes, static_cast<std::uint32_t>(offer.kind)); }
}
inline std::optional<SeatOfferList> parse_offers(Reader& reader) {
    SeatOfferList list;
    list.campaign = reader.string(campaign_name_max); list.build = reader.string(128); list.content = reader.string(128);
    if (!reader.valid || !claim_text_valid(list.campaign, campaign_name_max) || list.build.empty() || !claim_text_valid(list.build, 128)
        || list.content.empty() || !claim_text_valid(list.content, 128)) return {};
    const auto count = reader.u32();
    if (!reader.valid || count > max_seat_offers) return {};
    auto& offers = list.rows;
    for (std::uint32_t i = 0; i < count; ++i) {
        SeatOffer offer; offer.faction = reader.u32(); offer.name = reader.string(seat_offer_name_max);
        offer.kind = offer_kind(reader);
        if (!reader.valid || !offer_valid(offer, offers)) return {};
        offers.push_back(std::move(offer));
    }
    return list;
}
inline Bytes claim_allow_message(const bool on, const std::uint32_t seats, const SeatOfferList& offers) {
    auto bytes = message(Kind::claim_allow); u32(bytes, claim_version); u32(bytes, on ? 1 : 0); u32(bytes, seats); put_offers(bytes, offers); return bytes;
}
inline void put_offer_reply(Bytes& bytes, const SeatOfferList& list) {
    u32(bytes, claim_version); put_offers(bytes, list);
}
inline Bytes claim_offers_message(const SeatOfferList& offers) {
    auto bytes = message(Kind::claim_offers); put_offer_reply(bytes, offers); return bytes;
}
inline std::optional<ClaimRequest> parse_claim_seat(Reader reader) {
    ClaimRequest claim;
    claim.room = reader.string(32); claim.password = reader.string(128); claim.identity = reader.string(gns_identity_max_bytes);
    claim.name = reader.string(20); claim.build = reader.string(128); claim.content = reader.string(128); claim.faction = reader.u32();
    claim.kind = offer_kind(reader);
    if (!reader.done() || (!code_valid(claim.room) && !alias_valid(claim.room)) || !identity_valid(claim.identity)
        || claim.name.empty() || !claim_text_valid(claim.name, 20) || claim.build.empty() || !claim_text_valid(claim.build, 128)
        || !claim_text_valid(claim.content, 128)) return {};
    return claim;
}
inline Bytes claim_notice_message(std::uint32_t number, const ClaimRequest& claim) {
    auto bytes = message(Kind::claim_notice); u32(bytes, number);
    for (const auto* text : {&claim.identity, &claim.name, &claim.build, &claim.content}) string(bytes, *text);
    u32(bytes, claim.faction); u32(bytes, static_cast<std::uint32_t>(claim.kind)); return bytes;
}
inline std::optional<SeatClaimNotice> parse_claim_notice(Reader reader) {
    SeatClaimNotice notice;
    notice.number = reader.u32(); notice.identity = reader.string(gns_identity_max_bytes); notice.name = reader.string(20);
    notice.build = reader.string(128); notice.content = reader.string(128); notice.faction = reader.u32();
    notice.kind = offer_kind(reader);
    if (!reader.done() || notice.number == 0 || !identity_valid(notice.identity) || notice.name.empty() || !claim_text_valid(notice.name, 20)
        || notice.build.empty() || !claim_text_valid(notice.build, 128) || !claim_text_valid(notice.content, 128)
        || notice.faction == 0) return {};
    return notice;
}
inline Bytes claim_numbers_message(Kind kind, std::initializer_list<std::uint32_t> values) {
    auto bytes = message(kind);
    for (const auto value : values) u32(bytes, value);
    return bytes;
}
inline Bytes claim_granted_message(const std::string& room, std::uint32_t seat, const std::string& capability) {
    auto bytes = claim_numbers_message(Kind::claim_result, {0}); string(bytes, room); u32(bytes, seat); string(bytes, capability); return bytes;
}
struct ClaimResult { unsigned reason{}; SeatClaimGrant grant; };
inline std::optional<ClaimResult> parse_claim_result(Reader reader) {
    ClaimResult result; result.reason = reader.u32();
    if (result.reason == 0) {
        result.grant.room = reader.string(32); result.grant.seat = reader.u32(); result.grant.capability = reader.string(32);
        if (!reader.done() || !code_valid(result.grant.room) || !code_valid(result.grant.capability) || result.grant.seat == 0
            || result.grant.seat >= max_match_seats) return {};
    } else if (!reader.done() || !claim_error_number(result.reason)) return {};
    return result;
}
inline core::Result<RunningGamePage> running_page_decode(const Bytes& bytes) {
    const auto malformed = [] { return core::Result<RunningGamePage>::failure(error(1540, "Malformed list of running games")); };
    if (bytes.size() < 2 || bytes[0] != 2 || bytes[1] != static_cast<std::uint8_t>(Kind::running_page)) return malformed();
    Reader reader{std::span(bytes).subspan(2)};
    if (reader.u32() != running_list_version && reader.valid) return core::Result<RunningGamePage>::failure(claim_refusal(1521));
    RunningGamePage page; page.next = reader.string(32);
    const auto count = reader.u32();
    if (!reader.valid || count > 50) return malformed();
    for (std::uint32_t i = 0; i < count; ++i) {
        RunningGameRow row; row.room = reader.string(32); row.metadata = metadata(reader);
        const auto passworded = reader.u32(); row.passworded = passworded != 0; row.free_seats = reader.u32();
        if (!reader.valid || !code_valid(row.room) || !metadata_valid(row.metadata) || passworded > 1 || row.free_seats == 0
            || row.free_seats >= max_match_seats || (!page.games.empty() && row.room <= page.games.back().room)) return malformed();
        page.games.push_back(std::move(row));
    }
    if (!reader.done() || (!page.next.empty() && (page.games.empty() || page.next != page.games.back().room))) return malformed();
    return core::Result<RunningGamePage>::success(std::move(page));
}
} // namespace eawr::net::relay
