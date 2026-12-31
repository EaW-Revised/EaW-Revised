#include "galactic_newcomer.hpp"
#include "galactic_launch.hpp"
#include "galactic_lobby_backend.hpp"
#include "lan_match_internal.hpp"

#include "eawr/campaign/mp_agreement.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/net/online_lobby.hpp"
#include "eawr/platform/agreed_campaign.hpp"

#include <algorithm>
#include <deque>
#include <functional>

namespace eawr::presentation::godot_backend {
namespace {
constexpr std::uint64_t host_lost_limit_ms = 60'000; // as the host's own limit for a lost link of a new person
core::Diagnostic newcomer_error(const net::GalacticSeatRefusal reason, std::string message) {
    auto error = lan_detail::diagnostic(std::string(net::reconnect_errors::unavailable), std::move(message));
    error.source_id = std::string(net::galactic_seat_refusal_reason(reason));
    return error;
}
} // namespace

// The room's stream, which somebody has to read while the viewer loads the scene: frames that arrive then stay queued, in order.
class GalacticNewcomer::Link final : public net::MessageTransport {
public:
    explicit Link(std::shared_ptr<net::MessageTransport> outer) : outer_(std::move(outer)) {}
    ~Link() override { static_cast<void>(release()); }
    void hold() {
        reader_ = core::jthread([this](core::stop_token stop) {
            constexpr std::size_t byte_limit = 64U * 1024U * 1024U; // as LoadTransportPump
            std::size_t used{};
            while (!stop.stop_requested()) {
                auto frame = outer_->poll();
                if (!frame) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); continue; }
                used += sizeof(net::Received) + frame->frame.capacity();
                pending_.push_back(std::move(*frame));
                if (used > byte_limit) {
                    failure_ = lan_detail::diagnostic("EAWR-NET-0600", "Too much network data arrived while the campaign was loading.");
                    return;
                }
            }
        });
    }
    // Afterwards the caller's thread owns the stream.
    [[nodiscard]] std::optional<core::Diagnostic> release() {
        if (reader_.joinable()) { reader_.request_stop(); reader_.join(); }
        return std::exchange(failure_, std::nullopt);
    }
    core::Result<void> send(net::PeerIndex to, std::span<const std::uint8_t> frame) override { return outer_->send(to, frame); }
    core::Result<void> send_busy(net::PeerIndex to, std::span<const std::uint8_t> frame) override { return outer_->send_busy(to, frame); }
    std::optional<net::Received> poll() override {
        if (pending_.empty()) return outer_->poll();
        auto frame = std::move(pending_.front()); pending_.pop_front(); return frame;
    }
    net::LinkState link(net::PeerIndex peer) const override {
        const auto state = outer_->link(peer);
        return state == net::LinkState::closed && queued(peer) != 0 ? net::LinkState::open : state;
    }
    net::PeerIndex self() const override { return outer_->self(); }
    std::uint32_t peer_count() const override { return outer_->peer_count(); }
    std::size_t queued_received(net::PeerIndex peer) const override { return outer_->queued_received(peer) + queued(peer); }
    std::optional<net::LinkStats> link_stats(net::PeerIndex peer) const override { return outer_->link_stats(peer); }
    net::SendRateReport set_send_rate_limits(net::PeerIndex peer, std::uint32_t min_bps, std::uint32_t max_bps) override {
        return outer_->set_send_rate_limits(peer, min_bps, max_bps);
    }
    std::uint64_t edge_identity(net::PeerIndex peer) const override { return outer_->edge_identity(peer); }
    void fail_repair(net::PeerIndex peer, unsigned code) override { outer_->fail_repair(peer, code); }
private:
    [[nodiscard]] std::size_t queued(net::PeerIndex peer) const {
        return static_cast<std::size_t>(std::count_if(pending_.begin(), pending_.end(), [peer](const auto& frame) { return frame.from == peer; }));
    }
    std::shared_ptr<net::MessageTransport> outer_;
    std::deque<net::Received> pending_;
    std::optional<core::Diagnostic> failure_;
    core::jthread reader_;
};

struct GalacticNewcomer::Preparation {
    std::atomic<bool> cancelled{}, finished{};
    std::optional<core::Result<GalacticLobbyBackend::EntryCampaign>> result; // written before `finished`
};

std::shared_ptr<GalacticNewcomer> GalacticNewcomer::create(GalacticNewcomerRoom room, std::shared_ptr<GalacticLobbyBackend> backend,
    std::function<void(std::string_view)> log) {
    return std::shared_ptr<GalacticNewcomer>(new GalacticNewcomer(std::move(room), std::move(backend), std::move(log)));
}
GalacticNewcomer::GalacticNewcomer(GalacticNewcomerRoom room, std::shared_ptr<GalacticLobbyBackend> backend, std::function<void(std::string_view)> log)
    : room_(std::make_shared<GalacticNewcomerRoom>(std::move(room))), backend_(std::move(backend)), log_(std::move(log)),
      link_(std::make_shared<Link>(room_->transport)) {}
GalacticNewcomer::~GalacticNewcomer() {
    if (preparation_) preparation_->cancelled = true;
}

void GalacticNewcomer::fail(core::Diagnostic error, const bool tell_host) {
    if (view_.stage == GalacticNewcomerStage::failed || view_.stage == GalacticNewcomerStage::launched) return;
    if (preparation_) preparation_->cancelled = true;
    if (tell_host && entry_ && stream_)
        if (const auto frame = net::encode_galactic_seat_end({entry_->epoch, entry_->self, net::GalacticSeatRefusal::entry_refused}))
            static_cast<void>(stream_->send(0, frame.value()));
    if (log_) log_("newcomer-failed code=" + error.code + " reason=" + error.source_id.value_or("none"));
    view_.stage = GalacticNewcomerStage::failed; view_.failure = std::move(error);
}
void GalacticNewcomer::cancel() { fail(newcomer_error(net::GalacticSeatRefusal::cancelled, "You left before you were in the game.")); }

void GalacticNewcomer::answer(const net::GalacticSeatRefusal refusal) {
    if (const auto frame = net::encode_galactic_seat_answer({entry_->epoch, entry_->self, true, refusal}))
        static_cast<void>(stream_->send(0, frame.value())); // the host repeats the entry until it hears this
}
void GalacticNewcomer::adopt_entry(net::GalacticSeatEntry entry) {
    const auto erase = [&] { for (auto& row : entry.rows) net::erase_reconnect_secret(row.key); };
    if (entry_ && entry.epoch <= entry_->epoch) { // a repeat, or one that is over
        erase();
        if (entry.epoch == entry_->epoch) answer(net::GalacticSeatRefusal::none);
        return;
    }
    if (entry_ || entry.rows[entry.self].slot != link_->self() || entry.rows.front().slot != 0) {
        erase();
        fail(newcomer_error(net::GalacticSeatRefusal::entry_refused, "The host gave this seat a second time or gave another one."));
        return;
    }
    auto keys = net::galactic_entry_keys(entry);
    if (!keys) { erase(); fail(keys.error()); return; }
    auth_ = std::make_shared<net::TcpRejoinAuth>(keys.value().auth);
    const auto entered = room_->enter_match(std::move(keys.value().auth), keys.value().pair_epoch, std::move(keys.value().identities));
    erase();
    entry_ = std::move(entry);
    if (!entered) { fail(entered.error()); return; }
    first_base_.emplace(*stream_, *entry_, [this](const net::SetupOffer& offer) { return check_offer(offer); });
    view_.stage = GalacticNewcomerStage::receiving; view_.seat_name = entry_->rows[entry_->self].name;
    if (log_) log_("newcomer-entry epoch=" + std::to_string(entry_->epoch) + " peer=" + std::to_string(entry_->self)
        + " players=" + std::to_string(entry_->rows.size()));
    answer(net::GalacticSeatRefusal::none);
}
void GalacticNewcomer::receive(const net::Received& frame) {
    // The players' ordinary traffic means nothing here: this client gets the state of the match later, with everything before it.
    if (frame.from != 0 || frame.frame.empty()) return;
    if (frame.frame.front() == net::gc_seat_entry_kind) {
        if (auto entry = net::decode_galactic_seat_entry(frame.frame)) adopt_entry(std::move(entry).value());
        else fail(entry.error());
    } else if (frame.frame.front() == net::gc_seat_end_kind) {
        const auto end = net::decode_galactic_seat_end(frame.frame);
        if (end && entry_ && end.value().epoch == entry_->epoch && end.value().peer == entry_->self)
            fail(newcomer_error(end.value().reason, "The host ended your entry into the game."), false);
    } else if (frame.frame.front() == net::gc_recovery_refusal_kind) { // the answer a return gets; here it stands for the first base
        if (frame.frame.size() > 9 && frame.frame[9] == static_cast<std::uint8_t>(net::GalacticRecoveryRefusal::battle_running)) view_.waiting_battle = true;
    } else if (first_base_ && net::GalacticFirstBase::handles(frame.frame)) {
        if (auto received = first_base_->receive(frame, now_ms_); !received) fail(received.error());
    }
}
// Is this the match the entry named? Runs before the host sends the base, so it is quick; prepare_entry derives the rest of the identity.
core::Result<void> GalacticNewcomer::check_offer(const net::SetupOffer& offer) const {
    const auto refuse = [](const net::GalacticSeatRefusal reason, std::string message) {
        return core::Result<void>::failure(newcomer_error(reason, std::move(message)));
    };
    const auto encoded = net::encode_setup_offer(offer);
    if (!encoded) return core::Result<void>::failure(encoded.error());
    bool same = core::sha256(encoded.value()) == entry_->match_identity && entry_->rows.size() >= offer.seats.size();
    for (std::size_t peer = 0; same && peer < offer.seats.size(); ++peer) same = offer.seats[peer].seat == entry_->rows[peer].seat;
    if (!same) return refuse(net::GalacticSeatRefusal::entry_refused, "The setup does not belong to this match.");
    if (auto build = net::validate_online_build(offer.identity.build, std::string(core::build_identity())); !build) return build;
    const auto own = backend_->content_id(), host = net::galactic_content_id(offer.identity.content);
    if (!own.empty() && !host.empty() && own != host)
        return refuse(net::GalacticSeatRefusal::wrong_content, "The host plays with other game or mod files.");
    return core::Result<void>::success();
}
void GalacticNewcomer::service_first_base() {
    if (view_.stage != GalacticNewcomerStage::receiving || !first_base_) return;
    if (auto moving = first_base_->pump(now_ms_); !moving) { fail(moving.error()); return; }
    const auto transfer = first_base_->view();
    view_.received_bytes = transfer.received; view_.total_bytes = transfer.total;
    if (const auto& base = first_base_->base()) {
        if (log_) log_("newcomer-base tick=" + std::to_string(base->tick) + " bytes=" + std::to_string(base->bytes->size()));
        base_tick_ = base->tick;
        if (auto taken = receive_base(base->offer, base->bytes); !taken) fail(taken.error());
    }
}
void GalacticNewcomer::pump(const std::uint64_t now_ms) {
    now_ms_ = now_ms;
    if (view_.stage == GalacticNewcomerStage::failed || view_.stage == GalacticNewcomerStage::launched) return;
    for (unsigned i = 0; i < 256 && view_.stage != GalacticNewcomerStage::failed; ++i) {
        if (stream_) {
            const auto frame = stream_->poll();
            if (!frame) break;
            receive(*frame);
            continue;
        }
        auto raw = link_->poll();
        if (!raw) break;
        if (raw->from != 0) continue;
        auto decoded = net::decode_lobby_frame(raw->frame);
        auto* first = decoded ? std::get_if<net::LobbySetupFrame>(&decoded.value()) : nullptr;
        if (!first || first->frame.empty() || first->frame.front() != net::gc_seat_entry_kind) continue;
        // The host's first frame names the match the later ones belong to, and the entry says which room slot each player has.
        auto entry = net::decode_galactic_seat_entry(first->frame);
        if (!entry) { fail(entry.error()); break; }
        std::vector<net::PeerIndex> slots;
        for (const auto& row : entry.value().rows) slots.push_back(row.slot);
        net::erase_reconnect_secret(raw->frame); net::erase_reconnect_secret(first->frame);
        stream_ = net::open_match_stream(*link_, std::move(first->room), first->revision, first->attempt, std::move(slots));
        adopt_entry(std::move(entry).value());
    }
    if (view_.stage == GalacticNewcomerStage::failed) return;
    if (room_->failure) if (auto error = room_->failure()) { fail(std::move(*error), false); return; }
    if (entry_) {
        if (link_->link(0) == net::LinkState::open) host_lost_ms_.reset();
        else if (!host_lost_ms_) host_lost_ms_ = now_ms;
        else if (now_ms - *host_lost_ms_ >= host_lost_limit_ms) {
            fail(newcomer_error(net::GalacticSeatRefusal::link_lost, "The connection to the host was lost."), false); return;
        }
    }
    service_first_base();
    if (preparation_ && preparation_->finished.load(std::memory_order_acquire)) finish_preparation();
}

core::Result<void> GalacticNewcomer::receive_base(net::SetupOffer offer, std::shared_ptr<const std::vector<std::uint8_t>> base) {
    const auto refuse = [](std::string message) {
        return core::Result<void>::failure(newcomer_error(net::GalacticSeatRefusal::entry_refused, std::move(message)));
    };
    if (view_.stage != GalacticNewcomerStage::receiving || preparation_ || !base || base->empty()) return refuse("No first state of the game is expected now.");
    if (auto checked = check_offer(offer); !checked) return checked;
    offer_ = std::move(offer); base_ = std::move(base);
    view_.stage = GalacticNewcomerStage::preparing;
    preparation_ = std::make_shared<Preparation>();
    std::vector<campaign::MpExtraSeat> added; // seats the match got after it started; a row nobody has played in is none
    for (std::size_t peer = offer_->seats.size(); peer < entry_->rows.size(); ++peer)
        if (entry_->rows[peer].player) added.push_back({entry_->rows[peer].player, entry_->rows[peer].seat, false, false});
    lan_detail::drain_workers().start(std::function<void()>([job = preparation_, backend = backend_, offer = *offer_, base = base_,
        seat = entry_->rows[entry_->self].seat, added = std::move(added)] {
        job->result.emplace(backend->prepare_entry(offer, *base, seat, &job->cancelled, added));
        job->finished.store(true, std::memory_order_release);
    }));
    return core::Result<void>::success();
}
void GalacticNewcomer::finish_preparation() {
    if (view_.stage != GalacticNewcomerStage::preparing) return;
    if (!*preparation_->result) { fail(preparation_->result->error()); return; }
    if (base_tick_ && *base_tick_ != preparation_->result->value().base_tick) {
        fail(newcomer_error(net::GalacticSeatRefusal::entry_refused, "The first state of the game is not the one the host named.")); return;
    }
    const auto seats = preparation_->result->value().agreement->session->galaxy().seats();
    for (const auto& row : entry_->rows)
        if ((row.player || !row.away) && std::none_of(seats.begin(), seats.end(), [&](const auto& seat) { return seat.seat_id == row.seat && seat.kind == sim::SeatKind::human; })) {
            fail(newcomer_error(net::GalacticSeatRefusal::entry_refused, "The state of the game does not hold every player.")); return;
        }
    if (log_) log_("newcomer-prepared tick=" + std::to_string(preparation_->result->value().base_tick));
    view_.stage = GalacticNewcomerStage::ready;
}

GalacticLanOptions GalacticNewcomer::match_options() const {
    GalacticLanOptions options;
    const auto slots = std::make_shared<std::vector<net::PeerIndex>>(); // by match peer; grows with the table, on the simulation thread
    auto& own = options.entry.emplace();
    own.epoch = entry_->epoch; own.lineage = entry_->lineage; own.player = entry_->rows[entry_->self].player;
    for (const auto& row : entry_->rows) {
        slots->push_back(row.slot);
        options.seats.push_back({row.seat, true});
        options.chat_labels.push_back({row.name, row.colour});
        if (row.away) own.away.push_back(row.seat);
    }
    options.recovery_offer = offer_; options.initial_checkpoint = base_;
    options.input_delay = entry_->input_delay; options.final_tick_count = offer_->final_tick_count;
    options.diagnostic_sink = log_;
    const auto room = room_; const auto auth = auth_;
    // By match peer; a peer outside the match has no slot.
    const auto by_slot = [slots](const std::function<bool(net::PeerIndex)>& ask, const bool otherwise) -> std::function<bool(net::PeerIndex)> {
        return [slots, ask, otherwise](const net::PeerIndex peer) { return ask && peer < slots->size() ? ask((*slots)[peer]) : otherwise; };
    };
    net::MeshIncidentOptions mesh;
    mesh.relay_failed = by_slot(room->relay_failed, true); mesh.relay_holds = by_slot(room->seat_kept, false);
    mesh.relay_released = by_slot(room->seat_released, false); mesh.repair_open = room->repair_open;
    mesh.seal = [slots, auth, self = room->transport->self()](const net::PeerIndex by, const net::PeerIndex to,
        const std::uint64_t incident, const std::span<const std::uint8_t> statement) -> std::optional<net::MeshSeal> {
        if (by >= slots->size() || to >= slots->size() || by == to) return std::nullopt;
        const auto other = (*slots)[by] == self ? (*slots)[to] : (*slots)[by];
        if (((*slots)[by] != self && (*slots)[to] != self) || other >= auth->seat_tokens.size()) return std::nullopt;
        return net::mesh_seal(auth->seat_tokens[other], auth->match_identity, by, to, incident, statement);
    };
    if (room->relayed) options.mesh = online_room_mesh(std::move(mesh), true);
    // What the lobby sets for a room that starts together.
    options.configure_session = [relayed = room->relayed](net::SessionOptions& session) {
        session.keep_admission_tick_open = true;
        lan_detail::configure_input_timing(session, relayed, net::LobbyGameMode::galactic);
    };
    options.repair_recovery_links = [room, auth] { return room->repair_links(*auth); };
    options.restart_recovery_repair = room->restart_repair; options.recovery_repair_refusal = room->repair_refusal;
    options.recovery_peer_released = by_slot(room->seat_released, false); options.recovery_peer_attached = by_slot(room->seat_attached, false);
    options.quarantine_recovery_peer = [room, slots](const net::PeerIndex peer) { if (peer < slots->size() && room->close_seat) room->close_seat((*slots)[peer]); };
    options.acceptance_drop_links = room->drop_links;
    // Every match option outlives the match's session: this one also keeps the streams the match borrows.
    options.final_output_drained = [room, link = link_, stream = stream_] { return !room->output_drained || room->output_drained(); };
    options.link_route = [room, slots](const net::PeerIndex peer) {
        return room->route && peer < slots->size() ? room->route((*slots)[peer]) : presentation::ui::NetRouteInfo{};
    };
    // Somebody else may come in later, on another free seat.
    auto& places = options.room.emplace();
    places.slots = *slots; places.size = room->transport->peer_count();
    places.identity = [room, slots](const net::PeerIndex peer) { return room->identity && peer < slots->size() ? room->identity((*slots)[peer]) : std::string{}; };
    places.hand_over = [room, auth, slots](const net::GalacticSeatHandover& row) -> core::Result<void> {
        if (row.peer >= slots->size() || (*slots)[row.peer] >= auth->seat_tokens.size())
            return core::Result<void>::failure(lan_detail::diagnostic("EAWR-NET-1790", "The handed-over seat is not in this match."));
        auto handed = room->hand_over({(*slots)[row.peer], row.identity, row.key, row.epoch});
        if (handed) auth->seat_tokens[(*slots)[row.peer]] = row.key;
        return handed;
    };
    // Or on a new row of the table.
    options.open_seat_row = [stream = stream_, slots](const net::PeerIndex row, const std::uint32_t slot) -> core::Result<void> {
        if (row != slots->size()) return core::Result<void>::failure(lan_detail::diagnostic("EAWR-NET-1790", "The new row is not the next one of this match."));
        if (auto added = net::add_match_stream_peer(*stream, slot); !added) return core::Result<void>::failure(added.error());
        slots->push_back(slot);
        return core::Result<void>::success();
    };
    return options;
}

std::shared_ptr<GalacticLaunch> GalacticNewcomer::take_launch() {
    if (view_.stage != GalacticNewcomerStage::ready) return {};
    first_base_.reset(); // the match reads the stream from here on
    const auto& campaign = preparation_->result->value();
    auto launch = std::make_shared<GalacticLaunch>();
    launch->options = campaign.options; launch->difficulty_level = backend_->difficulty_level(campaign.options);
    launch->plan = campaign.agreement->plan;
    launch->owner = std::make_shared<platform::PreparedLiveAgreement>();
    launch->owner->session = campaign.agreement->session; launch->owner->initial_tick = campaign.base_tick;
    launch->owner->load_notes = campaign.agreement->load_notes;
    launch->saved_campaign = backend_->save_campaign_source(campaign.options);
    launch->services = backend_->runtime_services();
    launch->recovery_factory = [backend = backend_, offer = *offer_](const std::size_t workers) { return backend->recovery_factory(offer, workers); };
    const auto seats = campaign.agreement->session->galaxy().seats();
    launch->roster.host = 0; launch->roster.phase = net::LobbyPhase::committed;
    for (const auto& row : entry_->rows) {
        const auto held = std::find_if(seats.begin(), seats.end(), [&](const auto& value) { return value.seat_id == row.seat; });
        if (held == seats.end()) continue; // a row nobody has played in is no player
        net::LobbySeat seat;
        seat.peer = row.slot; seat.seat = row.seat; seat.player = held->player;
        const auto faction = std::find_if(campaign.options.rows.begin(), campaign.options.rows.end(), [&](const auto& value) { return value.player == seat.player; });
        seat.selection.name = row.name; seat.selection.colour = row.colour;
        if (faction != campaign.options.rows.end()) seat.selection.faction = faction->faction;
        if (!row.name.empty()) launch->seating.push_back({row.seat, row.name});
        launch->roster.seats.push_back(std::move(seat));
    }
    for (const auto& saved : campaign.seat_names)
        if (std::none_of(entry_->rows.begin(), entry_->rows.end(), [&](const auto& row) { return row.seat == saved.seat; }))
            launch->seating.push_back({saved.seat, saved.name});
    launch->seat = entry_->rows[entry_->self].seat.value;
    launch->match = std::make_shared<GalacticLanMatch>(*stream_, match_options());
    launch->finish_load_transport = [self = shared_from_this()]() -> core::Result<void> {
        if (auto failure = self->link_->release()) return core::Result<void>::failure(std::move(*failure));
        return core::Result<void>::success();
    };
    view_.stage = GalacticNewcomerStage::launched;
    link_->hold();
    return launch;
}
} // namespace eawr::presentation::godot_backend
