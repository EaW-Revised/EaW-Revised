#pragma once

#include "eawr/net/online_lobby.hpp"
#include "eawr/net/transport.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Hot join over the relay: a new person asks for a seat of a started match and the host decides. Rules and wire layouts:
// src/net/relay_claim.hpp and docs/net-relay-server.md, "Seat claims".
namespace eawr::net {
struct NetworkIntroductionOptions;

// A faction a new person can play now, as the host's match offers it. `free_seat`: a player left it; `beside_players`: humans play it and
// take one more; `computer`: the computer plays it and hands it over. The list names no player: somebody who only looks reads it too.
enum class SeatOfferKind : std::uint8_t { free_seat, beside_players, computer };
struct SeatOffer {
    std::uint32_t faction{}; // the campaign's player number; never 0
    std::string name;        // the faction's name in the game files
    SeatOfferKind kind{};
    friend bool operator==(const SeatOffer&, const SeatOffer&) = default;
};
inline constexpr std::size_t max_seat_offers = 24, seat_offer_name_max = 64;

// Both the relay and the LAN listener return this snapshot to somebody who only looks.
// No host or player names, addresses or credentials belong here.
struct SeatOfferList {
    std::string campaign, build, content;
    std::vector<SeatOffer> rows;
    friend bool operator==(const SeatOfferList&, const SeatOfferList&) = default;
};

// What the host is told about somebody who asks for a seat. Every text is the newcomer's own claim, not a proof.
struct SeatClaimNotice {
    std::uint32_t number{};
    std::string identity, name, build, content;
    std::uint32_t faction{}; // the one this person wants to play; a wish like the texts, the host's match decides
    SeatOfferKind kind{};    // how it was on offer when this person chose it
};
// A claim the host was told of has ended. An empty reason: the seat now belongs to the newcomer.
struct SeatClaimClosed {
    std::uint32_t number{};
    std::string reason; // "EAWR-NET-1825"
    PeerIndex seat{};
};
// `faction_taken`: the faction this person asked for is not on offer (any more), or not in the way it was. It may choose again at once.
enum class SeatClaimRefusal : std::uint8_t { refused, other_build, other_content, not_now, faction_taken };

// Proof that the relay in use knows seat claims. Only NetworkSeatClaim::probe makes one: an older relay answers an unknown
// message by closing its connection, and on the host's room connection that would cost the host the room.
class SeatClaimSupport {
    friend class NetworkSeatClaim;
    SeatClaimSupport() = default;
};

struct SeatClaimRequest {
    std::string room;     // room ID or four-character code
    std::string password; // empty: none
    std::string identity; // a fresh one for every claim: an identity that is or was in the room is refused
    std::string name, build, content;
    std::uint32_t faction{}; // one of offers()
    SeatOfferKind kind{};    // and its kind there: refused with 1825 when that has changed
};
// The host said yes: attach with NetworkGnsRoom::reattach(room, capability, identity) within 30 seconds. The capability is a
// secret like NetworkGnsRoom::capability().
struct SeatClaimGrant { std::string room, capability; PeerIndex seat{}; };

// One claim, on a TLS connection of its own. probe, running and submit block for one bounded exchange (call them on an I/O
// worker); result() only reads a copied state. Destroying the object withdraws a claim that is still open.
class NetworkSeatClaim final {
public:
    // Fails with EAWR-NET-1521 when the relay is older than seat claims or speaks another version of them.
    static core::Result<SeatClaimSupport> probe(NetworkIntroductionOptions);
    // Started matches with a free seat. Same failure on an older relay.
    static core::Result<RunningGamePage> running(NetworkIntroductionOptions, std::string after = {}, std::uint32_t limit = 50);
    // What can be played in this match now, for the same room, password and person; `faction` is not read. Nobody is asked and the host
    // does not hear of it.
    static core::Result<SeatOfferList> offers(NetworkIntroductionOptions, const SeatClaimRequest&);
    // Returns once the host has been asked, or with the reason it was not.
    static core::Result<std::shared_ptr<NetworkSeatClaim>> submit(NetworkIntroductionOptions, const SeatClaimRequest&);
    ~NetworkSeatClaim();
    // Empty while the host has not answered.
    core::Result<std::optional<SeatClaimGrant>> result() const;
private:
    struct Impl;
    explicit NetworkSeatClaim(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
} // namespace eawr::net
