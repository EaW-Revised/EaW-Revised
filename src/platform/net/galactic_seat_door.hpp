#pragma once

#include "galactic_lan_match.hpp"
#include "eawr/net/seat_claim.hpp"

#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eawr::net { class NetworkGnsRoom; struct NetworkIntroductionOptions; }
namespace eawr::presentation::ui { struct LobbyPresence; }

// Hot join C5: the host's door of a running campaign match. It keeps the relay told how many seats are free, shows the host who asks,
// and has the match keep the seat after the host's Accept, before the relay gives it away; then the match hands it over (docs/galactic-mp-recovery.md, "The
// host's door"). Nothing here reaches the simulation. One thread (the viewer's); nothing blocks.
namespace eawr::presentation::godot_backend {
class MatchTransport;

// The relay as the door uses it (seat_claim.hpp); on a LAN the host's own listener takes its place. Tests stand in for it.
class GalacticDoorRelay {
public:
    virtual ~GalacticDoorRelay() = default;
    enum class Support { pending, ready, unsupported, retry };
    [[nodiscard]] virtual Support supported() = 0;
    // The room acknowledges changes asynchronously. LAN changes take effect locally.
    [[nodiscard]] virtual bool confirmed(bool, std::uint32_t) const { return true; }
    // `offers`: what a new person can play now; whoever asks for something else is refused before this side hears of it.
    virtual bool allow(bool on, std::uint32_t free_seats, const net::SeatOfferList& offers) = 0;
    [[nodiscard]] virtual std::optional<net::SeatClaimNotice> next_claim() = 0;
    [[nodiscard]] virtual std::optional<net::SeatClaimClosed> next_closed() = 0;
    virtual void accept(std::uint32_t number, net::PeerIndex slot) = 0;
    virtual void refuse(std::uint32_t number, net::SeatClaimRefusal) = 0;
};
[[nodiscard]] std::unique_ptr<GalacticDoorRelay> make_door_relay(net::NetworkIntroductionOptions, std::weak_ptr<net::NetworkGnsRoom>);
// Hot join C7. `announced` is what the lobby broadcast of the game; the door goes on with it, without the host's name, while seats are free.
[[nodiscard]] std::unique_ptr<GalacticDoorRelay> make_lan_door(std::weak_ptr<MatchTransport>, presentation::ui::LobbyPresence announced);

// The match as the door uses it.
struct GalacticDoorMatch {
    std::function<std::future<GalacticLanSeatAnswer>(GalacticLanNewcomer)> accept;
    std::function<void(sim::SeatId)> cancel; // the entry on this seat; another person may be on the way to another one
    std::string build, content; // the match's own (net::galactic_content_id); a claim that names others is refused without asking the host
    std::vector<std::pair<sim::SeatId, std::uint32_t>> colours; // each seat's colour at Start
    std::function<std::future<std::optional<net::PeerIndex>>(std::uint32_t slot)> open_row; // GalacticLanMatch::open_seat
    std::vector<std::pair<sim::galactic::PlayerId, std::string>> factions{}; // the campaign's, with their names in the game files
    std::string campaign{};
};

class GalacticSeatDoor final {
public:
    // The relay waits 60 s for the host. A new row in the seat table and the other players' agreement (at most 10 s) have to fit in after the click.
    static constexpr std::uint64_t answer_ms = 45'000, open_row_ms = 4'000;
    // `faction`: what this person chose; on offer, and in the same way (`kind`), as long as the request is open.
    struct Request { std::string name; std::uint32_t number{}; std::uint64_t remaining_ms{}; bool answering{}; sim::galactic::PlayerId faction{}; net::SeatOfferKind kind{}; };

    GalacticSeatDoor(std::unique_ptr<GalacticDoorRelay>, GalacticDoorMatch);
    ~GalacticSeatDoor();
    // Every frame.
    void pump(const GalacticLanView&, std::uint64_t now_ms);
    // The host's setting "players may join after Start". Off ends an open request.
    void set_open(bool open);
    [[nodiscard]] bool open() const { return open_; }
    enum class Listing { ok, retrying, unsupported, no_seats };
    [[nodiscard]] Listing listing() const { return listing_; }
    // Who asks now, if anybody.
    [[nodiscard]] const std::optional<Request>& request() const { return request_; }
    // Yes to the faction the person asked for: on a seat somebody left there (view.free_seats), or on one more seat: beside its players
    // (view.shared_factions), or in the computer's place (view.computer_factions). When there is no such seat now, the person may choose again.
    void accept();
    void refuse();
    // Takes the yes for this seat back while its person is still on the way in (view.entries), at every stage, also while the match waits for it.
    // The others on the way in notice nothing.
    void cancel_entry(sim::SeatId seat);
private:
    // The table gets a row for the person of the open request. It stays there whatever becomes of the request; the next person takes it.
    struct Opening { std::future<std::optional<net::PeerIndex>> row; sim::galactic::PlayerId faction{}; net::SeatOfferKind kind{}; std::optional<std::uint64_t> since; };
    void drop_request();
    void refuse_now(net::SeatClaimRefusal reason = net::SeatClaimRefusal::not_now);
    [[nodiscard]] std::vector<net::SeatOffer> offers(const GalacticLanView&) const;
    [[nodiscard]] bool on_offer(sim::galactic::PlayerId faction, net::SeatOfferKind kind) const;
    void ask_match(sim::SeatId seat, sim::galactic::PlayerId faction);
    void pump_opening(std::uint64_t now_ms);
    std::unique_ptr<GalacticDoorRelay> relay_;
    GalacticDoorMatch match_;
    bool open_{};
    Listing listing_{};
    std::uint64_t retry_at_{}, retry_delay_{5'000};
    std::optional<std::uint64_t> unconfirmed_since_;
    struct Told { bool on{}; std::uint32_t seats{}; std::vector<net::SeatOffer> offers; friend bool operator==(const Told&, const Told&) = default; };
    void update_listing(const Told& wanted, std::uint64_t now_ms);
    std::optional<Told> told_; // what the relay was told last
    std::vector<net::SeatOffer> offers_;                 // what a new person can play now
    std::optional<net::SeatClaimNotice> claim_;
    std::uint64_t asked_ms_{};
    std::optional<Request> request_;
    std::optional<std::future<GalacticLanSeatAnswer>> answer_;
    std::uint32_t given_{};                              // the claim whose seat the relay was told to give away
    sim::SeatId given_seat_{}, asked_seat_{};
    std::optional<Opening> opening_;
    std::vector<sim::SeatId> free_, vacant_;
    std::vector<sim::galactic::PlayerId> free_factions_; // of each of free_
    std::vector<sim::galactic::PlayerId> offered_; // the factions that take one more person
    std::optional<std::uint32_t> spare_slot_;
};
} // namespace eawr::presentation::godot_backend
