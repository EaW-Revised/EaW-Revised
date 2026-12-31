#include "galactic_seat_door.hpp"
#include "match_transport.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/net/lan_broadcast.hpp"
#include "eawr/presentation/ui/lan_lobby.hpp"

#include <algorithm>

// Hot join on a LAN (C7): the host's listener takes the claims (src/net/tcp_transport_claims.inc), and the game stays in the LAN list as
// "in progress" while somebody can still come in.
namespace eawr::presentation::godot_backend {
namespace {
class LanDoor final : public GalacticDoorRelay {
public:
    LanDoor(std::weak_ptr<MatchTransport> transport, const presentation::ui::LobbyPresence& game) : transport_(std::move(transport)) {
        presence_.name = net::running_host_name; presence_.location = net::LanLocation::hosting; presence_.locked = true;
        presence_.game = game.game; presence_.map = game.map; presence_.game_type = game.game_type;
        presence_.tcp_port = game.tcp_port; presence_.max_players = game.max_players;
        net::LanBroadcastOptions options;
        options.protocol = net::TcpOptions{}.protocol_version; options.build = std::string(core::build_identity());
        // Without the port the game is not listed; a typed address still reaches it.
        if (auto opened = net::LanBroadcaster::open(std::move(options))) broadcast_ = std::move(opened).value();
    }
    // The door asks this first in every frame.
    Support supported() override {
        const auto transport = transport_.lock();
        if (transport && broadcast_ && !presence_.game.empty()) {
            std::uint32_t players = 1;
            for (net::PeerIndex peer = 1; peer < transport->peer_count(); ++peer) players += transport->link(peer) == net::LinkState::open ? 1U : 0U;
            if (players != presence_.players) {
                // The list refuses a row whose counts disagree. A campaign has no AI or closed seats to name: the taken ones are its players.
                presence_.players = presence_.filled = players; presence_.max_players = std::max(presence_.max_players, players);
                broadcast_->set_presence(presence_);
            }
            static_cast<void>(broadcast_->pump(net::LanClock::now()));
        }
        return transport ? Support::ready : Support::unsupported;
    }
    bool allow(const bool on, const std::uint32_t free_seats, const net::SeatOfferList& offers) override {
        if (const auto transport = transport_.lock()) transport->allow_claims(on, free_seats, offers);
        presence_.content = offers.content;
        presence_.map = net::sanitize_lan_menu_text(offers.campaign, 128);
        presence_.free_seats = on ? free_seats : 0;
        if (broadcast_) broadcast_->set_presence(presence_);
        return true;
    }
    std::optional<net::SeatClaimNotice> next_claim() override { const auto transport = transport_.lock(); return transport ? transport->next_claim() : std::nullopt; }
    std::optional<net::SeatClaimClosed> next_closed() override { const auto transport = transport_.lock(); return transport ? transport->next_claim_closed() : std::nullopt; }
    void accept(const std::uint32_t number, const net::PeerIndex slot) override { if (const auto transport = transport_.lock()) transport->accept_claim(number, slot); }
    void refuse(const std::uint32_t number, const net::SeatClaimRefusal reason) override {
        if (const auto transport = transport_.lock()) transport->refuse_claim(number, reason);
    }
private:
    std::weak_ptr<MatchTransport> transport_;
    net::LanPresence presence_;
    std::unique_ptr<net::LanBroadcaster> broadcast_;
};
} // namespace
std::unique_ptr<GalacticDoorRelay> make_lan_door(std::weak_ptr<MatchTransport> transport, presentation::ui::LobbyPresence announced) {
    return std::make_unique<LanDoor>(std::move(transport), announced);
}
} // namespace eawr::presentation::godot_backend
