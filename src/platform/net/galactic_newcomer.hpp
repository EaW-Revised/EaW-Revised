#pragma once

#include "galactic_lan_match.hpp"
#include "eawr/net/galactic_join.hpp"
#include "eawr/net/gns_transport.hpp"
#include "eawr/net/setup.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

// Hot join C4: the own client of a person who enters a running campaign match on a seat the host gave them (docs/galactic-mp-recovery.md,
// "The new person's own client"). It hears the entry over the first link, answers it, derives the campaign from local content, loads
// the first base as its own stopped game and hands a GalacticLaunch to the viewer. From there the match object does the return itself.
namespace eawr::presentation::godot_backend {
class GalacticLobbyBackend;
struct GalacticLaunch;

// The online room as this client uses it. `transport` is indexed by room slot (0 is the host); everything else takes a room slot.
// All calls come from one thread at a time: the owner until the launch, then the match's simulation thread.
struct GalacticNewcomerRoom {
    std::shared_ptr<net::MessageTransport> transport;
    bool relayed{true}; // false: a LAN match, which has no room mesh and no measured input delay (as the lobby configures it)
    std::function<core::Result<void>(net::TcpRejoinAuth keys, std::uint64_t pair_epoch, std::vector<std::string> identities)> enter_match;
    std::function<core::Result<void>(net::GnsSeatHandover)> hand_over;
    std::function<std::string(net::PeerIndex)> identity;
    std::function<core::Result<void>(const net::TcpRejoinAuth&)> repair_links;
    std::function<core::Result<void>()> restart_repair;
    std::function<unsigned()> repair_refusal;
    std::function<bool()> repair_open;
    std::function<bool(net::PeerIndex)> relay_failed, seat_kept, seat_released, seat_attached;
    std::function<void(net::PeerIndex)> close_seat;
    std::function<void()> drop_links; // qualification only
    std::function<bool()> output_drained;
    std::function<presentation::ui::NetRouteInfo(net::PeerIndex)> route;
    std::function<std::optional<core::Diagnostic>()> failure; // the room can no longer be used
};

// linking: no entry yet. receiving: in, waiting for the first base. preparing: the campaign is being derived and the base restored.
// ready: take_launch() works. launched and failed stay.
enum class GalacticNewcomerStage : std::uint8_t { linking, receiving, preparing, ready, launched, failed };
struct GalacticNewcomerView {
    GalacticNewcomerStage stage{};
    std::string seat_name;                   // this person's own name as the host has it
    std::uint64_t received_bytes{}, total_bytes{};
    bool waiting_battle{};                   // stage receiving: the host sends the game after the battle that runs now
    std::optional<core::Diagnostic> failure; // stage failed
};

class GalacticNewcomer final : public std::enable_shared_from_this<GalacticNewcomer> {
public:
    [[nodiscard]] static std::shared_ptr<GalacticNewcomer> create(GalacticNewcomerRoom, std::shared_ptr<GalacticLobbyBackend>,
        std::function<void(std::string_view)> log = {});
    ~GalacticNewcomer();
    GalacticNewcomer(const GalacticNewcomer&) = delete;
    GalacticNewcomer& operator=(const GalacticNewcomer&) = delete;
    // Owner thread, every frame until the launch is taken. Never blocks.
    void pump(std::uint64_t now_ms);
    [[nodiscard]] const GalacticNewcomerView& view() const { return view_; }
    // The first base with the match's setup offer; pump() calls this when the host has sent them. Refused unless this client waits for
    // it and the offer is the match's own.
    [[nodiscard]] core::Result<void> receive_base(net::SetupOffer offer, std::shared_ptr<const std::vector<std::uint8_t>> base);
    // Once, in stage ready. The match keeps what it needs of this client; the links stay serviced while the scene loads, until the launch starts its live session.
    [[nodiscard]] std::shared_ptr<GalacticLaunch> take_launch();
    // Gives up: the host hears it and the seat is free again. Nothing after the launch (the match owns the link then).
    void cancel();
private:
    class Link;
    struct Preparation;
    GalacticNewcomer(GalacticNewcomerRoom, std::shared_ptr<GalacticLobbyBackend>, std::function<void(std::string_view)>);
    void receive(const net::Received&);
    void service_first_base();
    [[nodiscard]] core::Result<void> check_offer(const net::SetupOffer&) const;
    void adopt_entry(net::GalacticSeatEntry);
    void answer(net::GalacticSeatRefusal);
    void fail(core::Diagnostic, bool tell_host = true);
    void finish_preparation();
    [[nodiscard]] GalacticLanOptions match_options() const;

    std::shared_ptr<GalacticNewcomerRoom> room_;
    std::shared_ptr<GalacticLobbyBackend> backend_;
    std::function<void(std::string_view)> log_;
    std::shared_ptr<Link> link_;
    std::shared_ptr<net::MessageTransport> stream_; // indexed by match peer; there once the entry is
    std::optional<net::GalacticSeatEntry> entry_;   // without its keys
    std::shared_ptr<net::TcpRejoinAuth> auth_;      // changes when a later seat is handed over, on the simulation thread
    std::optional<net::GalacticFirstBase> first_base_; // until the launch; it borrows the stream
    std::optional<net::SetupOffer> offer_;
    std::shared_ptr<const std::vector<std::uint8_t>> base_;
    std::shared_ptr<Preparation> preparation_;
    std::optional<std::uint64_t> host_lost_ms_;
    std::optional<std::uint64_t> base_tick_; // as the host named it
    std::uint64_t now_ms_{};
    GalacticNewcomerView view_;
};
} // namespace eawr::presentation::godot_backend
