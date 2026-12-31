#include "galactic_launch.hpp"
#include "galactic_lobby_backend.hpp"
#include "galactic_newcomer.hpp"
#include "lan_match_internal.hpp"

#include "eawr/net/reconnect.hpp"
#include "eawr/net/seat_claim.hpp"
#include "eawr/net/tcp_transport.hpp"

#include <functional>
#include <future>

namespace eawr::presentation::godot_backend {
namespace {
using Clock = std::chrono::steady_clock;
// A blocking service call on a drain worker; the owner only looks whether it is done.
template <class T> std::future<core::Result<T>> on_worker(std::function<core::Result<T>()> call) {
    auto work = std::make_shared<std::packaged_task<core::Result<T>()>>(std::move(call));
    auto result = work->get_future();
    lan_detail::drain_workers().start(std::function<void()>([work] { (*work)(); }));
    return result;
}
template <class T> bool done(const std::future<T>& future) { return future.valid() && future.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }
// The last word of this client (that it gives up) still goes out, and the relay client's own wait never holds a frame.
void retire(MatchTransport* transport, std::shared_ptr<net::NetworkGnsRoom> room) {
    lan_detail::drain_workers().start(std::function<void()>([transport, room = std::move(room)]() mutable {
        std::unique_ptr<MatchTransport> owned(transport);
        for (const auto until = Clock::now() + std::chrono::seconds(2); owned->has_pending_output() && Clock::now() < until;) {
            static_cast<void>(owned->poll());
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        owned.reset(); room.reset();
    }));
}
// Who gives up says so to the room. Otherwise it would keep the seat for a lost connection, and the host would wait for this person.
void leave_room(std::function<std::shared_ptr<net::NetworkGnsRoom>()> attached) {
    lan_detail::drain_workers().start(std::function<void()>([attached = std::move(attached)] {
        if (const auto room = attached(); room && room->leave()) std::this_thread::sleep_for(std::chrono::milliseconds(500)); // its own thread sends it
    }));
}
GalacticNewcomerRoom room_of(const std::shared_ptr<MatchTransport>& transport) {
    GalacticNewcomerRoom room;
    room.transport = transport;
    room.enter_match = [transport](net::TcpRejoinAuth keys, const std::uint64_t epoch, std::vector<std::string> identities) {
        return transport->enter_match(std::move(keys), epoch, std::move(identities)); };
    room.hand_over = [transport](net::GnsSeatHandover row) { return transport->hand_over_seat(std::move(row)); };
    room.identity = [transport](net::PeerIndex slot) { return transport->seat_identity(slot); };
    room.repair_links = [transport](const net::TcpRejoinAuth& auth) { return transport->repair_closed_links(auth); };
    room.restart_repair = [transport] { return transport->begin_repair_attempt(); };
    room.repair_refusal = [transport] { return transport->repair_refusal(); };
    room.repair_open = [transport] { return transport->repair_open(); };
    room.relay_failed = [transport](net::PeerIndex slot) { return transport->pair(slot).relay_failed; };
    room.seat_kept = [transport](net::PeerIndex slot) { return transport->seat_kept(slot); };
    room.seat_released = [transport](net::PeerIndex slot) { return transport->seat_released(slot); };
    room.seat_attached = [transport](net::PeerIndex slot) { return transport->seat_attached(slot); };
    room.close_seat = [transport](net::PeerIndex slot) { static_cast<void>(transport->close_peer(slot)); };
    room.drop_links = [transport] {
        for (net::PeerIndex slot = 0; slot < transport->peer_count(); ++slot) if (slot != transport->self()) static_cast<void>(transport->drop_peer(slot)); };
    room.output_drained = [transport] { return !transport->has_pending_output(); };
    room.route = [transport](net::PeerIndex slot) { return net_route_of(transport->pair(slot)); };
    room.failure = [transport]() -> std::optional<core::Diagnostic> {
        while (const auto event = transport->take_mesh_event())
            if ((event->kind == net::GnsMeshEventKind::pair_failed && event->seat == 0) || event->kind == net::GnsMeshEventKind::left_room)
                return lan_detail::diagnostic("EAWR-NET-" + std::to_string(event->code), "The connection to the host could not be made.");
        return transport->diagnostic();
    };
    return room;
}

// On a LAN nobody else holds the seats: no room to reattach to, no kept or released seat, and a dropped link is dialled again as it is.
GalacticNewcomerRoom lan_room_of(const std::shared_ptr<MatchTransport>& transport) {
    auto room = room_of(transport);
    room.relayed = false;
    room.restart_repair = {}; room.repair_refusal = {}; room.repair_open = {};
    room.relay_failed = room.seat_kept = room.seat_released = room.seat_attached = {};
    const auto entered = std::make_shared<bool>(false);
    room.enter_match = [transport, entered](net::TcpRejoinAuth keys, const std::uint64_t epoch, std::vector<std::string> identities) {
        *entered = true;
        return transport->enter_match(std::move(keys), epoch, std::move(identities)); };
    // Before the entry the host's stream is all there is; afterwards a lost one may come back.
    room.failure = [transport, entered]() -> std::optional<core::Diagnostic> {
        if (*entered || transport->link(0) != net::LinkState::closed) return std::nullopt;
        return transport->diagnostic().value_or(lan_detail::diagnostic("EAWR-NET-1793", "The connection to the host was lost."));
    };
    return room;
}
// 128 bits, new for every request: the match refuses an identity it has seen.
std::string fresh_identity() {
    const auto nonce = net::make_rejoin_nonce();
    std::string identity;
    if (nonce) for (std::size_t i = 0; i < 28; ++i) identity += "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567"[nonce.value()[i] & 31U];
    return identity;
}

// Hot join C4: somebody asks for a seat of a running campaign over the relay, and comes in when the host says yes. To the viewer it is
// a match like the lobby's: it is pumped, it can be cancelled, and it hands over a launch.
class NewcomerMatch final : public LanMatch {
public:
    static constexpr std::string_view first_link_failed = "EAWR-NET-1793";
    static constexpr std::string_view somebody_else_asks = "EAWR-NET-1821"; // relay::claim_busy
    static constexpr std::string_view faction_taken = "EAWR-NET-1825";      // relay::claim_seat_taken
    static constexpr unsigned link_tries = 3; // as often as the host hands the seat over
    NewcomerMatch(OnlineMatchOptions options, std::string name, std::string password, std::shared_ptr<GalacticLobbyBackend> backend, const bool lan = false)
        : options_(std::move(options)), name_(std::move(name)), password_(std::move(password)), backend_(std::move(backend)), lan_(lan) {}
    ~NewcomerMatch() override { net::erase_reconnect_secret(std::span(reinterpret_cast<std::uint8_t*>(password_.data()), password_.size())); drop(); }
    void set_diagnostic_logger(std::function<void(std::string_view)> log) override { log_ = std::move(log); }
    void host(std::uint16_t) override { fail(lan_detail::diagnostic("EAWR-NET-1530", "This connection only joins a running game.")); }
    void join(std::string room) override {
        if (step_ != Step::idle) return;
        if (lan_) {
            auto parsed = net::parse_join_endpoint(room);
            if (!parsed) { fail(parsed.error()); return; }
            endpoint_ = std::move(parsed).value();
        }
        if (!backend_ || (!lan_ && (!net::GnsTransport::available() || !net::NetworkGnsRoom::available()))) {
            fail(lan_detail::diagnostic("EAWR-NET-1530", "Online play is disabled in this build.")); return;
        }
        if (log_ && !lan_) log_generation_ = net::GnsTransport::set_log_sink(log_);
        room_name_ = std::move(room);
        GalacticLobbyBackend::prefetch_content(backend_);
        enter(Step::loading, "Reading the game files...");
    }
    void cancel() override {
        if (step_ == Step::handed_over) { release_log(); return; }
        if (newcomer_) newcomer_->cancel();
        drop();
        if (step_ != Step::idle && step_ != Step::ended) { step_ = Step::ended; set_view(LanPhase::ended, "Connection cancelled.", {}); }
    }
    bool request_abort() override { return false; } // the campaign's own match ends itself
    void complete_abort() override {}
    void pump_setup(const MatchSetup&) override {
        switch (step_) {
        case Step::loading: pump_loading(); break;
        case Step::looking: pump_look(); break;
        case Step::claiming: if (lan_) pump_lan_claim(); else pump_claim(); break;
        case Step::attaching: pump_attach(); break;
        case Step::entering: pump_entry(); break;
        case Step::idle: case Step::choosing: case Step::handed_over: case Step::ended: break;
        }
    }
    bool choose_faction(const std::uint32_t faction) override {
        const auto chosen = std::find_if(view_.seat_offers.begin(), view_.seat_offers.end(), [&](const auto& row) { return row.faction == faction; });
        if (step_ != Step::choosing || chosen == view_.seat_offers.end()) return false;
        faction_ = faction; kind_ = chosen->kind; turn_by_.reset(); waiting_ = false;
        ask();
        return true;
    }
    void accept() override {}
    void start(const MatchSetup&) override {}
    std::optional<MatchSetup> take_start() override { return {}; }
    std::optional<MatchSetup> offered_setup() const override { return {}; }
    LanView view() const override { return view_; }
    sim::tactical::PlayerId local_player() const override { return 0; }
    platform::LiveStepDriver driver(const sim::tactical::TacticalSetup&) override { return {}; }
    std::shared_ptr<GalacticLaunch> take_galactic_launch() override {
        if (step_ != Step::entering || !newcomer_ || newcomer_->view().stage != GalacticNewcomerStage::ready) return {};
        auto launch = newcomer_->take_launch();
        if (!launch) return {};
        // The match keeps the streams. The relay client goes with the transport, which holds it.
        newcomer_.reset(); transport_.reset(); room_.reset();
        enter(Step::handed_over, {}); view_.phase = LanPhase::running;
        return launch;
    }
private:
    enum class Step : std::uint8_t { idle, loading, looking, choosing, claiming, attaching, entering, handed_over, ended };
    void set_view(const LanPhase phase, std::string message, std::string code) {
        view_.phase = phase; view_.message = std::move(message); view_.diagnostic_code = std::move(code);
        view_.seat_offers.clear(); view_.seat_campaign.clear(); view_.seat_offer_taken = false;
        view_.newcomer = true; view_.host = false; view_.read_only = true; view_.connected = phase == LanPhase::connecting && step_ == Step::entering;
    }
    void enter(const Step step, std::string message) { step_ = step; set_view(LanPhase::connecting, std::move(message), {}); }
    void fail(const core::Diagnostic& error) {
        if (log_) log_("EAWR net event=newcomer-failed code=" + error.code + " step=" + std::to_string(static_cast<unsigned>(step_)));
        drop();
        step_ = Step::ended; set_view(LanPhase::ended, error.message, error.code);
    }
    // Never after the launch: whoever is in the match and leaves it later is an ordinary player.
    void drop() {
        if (room_) leave_room([room = room_] { return room; });
        else if (attach_call_.valid())
            leave_room([call = std::make_shared<decltype(attach_call_)>(std::move(attach_call_))] {
                auto attached = call->get();
                return attached ? std::move(attached).value() : std::shared_ptr<net::NetworkGnsRoom>{};
            });
        newcomer_.reset(); transport_.reset(); room_.reset(); claim_.reset(); look_call_ = {}; claim_call_ = {}; attach_call_ = {}; ask_again_.reset(); release_log();
    }
    void release_log() { if (const auto generation = std::exchange(log_generation_, std::uint64_t{})) net::GnsTransport::clear_log_sink(generation); }
    // The host compares the data files before it gives a seat, so they have to be known first.
    void pump_loading() {
        if (!backend_->content_ready()) return;
        if (const auto error = backend_->load_error()) { fail(*error); return; }
        look();
    }
    [[nodiscard]] net::SeatClaimRequest request() const {
        return {room_name_, password_, options_.identity, name_, options_.build_identity, backend_->content_id(), faction_, kind_};
    }
    // What can be played there now. The host is not asked for that.
    void look() {
        faction_ = 0; kind_ = {};
        if (lan_) { if (!open_lan_claim()) return; }
        else look_call_ = on_worker<net::SeatOfferList>([service = options_.service, request = request()] { return net::NetworkSeatClaim::offers(service, request); });
        enter(Step::looking, "Looking which factions can be played...");
    }
    void pump_look() {
        net::SeatOfferList offers;
        if (lan_) {
            static_cast<void>(transport_->poll());
            auto told = transport_->seat_offers();
            if (!told) { if (const auto error = transport_->diagnostic()) fail(*error); return; }
            offers = std::move(*told);
            transport_.reset(); // the claim itself goes over a connection of its own
        } else {
            if (!done(look_call_)) return;
            auto told = look_call_.get();
            if (!told) { fail(told.error()); return; }
            offers = std::move(told).value();
        }
        // Check the fresh reply even after a list selection. Codes and typed addresses bypass discovery.
        if (offers.build != options_.build_identity) { fail(lan_detail::diagnostic("EAWR-NET-1826", "The host plays another version of the game.")); return; }
        if (offers.content != backend_->content_id()) { fail(lan_detail::diagnostic("EAWR-NET-1827", "The host plays with other mods or data.")); return; }
        if (offers.rows.empty()) { fail(lan_detail::diagnostic("EAWR-NET-1545", "This game has no free seat.")); return; }
        const bool again = std::exchange(taken_, false);
        enter(Step::choosing, again ? "That faction is taken. Choose another one." : "Choose the faction you want to play.");
        view_.seat_campaign = std::move(offers.campaign);
        view_.seat_offers = std::move(offers.rows); view_.seat_offer_taken = again;
    }
    // Somebody else has the faction by now: a fresh list, and the person chooses again. The match may have seen this identity already.
    [[nodiscard]] bool choose_again(const core::Diagnostic& error) {
        if (error.code != faction_taken) return false;
        claim_.reset(); transport_.reset(); taken_ = true;
        if (!lan_) options_.identity = fresh_identity();
        look();
        return true;
    }
    void ask() {
        if (lan_) { ask_lan_host(); return; }
        claim_call_ = on_worker<std::shared_ptr<net::NetworkSeatClaim>>([service = options_.service, request = request()] {
            return net::NetworkSeatClaim::submit(service, request); });
        enter(Step::claiming, "Asking the host...");
    }
    // One person asks at a time. Who comes second waits for the turn: nobody was asked about them yet, so it costs nothing.
    [[nodiscard]] bool wait_for_turn(const core::Diagnostic& error) {
        if (error.code != somebody_else_asks) return false;
        const auto now = Clock::now();
        if (!turn_by_) turn_by_ = now + std::chrono::minutes(3);
        if (now >= *turn_by_) return false;
        claim_.reset(); transport_.reset(); waiting_ = false;
        ask_again_ = now + std::chrono::seconds(5);
        set_view(LanPhase::connecting, "Somebody else is asking to join this game. Waiting for your turn...", {});
        return true;
    }
    // True while it still waits.
    [[nodiscard]] bool waits_for_turn() {
        if (!ask_again_) return false;
        if (Clock::now() >= *ask_again_) { ask_again_.reset(); ask(); }
        return true;
    }
    void ask_lan_host() { if (open_lan_claim()) enter(Step::claiming, "Asking the host..."); }
    [[nodiscard]] bool open_lan_claim() {
        net::TcpOptions options; options.build_identity = options_.build_identity; options.max_frame_size = static_cast<std::uint32_t>(net::max_lobby_frame_bytes);
        options.timeout = std::chrono::milliseconds(180000); options.keepalive = std::min(options.keepalive, options.timeout / 10);
        auto opened = net::TcpTransport::claim_seat(endpoint_.host, endpoint_.port, options, {fresh_identity(), name_, backend_->content_id(), faction_, kind_});
        if (!opened) { fail(opened.error()); return false; }
        transport_ = std::shared_ptr<MatchTransport>(new MatchTransport(std::move(opened).value()), [](MatchTransport* transport) { retire(transport, {}); });
        return true;
    }
    void pump_lan_claim() {
        if (waits_for_turn()) return;
        static_cast<void>(transport_->poll()); // nothing but the answer can come before the yes
        if (transport_->seat_granted()) {
            newcomer_ = GalacticNewcomer::create(lan_room_of(transport_), backend_, log_);
            enter(Step::entering, "The host said yes. Connecting...");
        } else if (const auto error = transport_->diagnostic()) { if (!wait_for_turn(*error) && !choose_again(*error)) fail(*error); }
        else if (transport_->seat_parked() && !waiting_) { waiting_ = true; set_view(LanPhase::connecting, "Waiting for the host to answer...", {}); }
    }
    void pump_claim() {
        if (waits_for_turn()) return;
        if (!claim_) {
            if (!done(claim_call_)) return;
            auto submitted = claim_call_.get();
            if (!submitted) { if (!wait_for_turn(submitted.error()) && !choose_again(submitted.error())) fail(submitted.error()); return; }
            claim_ = std::move(submitted).value();
            set_view(LanPhase::connecting, "Waiting for the host to answer...", {});
        }
        const auto answer = claim_->result();
        if (!answer) { if (!choose_again(answer.error())) fail(answer.error()); return; }
        if (!answer.value()) return;
        attach_call_ = on_worker<std::shared_ptr<net::NetworkGnsRoom>>([service = options_.service, grant = *answer.value(), identity = options_.identity] {
            return net::NetworkGnsRoom::reattach(service, grant.room, grant.capability, identity); });
        claim_.reset();
        enter(Step::attaching, "The host said yes. Connecting...");
    }
    void pump_attach() {
        if (!room_) {
            if (!done(attach_call_)) return;
            auto attached = attach_call_.get();
            if (!attached) { fail(attached.error()); return; }
            room_ = std::move(attached).value(); roster_by_ = Clock::now() + std::chrono::seconds(10);
        }
        if (const auto status = room_->status(); !status) { fail(status.error()); return; }
        const auto roster = room_->roster();
        if (roster.capacity == 0 || roster.slots[room_->local_slot() % net::max_match_seats].state != net::GnsRoomSlotState::attached) {
            if (Clock::now() >= roster_by_) fail(lan_detail::diagnostic("EAWR-NET-1528", "The room did not report its roster in time."));
            return;
        }
        open_links(roster.capacity);
    }
    void open_links(const std::uint32_t capacity) {
        net::GnsOptions options; options.build_identity = options_.build_identity; options.timeout = std::chrono::milliseconds(180000);
        options.turn_only = options_.turn_only; options.repair_grace = net::MeshIncidentOptions{}.repair_grace; options.peers = capacity;
        options.max_frame_size = static_cast<std::uint32_t>(net::max_lobby_frame_bytes);
        auto opened = net::GnsTransport::enter_room(room_, options);
        if (!opened) { fail(opened.error()); return; }
        ++tries_;
        transport_ = std::shared_ptr<MatchTransport>(new MatchTransport(std::move(opened).value()),
            [room = room_](MatchTransport* transport) { retire(transport, room); });
        newcomer_ = GalacticNewcomer::create(room_of(transport_), backend_, log_);
        enter(Step::entering, "Connecting to the host...");
    }
    void pump_entry() {
        newcomer_->pump(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count()));
        const auto& entry = newcomer_->view();
        if (entry.stage == GalacticNewcomerStage::failed) {
            const auto error = *entry.failure;
            if (!lan_ && error.code == first_link_failed && tries_ < link_tries) { // the host hands the seat over again by itself
                const auto capacity = transport_->peer_count();
                newcomer_.reset(); transport_.reset();
                open_links(capacity); return;
            }
            fail(error); return;
        }
        const auto text = entry.stage == GalacticNewcomerStage::receiving ? receiving_text(entry)
            : entry.stage == GalacticNewcomerStage::preparing ? std::string("Loading the campaign...") : std::string{};
        if (!text.empty() && text != view_.message) set_view(LanPhase::connecting, text, {});
    }
    [[nodiscard]] static std::string receiving_text(const GalacticNewcomerView& entry) {
        std::string text = "Receiving the game...";
        if (!entry.total_bytes && entry.waiting_battle) return "The players are in a battle. Joining after this battle...";
        if (entry.total_bytes) text += " " + std::to_string(entry.received_bytes * 100 / entry.total_bytes) + "%";
        return text;
    }

    OnlineMatchOptions options_;
    std::string name_, password_, room_name_;
    std::shared_ptr<GalacticLobbyBackend> backend_;
    bool lan_{}, waiting_{};
    std::uint32_t faction_{}; // the person's choice; 0 before it
    net::SeatOfferKind kind_{}; // and how it was on offer then
    bool taken_{};            // the last choice was gone
    std::future<core::Result<net::SeatOfferList>> look_call_;
    net::JoinEndpoint endpoint_; // lan_ only
    std::function<void(std::string_view)> log_;
    std::uint64_t log_generation_{};
    Step step_{};
    LanView view_;
    std::future<core::Result<std::shared_ptr<net::NetworkSeatClaim>>> claim_call_;
    std::shared_ptr<net::NetworkSeatClaim> claim_;
    std::future<core::Result<std::shared_ptr<net::NetworkGnsRoom>>> attach_call_;
    std::shared_ptr<net::NetworkGnsRoom> room_;
    Clock::time_point roster_by_{};
    std::optional<Clock::time_point> ask_again_, turn_by_; // somebody else is asking
    std::shared_ptr<MatchTransport> transport_;
    std::shared_ptr<GalacticNewcomer> newcomer_;
    unsigned tries_{};
};
} // namespace
std::shared_ptr<LanMatch> make_newcomer_match(OnlineMatchOptions options, std::string name, std::string password, std::shared_ptr<GalacticLobbyBackend> backend) {
    return std::make_shared<NewcomerMatch>(std::move(options), std::move(name), std::move(password), std::move(backend));
}
std::shared_ptr<LanMatch> make_lan_newcomer_match(std::string name, std::shared_ptr<GalacticLobbyBackend> backend) {
    return std::make_shared<NewcomerMatch>(OnlineMatchOptions{}, std::move(name), std::string{}, std::move(backend), true);
}
} // namespace eawr::presentation::godot_backend
