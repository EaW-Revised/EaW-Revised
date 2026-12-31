#include "galactic_seat_door.hpp"
#include "lan_match_internal.hpp"
#include "eawr/net/network_introduction.hpp"

#include <algorithm>
#include <functional>

namespace eawr::presentation::godot_backend {
namespace {
class RelayDoor final : public GalacticDoorRelay {
public:
    RelayDoor(net::NetworkIntroductionOptions options, std::weak_ptr<net::NetworkGnsRoom> room) : options_(std::move(options)), room_(std::move(room)) {}
    Support supported() override {
        if (!probe_) {
            // On a connection of its own: an older relay answers an unknown message by closing the connection it came on.
            auto work = std::make_shared<std::packaged_task<core::Result<net::SeatClaimSupport>()>>(
                [options = options_] { return net::NetworkSeatClaim::probe(options); });
            probe_ = work->get_future().share();
            lan_detail::drain_workers().start(std::function<void()>([work] { (*work)(); }));
        }
        if (probe_->wait_for(std::chrono::seconds(0)) != std::future_status::ready) return Support::pending;
        const auto& result = probe_->get();
        if (result) return Support::ready;
        if (result.error().code == "EAWR-NET-1521") return Support::unsupported;
        if (options_.log) options_.log("claim-probe", "retry " + result.error().code);
        probe_.reset();
        return Support::retry;
    }
    bool confirmed(const bool on, const std::uint32_t seats) const override {
        const auto room = room_.lock();
        return room && room->status() && room->claims_allowed() == std::pair{on, seats};
    }
    bool allow(const bool on, const std::uint32_t free_seats, const net::SeatOfferList& offers) override {
        const auto room = room_.lock();
        return room && supported() == Support::ready && room->allow_claims(probe_->get().value(), on, free_seats, offers);
    }
    std::optional<net::SeatClaimNotice> next_claim() override { const auto room = room_.lock(); return room ? room->next_claim() : std::nullopt; }
    std::optional<net::SeatClaimClosed> next_closed() override { const auto room = room_.lock(); return room ? room->next_claim_closed() : std::nullopt; }
    void accept(const std::uint32_t number, const net::PeerIndex slot) override { if (const auto room = room_.lock()) static_cast<void>(room->accept_claim(number, slot)); }
    void refuse(const std::uint32_t number, const net::SeatClaimRefusal reason) override {
        if (const auto room = room_.lock()) static_cast<void>(room->refuse_claim(number, reason));
    }
private:
    net::NetworkIntroductionOptions options_;
    std::weak_ptr<net::NetworkGnsRoom> room_; // the transport owns it
    std::optional<std::shared_future<core::Result<net::SeatClaimSupport>>> probe_;
};
} // namespace
std::unique_ptr<GalacticDoorRelay> make_door_relay(net::NetworkIntroductionOptions options, std::weak_ptr<net::NetworkGnsRoom> room) {
    return std::make_unique<RelayDoor>(std::move(options), std::move(room));
}

GalacticSeatDoor::GalacticSeatDoor(std::unique_ptr<GalacticDoorRelay> relay, GalacticDoorMatch match) : relay_(std::move(relay)), match_(std::move(match)) {}
GalacticSeatDoor::~GalacticSeatDoor() = default;

void GalacticSeatDoor::set_open(const bool open) {
    if (open_ != open) {
        listing_ = Listing::ok;
        retry_at_ = 0;
        retry_delay_ = 5'000;
        unconfirmed_since_.reset();
    }
    open_ = open;
    if (open || !claim_) return;
    if (answer_) { match_.cancel(asked_seat_); answer_.reset(); }
    refuse_now();
}
void GalacticSeatDoor::drop_request() { claim_.reset(); request_.reset(); opening_.reset(); }
void GalacticSeatDoor::refuse_now(const net::SeatClaimRefusal reason) {
    relay_->refuse(claim_->number, reason);
    drop_request();
}
// Each faction once: a seat somebody left comes first, as the match itself offers it before one more seat.
std::vector<net::SeatOffer> GalacticSeatDoor::offers(const GalacticLanView& view) const {
    std::vector<net::SeatOffer> rows;
    const auto add = [&](const std::vector<sim::galactic::PlayerId>& factions, const net::SeatOfferKind kind) {
        for (const auto faction : factions) {
            if (!faction || rows.size() == net::max_seat_offers
                || std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.faction == faction; })) continue;
            const auto named = std::find_if(match_.factions.begin(), match_.factions.end(), [&](const auto& row) { return row.first == faction; });
            rows.push_back({faction, named == match_.factions.end() ? std::string{} : named->second, kind});
        }
    };
    add(view.free_seat_factions, net::SeatOfferKind::free_seat);
    add(view.shared_factions, net::SeatOfferKind::beside_players);
    add(view.computer_factions, net::SeatOfferKind::computer);
    return rows;
}
bool GalacticSeatDoor::on_offer(const sim::galactic::PlayerId faction, const net::SeatOfferKind kind) const {
    return std::any_of(offers_.begin(), offers_.end(), [&](const auto& row) { return row.faction == faction && row.kind == kind; });
}
void GalacticSeatDoor::ask_match(const sim::SeatId seat, const sim::galactic::PlayerId faction) {
    const auto colour = std::find_if(match_.colours.begin(), match_.colours.end(), [&](const auto& row) { return row.first == seat; });
    asked_seat_ = seat;
    answer_ = match_.accept({seat, claim_->identity, claim_->name, colour == match_.colours.end() ? 0U : colour->second, claim_->build, claim_->content, faction});
}
// The match offers the row once everybody who plays holds it.
void GalacticSeatDoor::pump_opening(const std::uint64_t now_ms) {
    if (!opening_) return;
    if (!opening_->since) opening_->since = now_ms;
    if (!vacant_.empty() && std::find(offered_.begin(), offered_.end(), opening_->faction) != offered_.end()) {
        const auto [faction, kind] = std::pair{opening_->faction, opening_->kind};
        opening_.reset();
        // The host said yes to a place beside players, or to the computer's: not to the other one.
        if (on_offer(faction, kind)) ask_match(vacant_.front(), faction);
        else refuse_now(net::SeatClaimRefusal::faction_taken);
        return;
    }
    const bool refused = opening_->row.valid() && opening_->row.wait_for(std::chrono::seconds(0)) == std::future_status::ready && !opening_->row.get();
    if (refused || now_ms - std::min(now_ms, *opening_->since) >= open_row_ms) refuse_now();
}

void GalacticSeatDoor::update_listing(const Told& wanted, const std::uint64_t now_ms) {
    if (told_ == wanted) {
        if (relay_->confirmed(wanted.on, wanted.seats)) {
            listing_ = wanted.on && wanted.seats == 0 ? Listing::no_seats : Listing::ok;
            unconfirmed_since_.reset();
            return;
        }
        // The room client replays the last setting on reconnect. Allow time for its acknowledgement before resending.
        if (!unconfirmed_since_) unconfirmed_since_ = now_ms;
        if (now_ms - std::min(now_ms, *unconfirmed_since_) < 5'000) return;
        listing_ = Listing::retrying;
    }
    if (relay_->allow(wanted.on, wanted.seats, {match_.campaign, match_.build, match_.content, wanted.offers})) {
        told_ = wanted;
        unconfirmed_since_ = now_ms;
    } else listing_ = Listing::retrying;
}

void GalacticSeatDoor::pump(const GalacticLanView& view, const std::uint64_t now_ms) {
    if (view.phase == GalacticLanPhase::ended) set_open(false);
    // Rooms start closed. Ask only on opt-in, then keep servicing a previously advertised room even after closing it.
    if ((!open_ && !told_) || now_ms < retry_at_) return;
    using Support = GalacticDoorRelay::Support;
    switch (relay_->supported()) {
    case Support::pending: return;
    case Support::unsupported: listing_ = Listing::unsupported; return;
    case Support::retry:
        // A dropped probe (e.g. several browsers sharing a router) says nothing about the relay's protocol.
        listing_ = Listing::retrying;
        retry_at_ = now_ms + retry_delay_;
        retry_delay_ = std::min<std::uint64_t>(retry_delay_ * 2, 30'000);
        return;
    case Support::ready: break;
    }
    free_ = view.free_seats; free_factions_ = view.free_seat_factions; vacant_ = view.vacant_seats; spare_slot_ = view.spare_slot;
    offered_ = view.shared_factions; offered_.insert(offered_.end(), view.computer_factions.begin(), view.computer_factions.end());
    offers_ = open_ ? offers(view) : std::vector<net::SeatOffer>{};
    const Told wanted{open_, open_ ? static_cast<std::uint32_t>(free_.size()) + view.shared_places : 0U, offers_};
    // While a row opens the match offers nothing for a moment: who looks just then is not told that the game is full.
    if (!opening_ || !wanted.on) update_listing(wanted, now_ms);

    // First what ended: a claim that is over must not leave a seat handed to nobody.
    while (const auto closed = relay_->next_closed()) {
        if (closed->number == given_) {
            given_ = 0;
            if (!closed->reason.empty()) match_.cancel(given_seat_); // the relay did not give the seat away after all
        }
        if (claim_ && claim_->number == closed->number) { // gone, or the relay's time is up
            if (answer_) { match_.cancel(asked_seat_); answer_.reset(); } // the players are still being asked: the seat is free again at once
            drop_request();
        }
    }
    if (answer_ && answer_->wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto answer = answer_->get(); answer_.reset();
        if (!claim_) { if (answer.refusal == net::GalacticSeatRefusal::none) match_.cancel(answer.seat); }
        else {
            if (answer.refusal == net::GalacticSeatRefusal::none) { given_ = claim_->number; given_seat_ = answer.seat; relay_->accept(claim_->number, answer.room_slot); }
            else relay_->refuse(claim_->number, answer.refusal == net::GalacticSeatRefusal::wrong_build ? net::SeatClaimRefusal::other_build
                : answer.refusal == net::GalacticSeatRefusal::wrong_content ? net::SeatClaimRefusal::other_content
                : answer.refusal == net::GalacticSeatRefusal::seat_taken ? net::SeatClaimRefusal::faction_taken : net::SeatClaimRefusal::not_now);
            drop_request();
        }
    }
    pump_opening(now_ms);
    while (auto claim = relay_->next_claim()) {
        const bool busy = claim_ || answer_ || offers_.empty() || !wanted.on;
        if (claim->build != match_.build) relay_->refuse(claim->number, net::SeatClaimRefusal::other_build);
        else if (claim->content != match_.content) relay_->refuse(claim->number, net::SeatClaimRefusal::other_content);
        else if (busy || !net::galactic_seat_name_valid(claim->name) || !net::galactic_seat_identity_valid(claim->identity))
            relay_->refuse(claim->number, net::SeatClaimRefusal::not_now);
        else if (!on_offer(claim->faction, claim->kind)) relay_->refuse(claim->number, net::SeatClaimRefusal::faction_taken); // the relay's list was older
        else { asked_ms_ = now_ms; request_ = Request{claim->name, claim->number, answer_ms, false, claim->faction, claim->kind}; claim_ = std::move(*claim); }
    }
    if (!request_ || request_->answering) return;
    const auto passed = now_ms - std::min(now_ms, asked_ms_);
    request_->remaining_ms = answer_ms - std::min(passed, answer_ms);
    if (request_->remaining_ms == 0 || !wanted.on) refuse(); // no answer is a no
    else if (offers_.empty()) refuse_now(); // the seat's player came back, and there is nothing else
    else if (!on_offer(request_->faction, request_->kind)) refuse_now(net::SeatClaimRefusal::faction_taken); // the person may choose again
}
void GalacticSeatDoor::accept() {
    if (!request_ || request_->answering) return;
    const auto [faction, kind] = std::pair{request_->faction, request_->kind};
    const auto taken = net::SeatClaimRefusal::faction_taken; // the host said yes, so this is no refusal the person has to wait after
    if (kind == net::SeatOfferKind::free_seat) {
        for (std::size_t row = 0; row < free_.size() && row < free_factions_.size(); ++row) if (free_factions_[row] == faction) {
            request_->answering = true;
            ask_match(free_[row], {});
            return;
        }
        return refuse_now(taken);
    }
    if (!on_offer(faction, kind) || (vacant_.empty() && (!spare_slot_ || !match_.open_row))) return refuse_now(taken);
    request_->answering = true;
    if (!vacant_.empty()) ask_match(vacant_.front(), faction);
    else opening_ = Opening{match_.open_row(*spare_slot_), faction, kind, std::nullopt};
}
void GalacticSeatDoor::refuse() {
    if (!request_ || request_->answering) return;
    relay_->refuse(claim_->number, net::SeatClaimRefusal::refused);
    drop_request();
}
void GalacticSeatDoor::cancel_entry(const sim::SeatId seat) { match_.cancel(seat); }
} // namespace eawr::presentation::godot_backend
