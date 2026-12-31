#include "eawr/net/mesh_incident.hpp"
#include "eawr/net/reconnect.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <string_view>
#include <tuple>
#include <utility>

namespace eawr::net {
namespace {
using Bytes = std::vector<std::uint8_t>;
constexpr MeshSeats all_seats = static_cast<MeshSeats>((1U << max_match_seats) - 1U);
// The policy's fixed decision window after the repair grace (mesh_policy.hpp).
constexpr std::chrono::milliseconds decision_window{10'000};
// A sender cannot claim an incident older than this: ten minutes is far beyond any pledge deadline.
constexpr std::uint32_t max_elapsed_ms = 10U * 60U * 1000U;
// No window is added this late: past max_elapsed_ms the seats could no longer tell each other the incident's age.
constexpr std::chrono::milliseconds extension_limit{max_elapsed_ms - 60'000};
// A smoothed RTT above this is not a measurement of an interactive game link.
constexpr std::uint32_t max_rtt_ms = mesh_rtt_unmeasured;
constexpr std::size_t report_size = 1 + 8 + 8 + 2 + 2 + 2 + 2 + 2 + 4 + 4 * max_match_seats;

// Zero is the steady-state report. Keep the maximum out of both recovery and live incidents.
constexpr auto last_incident = std::numeric_limits<std::uint64_t>::max() - 1;
constexpr std::uint64_t next_incident(std::uint64_t current) {
    return current >= last_incident ? 1 : current + 1;
}

core::Diagnostic diagnostic(std::string_view code, std::string message) {
    core::Diagnostic result;
    result.code = code; result.message = std::move(message);
    return result;
}
template<class T> core::Result<T> refused(std::string message) {
    return core::Result<T>::failure(diagnostic(mesh_errors::malformed, std::move(message)));
}
void put(Bytes& bytes, std::uint64_t value, unsigned width) {
    for (unsigned index = 0; index < width; ++index) bytes.push_back(static_cast<std::uint8_t>(value >> (index * 8U)));
}
bool get(std::span<const std::uint8_t>& bytes, std::uint64_t& value, unsigned width) {
    if (bytes.size() < width) return false;
    value = 0;
    for (unsigned index = 0; index < width; ++index) value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8U);
    bytes = bytes.subspan(width);
    return true;
}
bool valid_masks(MeshSeats open, MeshSeats failed) {
    return (open & ~all_seats) == 0 && (failed & ~all_seats) == 0 && (open & failed) == 0;
}
void put_decision(Bytes& bytes, const MeshLossDecision& decision) {
    put(bytes, decision.incident, 8); put(bytes, decision.decider, 1);
    put(bytes, decision.active, 2); put(bytes, decision.reported, 2); put(bytes, decision.survivors, 2);
    put(bytes, decision.rejoin_allowed ? 1 : 0, 1);
    put(bytes, static_cast<std::uint8_t>(decision.rule), 1); put(bytes, static_cast<std::uint8_t>(decision.outcome), 1);
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (!(decision.reported & mesh_seat(seat))) continue;
        const auto& row = decision.reports[seat];
        put(bytes, row.revision, 8); put(bytes, row.open, 2); put(bytes, row.relay_failed, 2);
    }
}
bool get_decision(std::span<const std::uint8_t>& bytes, MeshLossDecision& decision) {
    std::uint64_t incident{}, decider{}, active{}, reported{}, survivors{}, rejoin{}, rule{}, outcome{};
    if (!get(bytes, incident, 8) || !get(bytes, decider, 1) || !get(bytes, active, 2) || !get(bytes, reported, 2)
        || !get(bytes, survivors, 2) || !get(bytes, rejoin, 1) || !get(bytes, rule, 1) || !get(bytes, outcome, 1)
        || incident == 0 || decider >= max_match_seats || (active & ~all_seats) || (reported & ~active) || (survivors & ~active)
        || rejoin > 1 || rule > 1 || outcome > 1) return false;
    decision = {};
    decision.incident = incident; decision.decider = static_cast<PeerIndex>(decider);
    decision.active = static_cast<MeshSeats>(active); decision.reported = static_cast<MeshSeats>(reported);
    decision.survivors = static_cast<MeshSeats>(survivors); decision.rejoin_allowed = rejoin != 0;
    decision.rule = static_cast<MeshLossRule>(rule); decision.outcome = static_cast<MeshLossOutcome>(outcome);
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (!(decision.reported & mesh_seat(seat))) continue;
        std::uint64_t revision{}, open{}, failed{};
        if (!get(bytes, revision, 8) || !get(bytes, open, 2) || !get(bytes, failed, 2) || revision == 0
            || !valid_masks(static_cast<MeshSeats>(open), static_cast<MeshSeats>(failed))) return false;
        auto& row = decision.reports[seat];
        row.incident = incident; row.revision = revision;
        row.open = static_cast<MeshSeats>(open); row.relay_failed = static_cast<MeshSeats>(failed);
    }
    return true;
}
bool put_seals(Bytes& bytes, const MeshSeals& seals, MeshSeats allowed) {
    MeshSeats sealed{};
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) if (seals[seat]) sealed = static_cast<MeshSeats>(sealed | mesh_seat(seat));
    if (sealed & ~allowed) return false;
    put(bytes, sealed, 2);
    for (const auto& seal : seals) if (seal) bytes.insert(bytes.end(), seal->begin(), seal->end());
    return true;
}
bool get_seals(std::span<const std::uint8_t>& bytes, MeshSeals& seals, MeshSeats allowed) {
    std::uint64_t sealed{};
    if (!get(bytes, sealed, 2) || (sealed & ~static_cast<std::uint64_t>(allowed))
        || bytes.size() < static_cast<std::size_t>(std::popcount(sealed)) * std::tuple_size_v<MeshSeal>) return false;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (!(sealed & mesh_seat(seat))) continue;
        auto& seal = seals[seat].emplace();
        std::copy_n(bytes.begin(), seal.size(), seal.begin());
        bytes = bytes.subspan(seal.size());
    }
    return true;
}
// What a seal covers: the frame without the seals and their mask.
Bytes pledge_statement(const MeshLossDecision& decision, MeshSeats present) {
    Bytes bytes{mesh_pledge_kind};
    put_decision(bytes, decision); put(bytes, present, 2);
    return bytes;
}
Bytes confirmation_statement(const MeshLossConfirmation& confirmation) {
    Bytes bytes{mesh_confirm_kind};
    put_decision(bytes, confirmation.proposal);
    put(bytes, confirmation.pledges, 2); put(bytes, confirmation.survivors, 2);
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
        if (confirmation.pledges & mesh_seat(seat)) put(bytes, confirmation.present[seat], 2);
    return bytes;
}
std::uint32_t round_up_ms(std::chrono::microseconds value) {
    if (value.count() < 0) return 0;
    const auto micros = static_cast<std::uint64_t>(value.count());
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(micros / 1000 + (micros % 1000 != 0 ? 1U : 0U), max_rtt_ms));
}
} // namespace

core::Result<Bytes> encode_mesh_report(const MeshLinkReport& report, std::uint32_t elapsed_ms, MeshSeats active, MeshSeats released,
    MeshSeats ejected) {
    if (!valid_masks(report.open, report.relay_failed) || (active & ~all_seats)
        || ((report.open | report.relay_failed | released | ejected) & ~active)
        || elapsed_ms > max_elapsed_ms
        || std::any_of(report.rtt_ms.begin(), report.rtt_ms.end(), [](auto rtt) { return rtt > max_rtt_ms; }))
        return refused<Bytes>("invalid link report");
    Bytes frame{mesh_report_kind};
    put(frame, report.incident, 8); put(frame, report.revision, 8); put(frame, report.open, 2); put(frame, report.relay_failed, 2);
    put(frame, active, 2); put(frame, released, 2); put(frame, ejected, 2); put(frame, elapsed_ms, 4);
    for (const auto rtt : report.rtt_ms) put(frame, rtt, 4);
    return core::Result<Bytes>::success(std::move(frame));
}
core::Result<MeshReportFrame> decode_mesh_report(std::span<const std::uint8_t> frame) {
    if (frame.size() != report_size || frame.front() != mesh_report_kind) return refused<MeshReportFrame>("link report has an invalid size or kind");
    frame = frame.subspan(1);
    MeshReportFrame result;
    std::uint64_t incident{}, revision{}, open{}, failed{}, active{}, released{}, ejected{}, elapsed{};
    if (!get(frame, incident, 8) || !get(frame, revision, 8) || !get(frame, open, 2) || !get(frame, failed, 2) || !get(frame, active, 2)
        || !get(frame, released, 2) || !get(frame, ejected, 2) || !get(frame, elapsed, 4)
        || !valid_masks(static_cast<MeshSeats>(open), static_cast<MeshSeats>(failed))
        || (active & ~all_seats) || ((open | failed | released | ejected) & ~active) || elapsed > max_elapsed_ms)
        return refused<MeshReportFrame>("invalid link report");
    result.report.incident = incident; result.report.revision = revision;
    result.report.open = static_cast<MeshSeats>(open); result.report.relay_failed = static_cast<MeshSeats>(failed);
    result.elapsed_ms = static_cast<std::uint32_t>(elapsed); result.active = static_cast<MeshSeats>(active);
    result.released = static_cast<MeshSeats>(released);
    result.ejected = static_cast<MeshSeats>(ejected);
    for (auto& rtt : result.report.rtt_ms) {
        std::uint64_t value{};
        if (!get(frame, value, 4) || value > max_rtt_ms) return refused<MeshReportFrame>("invalid link report round trip");
        rtt = static_cast<std::uint32_t>(value);
    }
    return core::Result<MeshReportFrame>::success(std::move(result));
}
core::Result<Bytes> encode_mesh_proposal(const MeshLossDecision& decision) {
    if ((decision.active & ~all_seats) || decision.decider >= max_match_seats) return refused<Bytes>("invalid pair-loss proposal");
    Bytes frame{mesh_proposal_kind};
    put_decision(frame, decision);
    return core::Result<Bytes>::success(std::move(frame));
}
core::Result<MeshLossDecision> decode_mesh_proposal(std::span<const std::uint8_t> frame) {
    MeshLossDecision decision;
    if (frame.empty() || frame.front() != mesh_proposal_kind) return refused<MeshLossDecision>("pair-loss proposal has an invalid kind");
    frame = frame.subspan(1);
    if (!get_decision(frame, decision) || !frame.empty()) return refused<MeshLossDecision>("invalid pair-loss proposal");
    return core::Result<MeshLossDecision>::success(std::move(decision));
}
core::Result<Bytes> encode_mesh_pledge(const MeshPledge& pledge) {
    const auto active = pledge.decision.active;
    if ((active & ~all_seats) || pledge.decision.decider >= max_match_seats || (pledge.present & ~active)) return refused<Bytes>("invalid pair-loss pledge");
    auto frame = pledge_statement(pledge.decision, pledge.present);
    if (!put_seals(frame, pledge.seals, active)) return refused<Bytes>("invalid pair-loss pledge");
    return core::Result<Bytes>::success(std::move(frame));
}
core::Result<MeshPledge> decode_mesh_pledge(std::span<const std::uint8_t> frame) {
    MeshPledge pledge;
    std::uint64_t present{};
    if (frame.empty() || frame.front() != mesh_pledge_kind) return refused<MeshPledge>("pair-loss pledge has an invalid kind");
    frame = frame.subspan(1);
    if (!get_decision(frame, pledge.decision) || !get(frame, present, 2) || (present & ~static_cast<std::uint64_t>(pledge.decision.active))
        || !get_seals(frame, pledge.seals, pledge.decision.active) || !frame.empty()) return refused<MeshPledge>("invalid pair-loss pledge");
    pledge.present = static_cast<MeshSeats>(present);
    return core::Result<MeshPledge>::success(std::move(pledge));
}
core::Result<Bytes> encode_mesh_confirmation(const MeshLossConfirmation& confirmation, const MeshSealRows& seals) {
    const auto active = confirmation.proposal.active;
    if ((confirmation.pledges & ~active) || (confirmation.survivors & ~active)) return refused<Bytes>("invalid pair-loss confirmation");
    auto frame = confirmation_statement(confirmation);
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        const bool pledged = (confirmation.pledges & mesh_seat(seat)) != 0;
        if ((confirmation.present[seat] & ~(pledged ? active : MeshSeats{}))
            || (!pledged && std::any_of(seals[seat].begin(), seals[seat].end(), [](const auto& seal) { return seal.has_value(); }))
            || (pledged && !put_seals(frame, seals[seat], static_cast<MeshSeats>(active & ~mesh_seat(seat)))))
            return refused<Bytes>("invalid pair-loss confirmation");
    }
    return core::Result<Bytes>::success(std::move(frame));
}
core::Result<MeshConfirmationFrame> decode_mesh_confirmation(std::span<const std::uint8_t> frame) {
    MeshConfirmationFrame result;
    auto& confirmation = result.confirmation;
    std::uint64_t pledges{}, survivors{};
    if (frame.empty() || frame.front() != mesh_confirm_kind) return refused<MeshConfirmationFrame>("pair-loss confirmation has an invalid kind");
    frame = frame.subspan(1);
    if (!get_decision(frame, confirmation.proposal) || !get(frame, pledges, 2) || !get(frame, survivors, 2))
        return refused<MeshConfirmationFrame>("invalid pair-loss confirmation");
    const std::uint64_t active = confirmation.proposal.active;
    if ((pledges & ~active) || (survivors & ~active)) return refused<MeshConfirmationFrame>("invalid pair-loss confirmation");
    confirmation.pledges = static_cast<MeshSeats>(pledges); confirmation.survivors = static_cast<MeshSeats>(survivors);
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        std::uint64_t present{};
        if (!(pledges & mesh_seat(seat))) continue;
        if (!get(frame, present, 2) || (present & ~active)) return refused<MeshConfirmationFrame>("invalid pair-loss confirmation");
        confirmation.present[seat] = static_cast<MeshSeats>(present);
    }
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
        if ((pledges & mesh_seat(seat)) && !get_seals(frame, result.seals[seat], static_cast<MeshSeats>(active & ~std::uint64_t{mesh_seat(seat)})))
            return refused<MeshConfirmationFrame>("invalid pair-loss confirmation");
    if (!frame.empty()) return refused<MeshConfirmationFrame>("invalid pair-loss confirmation");
    return core::Result<MeshConfirmationFrame>::success(std::move(result));
}
MeshSeal mesh_seal(const std::array<std::uint8_t, 32>& pair_key, const std::array<std::uint8_t, 32>& match,
    const PeerIndex by, const PeerIndex to, const std::uint64_t incident, const std::span<const std::uint8_t> statement) {
    // Its own domain: a seal is never a proof of a replaced link (RejoinLinkProof) made with the same key, nor the reverse.
    constexpr std::string_view domain = "EAWR-mesh-agreement-v1";
    Bytes text(domain.begin(), domain.end());
    text.insert(text.end(), match.begin(), match.end());
    put(text, by, 4); put(text, to, 4);
    return rejoin_authenticator(pair_key, core::sha256(text), to + 1, incident, core::sha256(statement), false);
}

MeshIncident::MeshIncident(MessageTransport& transport, MeshSeats active, MeshIncidentOptions options)
    : transport_(&transport), options_(std::move(options)), self_(transport.self()), active_(static_cast<MeshSeats>(active & all_seats)) {
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
        if (seat != self_ && (active_ & mesh_seat(seat)) && transport_->link(seat) == LinkState::open)
            was_open_ = static_cast<MeshSeats>(was_open_ | mesh_seat(seat));
}

core::Diagnostic MeshIncident::malformed(std::string message) const { return diagnostic(mesh_errors::malformed, std::move(message)); }

MeshIncident::Time MeshIncident::round_deadline() const {
    return round_ == 0 ? options_.repair_grace + decision_window : decision_window * 2;
}

void MeshIncident::next_round() {
    // No seat can still act on the window that just closed: its decider stopped resending at the deadline and its pledged seats
    // gave up ten seconds later, which is what the caller waited for.
    round_offset_ += round_deadline() + decision_window + mesh_receiver_tolerance;
    ++round_;
    policy_.emplace(self_, active_, incident_, Time{0}, round_deadline(), pair_decider());
    have_report_ = false; sent_confirmation_ = false; confirmed_ = false;
    proposal_.reset(); frozen_.reset(); extend_.reset();
    seals_ = {}; pledged_.reset(); pledged_present_.clear();
    last_report_ = last_resend_ = Time{0};
}

bool MeshIncident::return_possible(Time now) const {
    if (!options_.relay_holds && !options_.repair_open) return false;
    const auto age = relative(now);
    if (age >= extension_limit) return false;
    bool alone = true, released_now = false;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (seat == self_ || !(active_ & mesh_seat(seat))) continue;
        if (transport_->link(seat) == LinkState::open) alone = false;
        released_now = released_now || release_round_[seat] == round_;
    }
    // The returner reaches nobody: its own repair attempts decide, until its seat is refused or its hold is over.
    if (alone && options_.repair_open) return options_.repair_open() && age < options_.return_hold;
    // The room released a seat in this window: one more, in which the majority removes it.
    if (released_now) return true;
    bool all_open = true, repairable = false;
    const auto look = [&](PeerIndex from, const MeshLinkReport& row) {
        for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
            if (seat == from || !(active_ & mesh_seat(seat)) || (row.open & mesh_seat(seat))) continue;
            all_open = false;
            if (seat != self_ && !(row.relay_failed & mesh_seat(seat)) && options_.relay_holds && options_.relay_holds(seat))
                repairable = true;
        }
    };
    look(self_, row_);
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
        if (seat != self_ && (active_ & mesh_seat(seat)) && heard_[seat] && heard_[seat]->report.incident == incident_
            && now - heard_[seat]->at <= options_.report_freshness) look(seat, heard_[seat]->report);
    return repairable || all_open;
}

MeshLossState MeshIncident::state() const { return policy_ ? policy_->state() : MeshLossState::settled; }

bool MeshIncident::owns_closed_link(PeerIndex seat) const {
    return enough_active() && seat < max_match_seats && (active_ & mesh_seat(seat)) != 0;
}

bool MeshIncident::removal_confirmed(PeerIndex seat) const {
    return phase_ == Phase::settling && (removed_ & mesh_seat(seat)) != 0;
}

bool MeshIncident::restore_counter(std::uint64_t counter) {
    if (!counter || counter > last_incident || phase_ != Phase::quiet || incident_ != 1 || revision_ || have_report_) return false;
    incident_ = counter; return true;
}
void MeshIncident::keep_removals(const MeshIncident& replaced) {
    departed_ = replaced.departed_;
    for (auto& departed : departed_) {
        departed.seats = static_cast<MeshSeats>(departed.seats & ~active_);
        departed.last_sent = Time{0};
    }
    std::erase_if(departed_, [](const Departed& departed) { return departed.seats == 0; });
}
void MeshIncident::forget_removal(const PeerIndex seat) {
    if (seat >= max_match_seats) return;
    for (auto& departed : departed_) departed.seats = static_cast<MeshSeats>(departed.seats & ~mesh_seat(seat));
    std::erase_if(departed_, [](const Departed& departed) { return departed.seats == 0; });
}
void MeshIncident::set_active(MeshSeats active, const bool pair_rule) {
    active = static_cast<MeshSeats>(active & all_seats);
    if (active == active_ && (pair_rule == pair_rule_ || std::popcount(active) != 2)) { pair_rule_ = pair_rule; return; }
    if (phase_ == Phase::quiet) {
        active_ = active; pair_rule_ = pair_rule;
        was_open_ &= active_;
        flapping_ &= active_;
        return;
    }
    if (phase_ != Phase::running || proposal_ || !policy_ || policy_->decision()) return;
    active_ = active; pair_rule_ = pair_rule;
    was_open_ &= active_;
    flapping_ &= active_;
    chosen_ &= active_; let_go_ &= active_; out_ &= active_;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) if (!(active_ & mesh_seat(seat))) heard_[seat].reset();
    if (!enough_active()) {
        phase_ = Phase::quiet; policy_.reset(); have_report_ = false;
        return;
    }
    policy_.emplace(self_, active_, incident_, Time{0}, round_deadline(), pair_decider());
    // The revision stays monotonic across the restart: peers that kept their policy reject an older revision of this seat.
    have_report_ = false; sent_confirmation_ = false;
    seals_ = {}; pledged_.reset(); pledged_present_.clear();
}

void MeshIncident::abandon_pair() {
    if (phase_ == Phase::settling || !options_.host_decides_pair) return;
    phase_ = Phase::quiet; policy_.reset(); proposal_.reset(); frozen_.reset(); extend_.reset(); result_.reset();
    have_report_ = false; confirmed_ = false; chosen_ = let_go_ = choice_ = 0;
    tails_.clear(); // a restoration the other seat never took says nothing any more
    active_ = mesh_seat(self_); was_open_ = flapping_ = 0;
}

MeshLinkReport MeshIncident::local_row(Time now) {
    MeshLinkReport row;
    row.incident = phase_ == Phase::quiet ? 0 : incident_;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (seat == self_ || !(active_ & mesh_seat(seat))) continue;
        const auto link = transport_->link(seat);
        const bool held = phase_ != Phase::quiet && ((flapping_ | out_) & mesh_seat(seat));
        const bool unsendable = phase_ != Phase::quiet && (send_failed_ & mesh_seat(seat)) != 0;
        // Each end proves its own relay failure (design, section 3); a remote report never turns an open local link into a
        // failed one. A half-open pair therefore blocks the selection and fails closed at the agreed deadline (EAWR-NET-1780).
        // A flapping pair is held lost from this end's own history.
        const bool released = link != LinkState::open && options_.relay_released && options_.relay_released(seat);
        if (link == LinkState::open && !held && !unsendable) row.open = static_cast<MeshSeats>(row.open | mesh_seat(seat));
        else if (link == LinkState::closed || held || unsendable || released) {
            if (held || unsendable || released || !options_.relay_failed || options_.relay_failed(seat))
                row.relay_failed = static_cast<MeshSeats>(row.relay_failed | mesh_seat(seat));
        }
        std::optional<std::uint32_t> rtt;
        if (options_.rtt_ms) rtt = options_.rtt_ms(seat);
        else if (const auto stats = transport_->link_stats(seat); stats && stats->sample_count != 0)
            rtt = round_up_ms(stats->smoothed_rtt);
        row.rtt_ms[seat] = rtt ? std::min(*rtt, max_rtt_ms) : mesh_rtt_unmeasured;
    }
    if (options_.drop_after && phase_ != Phase::quiet) give_up_missing(row, now);
    // A seat the host removes is let go whatever still reaches it.
    if (phase_ != Phase::quiet) let_go_ = static_cast<MeshSeats>(let_go_ | out_);
    return row;
}

// The wait for a missing seat (see drop_after). What the open peers reach counts as much as this seat's own pairs, and nothing
// is given up before each of them has said what it reaches now: a pair that has just come back must be heard of first.
void MeshIncident::give_up_missing(MeshLinkReport& row, Time now) {
    MeshSeats reached = row.open;
    bool heard_all = true;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (!(row.open & mesh_seat(seat))) continue;
        const auto& heard = heard_[seat];
        if (heard && heard->report.incident == incident_ && now - heard->at <= 3 * options_.report_interval)
            reached = static_cast<MeshSeats>(reached | heard->report.open);
        else heard_all = false;
    }
    // Only the side that can still decide gives a seat up.
    const bool majority = decides(static_cast<MeshSeats>(row.open | mesh_seat(self_)));
    let_go_ = 0;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (seat == self_ || !(active_ & mesh_seat(seat))) continue;
        if (reached & mesh_seat(seat)) {
            reached_[seat] = now;
            chosen_ &= static_cast<MeshSeats>(~mesh_seat(seat)); // a seat somebody reaches is never given up
        } else if (majority && heard_all) {
            if (chosen_ & mesh_seat(seat)) let_go_ = static_cast<MeshSeats>(let_go_ | mesh_seat(seat));
            if ((chosen_ & mesh_seat(seat)) || now - reached_[seat] >= *options_.drop_after)
                row.relay_failed = static_cast<MeshSeats>(row.relay_failed | mesh_seat(seat));
        }
    }
}

MeshSeals MeshIncident::seal_for_others(const std::uint64_t incident, const std::span<const std::uint8_t> statement) const {
    MeshSeals seals{};
    if (options_.seal)
        for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
            if (seat != self_ && (active_ & mesh_seat(seat))) seals[seat] = options_.seal(self_, seat, incident, statement);
    return seals;
}

MeshSeats MeshIncident::present_seats(const Time now) const {
    MeshSeats present = mesh_seat(self_);
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
        if (seat != self_ && (active_ & mesh_seat(seat)) && heard_[seat] && now - heard_[seat]->at <= 3 * options_.report_interval
            && transport_->link(seat) == LinkState::open) present = static_cast<MeshSeats>(present | mesh_seat(seat));
    return present;
}

// A proposal removes every seat whose report it leaves out, so it may only leave out a seat that this one no longer hears, or one that
// says itself that it lost a seat that stays. A lost pair is lost at both ends: a staying seat that calls its pair to the left-out one
// lost, while that one reads it open, is not believed either (legacy #12368).
bool MeshIncident::leaves_out_a_heard_seat(const MeshLossDecision& decision, const Time now) const {
    // The policy refuses a proposal without this seat's own report. A seat the host removes is let go whatever it still says.
    const auto left_out = static_cast<MeshSeats>(present_seats(now) & decision.active & ~decision.reported & ~out_ & ~mesh_seat(self_));
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (!(left_out & mesh_seat(seat))) continue;
        const auto& own = heard_[seat]->report;
        if (!(own.relay_failed & decision.survivors)) return true;
        for (PeerIndex other = 0; other < max_match_seats; ++other)
            if ((own.open & decision.survivors & mesh_seat(other)) && !(decision.reports[other].open & mesh_seat(seat))) return true;
    }
    return false;
}

bool MeshIncident::proven(const MeshConfirmationFrame& frame) const {
    const auto& value = frame.confirmation;
    const auto& proposal = value.proposal;
    // The decider's seal covers all of it, so whoever passes it on can change nothing.
    if (proposal.decider == self_ || !sealed_by(proposal.decider, proposal.incident, confirmation_statement(value), frame.seals[proposal.decider][self_]))
        return false;
    // The room holds a seat that did not agree to a restoration: the decider waits for it (service), so nobody confirms one without it.
    if (options_.relay_holds && proposal.outcome == MeshLossOutcome::restored && value.pledges != proposal.active) return false;
    MeshSeats verified = mesh_seat(proposal.decider);
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (seat == proposal.decider || !(value.pledges & mesh_seat(seat))) continue;
        const bool believed = seat == self_
            ? pledged_ == proposal && std::find(pledged_present_.begin(), pledged_present_.end(), value.present[seat]) != pledged_present_.end()
            : sealed_by(seat, proposal.incident, pledge_statement(proposal, value.present[seat]), frame.seals[seat][self_]);
        if (believed) verified = static_cast<MeshSeats>(verified | mesh_seat(seat));
    }
    return mesh_confirmation_proven(value, verified, pair_decider());
}

bool MeshIncident::sealed_by(const PeerIndex by, const std::uint64_t incident, const std::span<const std::uint8_t> statement,
    const std::optional<MeshSeal>& seal) const {
    if (!options_.seal || !seal) return false;
    const auto expected = options_.seal(by, self_, incident, statement);
    if (!expected) return false;
    std::uint8_t difference{};
    for (std::size_t index = 0; index < seal->size(); ++index) difference = static_cast<std::uint8_t>(difference | ((*seal)[index] ^ (*expected)[index]));
    return difference == 0;
}

core::Result<void> MeshIncident::send(PeerIndex to, const Bytes& frame) {
    if (to == self_ || to >= max_match_seats || transport_->link(to) != LinkState::open) return core::Result<void>::success();
    // A failed send on a link that still reads open is this end's evidence that the pair is lost (local_row reports it as failed);
    // it never aborts the session or the broadcast to the other seats. A later successful send clears it.
    if (auto sent = transport_->send(to, frame); !sent) send_failed_ = static_cast<MeshSeats>(send_failed_ | mesh_seat(to));
    else send_failed_ &= static_cast<MeshSeats>(~mesh_seat(to));
    return core::Result<void>::success();
}
core::Result<void> MeshIncident::broadcast(MeshSeats to, const Bytes& frame) {
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
        if ((to & mesh_seat(seat)) && seat != self_)
            if (auto sent = send(seat, frame); !sent) return sent;
    return core::Result<void>::success();
}

void MeshIncident::note_losses(Time now) {
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (seat == self_ || !(active_ & mesh_seat(seat))) continue;
        auto& history = losses_[seat];
        const bool open = transport_->link(seat) == LinkState::open;
        if (!open && (was_open_ & mesh_seat(seat))) history.push_back(now);
        // Only the newest flap_limit losses can matter: the queue stays bounded however fast a link toggles.
        while (history.size() > std::max<std::size_t>(options_.flap_limit, 1)) history.pop_front();
        if (open) was_open_ = static_cast<MeshSeats>(was_open_ | mesh_seat(seat));
        else was_open_ &= static_cast<MeshSeats>(~mesh_seat(seat));
        while (!history.empty() && now - history.front() > options_.flap_window) history.pop_front();
        if (options_.flap_limit != 0 && history.size() >= options_.flap_limit) flapping_ = static_cast<MeshSeats>(flapping_ | mesh_seat(seat));
        else if (phase_ == Phase::quiet) flapping_ &= static_cast<MeshSeats>(~mesh_seat(seat));
    }
}

core::Result<void> MeshIncident::begin(Time now, Time elapsed) {
    if (phase_ != Phase::quiet || !enough_active()) return core::Result<void>::success();
    base_ = now - std::min(elapsed, Time{max_elapsed_ms});
    round_ = 0; round_offset_ = Time{0};
    policy_.emplace(self_, active_, incident_, Time{0}, round_deadline(), pair_decider());
    phase_ = Phase::running;
    revision_ = 0; have_report_ = false; proposal_.reset(); frozen_.reset(); sent_confirmation_ = false; confirmed_ = false;
    send_failed_ = 0; extend_.reset(); release_round_ = {};
    seals_ = {}; pledged_.reset(); pledged_present_.clear();
    reached_.fill(base_);
    chosen_ = 0; let_go_ = 0;
    out_ = static_cast<MeshSeats>(ejected_ & active_);
    last_report_ = last_resend_ = Time{0};
    return core::Result<void>::success();
}

MeshIncident::Time MeshIncident::heard_start(const Time now) const {
    Time earliest = now, second = now;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (seat == self_ || !(active_ & mesh_seat(seat)) || claims_[seat].incident != incident_) continue;
        const auto start = claims_[seat].start;
        if (start < earliest) { second = earliest; earliest = start; }
        else second = std::min(second, start);
    }
    if (std::popcount(active_) == 2) return earliest; // nobody else can say it
    return std::max(earliest, std::min(second, now - (options_.repair_grace + decision_window / 2)));
}

void MeshIncident::release(const MeshSeats seats) {
    choice_ = static_cast<MeshSeats>(choice_ | (seats & active_ & ~mesh_seat(self_)));
}

void MeshIncident::take_release(const MeshSeats seats) {
    const auto next = static_cast<MeshSeats>(chosen_ | (seats & active_ & ~mesh_seat(self_)));
    if (decides(static_cast<MeshSeats>(active_ & ~next))) chosen_ = next;
}

void MeshIncident::eject(const MeshSeats seats) {
    if (self_ == options_.host && options_.drop_after) ejecting_ = static_cast<MeshSeats>(ejecting_ | (seats & active_));
}

void MeshIncident::take_eject(const MeshSeats seats) {
    const auto next = static_cast<MeshSeats>(ejected_ | (seats & active_ & ~mesh_seat(options_.host)));
    if (2 * std::popcount(static_cast<MeshSeats>(active_ & ~next)) > std::popcount(active_)) ejected_ = next;
}

bool MeshIncident::can_eject(const PeerIndex seat) const {
    if (phase_ == Phase::left || !options_.drop_after || self_ != options_.host || seat >= max_match_seats || seat == self_
        || !(active_ & mesh_seat(seat)) || (ejected_ & mesh_seat(seat)) || std::popcount(active_) < 3) return false;
    // The seats that could not pledge: the ones being removed and the ones this seat cannot reach.
    auto out = static_cast<MeshSeats>(ejected_ | mesh_seat(seat));
    for (PeerIndex other = 0; other < max_match_seats; ++other)
        if (other != self_ && (active_ & mesh_seat(other)) && transport_->link(other) != LinkState::open)
            out = static_cast<MeshSeats>(out | mesh_seat(other));
    return 2 * std::popcount(static_cast<MeshSeats>(active_ & ~out)) > std::popcount(active_);
}

std::optional<MeshWaitStatus> MeshIncident::wait_status(const Time now) const {
    if (phase_ != Phase::running || !have_report_) return std::nullopt;
    MeshSeats reached = mesh_seat(self_);
    bool heard_all = true;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (seat == self_ || !(row_.open & mesh_seat(seat))) continue;
        reached = static_cast<MeshSeats>(reached | mesh_seat(seat));
        const auto& heard = heard_[seat];
        if (heard && heard->report.incident == incident_ && now - heard->at <= 3 * options_.report_interval)
            reached = static_cast<MeshSeats>(reached | heard->report.open);
        else heard_all = false;
    }
    MeshWaitStatus status;
    status.released = static_cast<MeshSeats>(let_go_ & ~out_);
    status.ejected = out_;
    status.missing = static_cast<MeshSeats>(active_ & ~reached);
    status.elapsed = relative(now);
    const auto end = round_offset_ + round_deadline();
    status.remaining = end > status.elapsed ? end - status.elapsed : Time{0};
    // Not known before every seat this one reaches has said what it reaches.
    status.majority = heard_all && decides(static_cast<MeshSeats>(active_ & ~status.missing));
    return status;
}

void MeshIncident::finish(MeshIncidentResult result) {
    result_ = std::move(result);
}

void MeshIncident::leave(std::string_view code, std::string message) {
    if (phase_ == Phase::left) return;
    MeshIncidentResult result;
    result.kind = MeshIncidentResult::Kind::leave; result.incident = incident_;
    result.code = std::string(code); result.message = std::move(message);
    if (policy_ && policy_->decision()) {
        result.survivors = policy_->decision()->survivors;
        result.removed = static_cast<MeshSeats>(policy_->decision()->active & ~policy_->decision()->survivors);
        const auto& decision = *policy_->decision();
        for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
            if (decision.reported & mesh_seat(seat))
                result.lost[seat] = static_cast<MeshSeats>(decision.active & ~mesh_seat(seat) & ~decision.reports[seat].open);
    }
    phase_ = Phase::left;
    finish(std::move(result));
}

core::Result<void> MeshIncident::receive(const Received& frame, Time now) {
    if (phase_ == Phase::left || frame.frame.empty()) return core::Result<void>::success();
    const auto kind = frame.frame.front();
    const PeerIndex sender = frame.from;
    if (kind == mesh_report_kind) {
        auto decoded = decode_mesh_report(frame.frame);
        if (!decoded) return core::Result<void>::failure(decoded.error());
        if (sender >= max_match_seats || sender == self_ || !(active_ & mesh_seat(sender))) return core::Result<void>::success();
        const auto& report = decoded.value().report;
        // Reject jumps before they can displace the sender's current report in heard_.
        const bool one_ahead = report.incident == next_incident(incident_);
        if (report.incident > incident_ && !one_ahead) return core::Result<void>::success();
        // #11147: the host alone removes players, and only over its own authenticated pair.
        if (sender == options_.host && options_.drop_after && report.incident != 0) {
            if (decoded.value().ejected & mesh_seat(self_)) {
                leave(mesh_errors::kicked, "You were removed from this game.");
                return core::Result<void>::success();
            }
            take_eject(decoded.value().ejected);
        }
        // A late duplicate of an older report of the same stream must not undo a newer one.
        const auto& known = heard_[sender];
        const bool newer = !known || (known->report.incident == last_incident && report.incident == 1)
            || (report.incident == 0 ? (known->report.incident != 0 || report.revision >= known->report.revision)
            : (report.incident > known->report.incident || (report.incident == known->report.incident && report.revision >= known->report.revision)));
        if (newer) heard_[sender] = Heard{report, now};
        // A seat that pledged a restoration and missed its confirmation is still in that incident while the others closed it and
        // count the next one. The same active set means that nobody was removed in between (a departure changes the set), so
        // this seat takes their number and starts over in it. Otherwise neither side ever hears the other again.
        // A seat that pledged a removal stays with it: the others may confirm it at any moment, and one report with an invented number
        // must not take this seat out of it (legacy #12368).
        const bool pledged_removal = policy_ && policy_->decision() && policy_->decision()->outcome == MeshLossOutcome::departure;
        if (phase_ == Phase::running && !pledged_removal && one_ahead && decoded.value().active == active_) {
            incident_ = report.incident; phase_ = Phase::quiet; policy_.reset();
        }
        if (report.incident == 0 || report.incident != incident_) return core::Result<void>::success();
        // Seats take part in one incident only while they agree on who is in the match: a seat whose set differs (a departure
        // it has not learned of yet, or one the sender has not) neither begins nor feeds this seat's policy. Both sides
        // converge through the ordinary departure agreement and restart over the same set; the sender resends every second.
        if (decoded.value().active != active_) return core::Result<void>::success();
        const Time claimed = now - Time{decoded.value().elapsed_ms};
        if (auto& claim = claims_[sender]; claim.incident != incident_ || claimed < claim.start) claim = {incident_, claimed};
        const auto start = heard_start(now);
        if (phase_ == Phase::quiet) {
            if (auto begun = begin(now, now - start); !begun) return begun;
        }
        if (phase_ == Phase::quiet) return core::Result<void>::success(); // not enough active seats
        if (start < base_) base_ = start; // the incident began earlier than this seat noticed
        // The host's removal holds from this report on, unless a decision is already pending (it waits for the next one).
        if (phase_ == Phase::running && policy_ && !proposal_ && !policy_->decision()) {
            out_ = static_cast<MeshSeats>(ejected_ & active_);
            let_go_ = static_cast<MeshSeats>(let_go_ | out_);
        }
        // A seat the players let go says nothing about the others any more.
        if (!(let_go_ & mesh_seat(sender))) take_release(decoded.value().released);
        policy_->release(let_go_);
        policy_->report(sender, report, policy_time(now));
        return core::Result<void>::success();
    }
    if (kind != mesh_proposal_kind && kind != mesh_pledge_kind && kind != mesh_confirm_kind)
        return core::Result<void>::failure(malformed("unknown pair-loss control kind"));
    if (kind == mesh_confirm_kind) {
        auto decoded = decode_mesh_confirmation(frame.frame);
        if (!decoded) return core::Result<void>::failure(decoded.error());
        if (sender >= max_match_seats || sender == self_ || !(active_ & mesh_seat(sender)) || !policy_
            || decoded.value().confirmation.proposal.incident != incident_) return core::Result<void>::success();
        const auto& notice = decoded.value();
        const auto decider = notice.confirmation.proposal.decider;
        // With pair keys the seals count and not who delivers: no seat alone, the decider included, removes anybody.
        if (options_.seal ? !proven(notice) : sender != decider) return core::Result<void>::success();
        if (!policy_->commit(decider, notice.confirmation, policy_time(now)) || confirmed_) return core::Result<void>::success();
        confirmed_ = true; seals_ = notice.seals;
        // Passed on once, so a decider cannot keep it from one seat that then leaves without a decision.
        if (options_.seal && (notice.confirmation.survivors & mesh_seat(self_)))
            return broadcast(static_cast<MeshSeats>(active_ & ~mesh_seat(sender) & ~mesh_seat(decider)), frame.frame);
        return core::Result<void>::success();
    }
    MeshPledge pledge;
    if (kind == mesh_pledge_kind) {
        auto decoded = decode_mesh_pledge(frame.frame);
        if (!decoded) return core::Result<void>::failure(decoded.error());
        pledge = std::move(decoded).value();
    } else {
        auto decoded = decode_mesh_proposal(frame.frame);
        if (!decoded) return core::Result<void>::failure(decoded.error());
        pledge.decision = decoded.value();
    }
    const auto& decision = pledge.decision;
    if (sender >= max_match_seats || sender == self_ || !(active_ & mesh_seat(sender)) || decision.incident != incident_
        || phase_ == Phase::settling) return core::Result<void>::success();
    if (phase_ == Phase::quiet) {
        if (decision.active != active_) return core::Result<void>::success();
        if (auto begun = begin(now, Time{0}); !begun) return begun;
        if (phase_ == Phase::quiet) return core::Result<void>::success();
    }
    if (kind == mesh_pledge_kind) {
        // A pledge that is not the exact proposal is ignored: one bad pledge must not end the decider's incident.
        if (!policy_->decision() || decision != *policy_->decision()) return core::Result<void>::success();
        if (options_.seal && !sealed_by(sender, decision.incident, pledge_statement(decision, pledge.present), pledge.seals[self_]))
            return core::Result<void>::success();
        if (policy_->acknowledge(sender, decision, policy_time(now), pledge.present)) {
            seals_[sender] = pledge.seals; seals_[sender][sender].reset();
        }
        return core::Result<void>::success();
    }
    if (leaves_out_a_heard_seat(decision, now)) return core::Result<void>::success();
    if (policy_->accept(sender, decision, policy_time(now))) {
        // The decider repeats its proposal once a second, so it always holds a fresh list of the seats this one still hears.
        pledge.present = present_seats(now);
        pledge.seals = seal_for_others(decision.incident, pledge_statement(decision, pledge.present));
        if (pledged_ != decision) { pledged_ = decision; pledged_present_.clear(); }
        if (std::find(pledged_present_.begin(), pledged_present_.end(), pledge.present) == pledged_present_.end())
            pledged_present_.push_back(pledge.present);
        auto encoded = encode_mesh_pledge(pledge);
        if (!encoded) return core::Result<void>::failure(encoded.error());
        return send(decision.decider, encoded.value());
    }
    return core::Result<void>::success();
}

core::Result<void> MeshIncident::service(Time now, bool receive_drained) {
    if (phase_ == Phase::left) return core::Result<void>::success();
    note_losses(now);
    std::erase_if(tails_, [now](const Tail& tail) { return now >= tail.until; });
    for (auto& tail : tails_) {
        if (now - tail.last_sent >= options_.report_interval) {
            auto frame = encode_mesh_confirmation(tail.confirmation, tail.seals);
            if (!frame) return core::Result<void>::failure(frame.error());
            tail.last_sent = now;
            if (auto sent = broadcast(static_cast<MeshSeats>(active_ & ~mesh_seat(self_)), frame.value()); !sent) return sent;
        }
    }
    for (auto& departed : departed_) {
        if (departed.last_sent != Time{0} && now - departed.last_sent < options_.report_interval) continue;
        auto frame = encode_mesh_confirmation(departed.confirmation, departed.seals);
        if (!frame) return core::Result<void>::failure(frame.error());
        bool open = false;
        for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
            if ((departed.seats & mesh_seat(seat)) && seat != self_ && transport_->link(seat) == LinkState::open) open = true;
        if (!open) continue;
        departed.last_sent = now > Time{0} ? now : Time{1};
        if (auto sent = broadcast(departed.seats, frame.value()); !sent) return sent;
    }
    if (ejecting_) take_eject(std::exchange(ejecting_, MeshSeats{}));
    if (phase_ == Phase::quiet) {
        // #11147: the host removing a player starts an incident by itself.
        if (self_ == options_.host && (ejected_ & active_) && std::popcount(active_) >= 3)
            if (auto begun = begin(now, Time{0}); !begun) return begun;
        // A closed stream is conclusive only after the available queue drained (an ordinary quit's batch may still be queued).
        if (receive_drained && enough_active())
            for (PeerIndex seat = 0; seat < max_match_seats && phase_ == Phase::quiet; ++seat)
                if (seat != self_ && (active_ & mesh_seat(seat)) && transport_->link(seat) == LinkState::closed)
                    if (auto begun = begin(now, Time{0}); !begun) return begun;
        if (phase_ == Phase::quiet) {
            choice_ = 0;
            // Steady state: every seat gives the host its round trips (unsigned, non-authoritative) once a second.
            if (self_ != options_.host && (active_ & mesh_seat(options_.host)) && now - last_steady_ >= options_.report_interval) {
                auto row = local_row(now);
                row.revision = ++steady_revision_;
                auto frame = encode_mesh_report(row, 0, active_);
                if (!frame) return core::Result<void>::failure(frame.error());
                last_steady_ = now;
                return send(options_.host, frame.value());
            }
            return core::Result<void>::success();
        }
    }
    if (options_.relay_released)
        for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
            if (seat != self_ && (active_ & mesh_seat(seat)) && !release_round_[seat] && options_.relay_released(seat))
                release_round_[seat] = round_;
    if (phase_ == Phase::running) take_release(std::exchange(choice_, MeshSeats{}));
    else choice_ = 0;
    if (phase_ == Phase::running && policy_ && !proposal_ && !policy_->decision()) out_ = static_cast<MeshSeats>(ejected_ & active_);
    const auto elapsed = relative(now);
    const auto rel = policy_time(now);
    auto row = local_row(now);
    const bool changed = !have_report_ || row.open != row_.open || row.relay_failed != row_.relay_failed;
    if (changed) ++revision_;
    row.revision = revision_;
    row_ = row; have_report_ = true;
    if (policy_) policy_->release(let_go_);
    if (phase_ == Phase::settling) {
        // A further pair loss between confirmed survivors, before their departures settle, fails closed.
        const auto& decision = policy_->decision();
        if (decision) for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
            if (seat != self_ && (decision->survivors & mesh_seat(self_)) && (decision->survivors & mesh_seat(seat))
                && transport_->link(seat) == LinkState::closed) policy_->pair_lost(self_, seat);
    }
    policy_->report(self_, row_, rel);
    if (changed || now - last_report_ >= options_.report_interval) {
        auto frame = encode_mesh_report(row_, static_cast<std::uint32_t>(std::min<std::int64_t>(elapsed.count(), max_elapsed_ms)), active_,
            static_cast<MeshSeats>(chosen_ & active_), static_cast<MeshSeats>(self_ == options_.host ? out_ & active_ : 0));
        if (!frame) return core::Result<void>::failure(frame.error());
        last_report_ = now;
        if (auto sent = broadcast(active_, frame.value()); !sent) return sent;
    }
    const auto deadline = round_deadline();
    if (phase_ == Phase::running) {
        if (auto decision = policy_->decide(rel)) {
            proposal_ = *decision;
            auto frame = encode_mesh_proposal(*decision);
            if (!frame) return core::Result<void>::failure(frame.error());
            last_resend_ = now;
            if (auto sent = broadcast(static_cast<MeshSeats>(decision->reported & ~mesh_seat(self_)), frame.value()); !sent) return sent;
        } else if (proposal_ && !frozen_ && proposal_->decider == self_ && now - last_resend_ >= options_.report_interval
            // A departure that still waits for proof that a seat without a pledge is gone keeps asking for fresh pledges.
            && rel < deadline + (proposal_->outcome == MeshLossOutcome::departure || !options_.relay_holds ? mesh_absence_wait : Time{0})) {
            auto frame = encode_mesh_proposal(*proposal_);
            if (!frame) return core::Result<void>::failure(frame.error());
            last_resend_ = now;
            if (auto sent = broadcast(static_cast<MeshSeats>(proposal_->reported & ~mesh_seat(self_)), frame.value()); !sent) return sent;
        }
        // In a room mesh a restoration is confirmed only with every pledge: at the deadline the policy would confirm it without a
        // seat that came back just long enough to be proposed, and so remove a player the room still holds.
        const bool unpledged_restoration = options_.relay_holds && proposal_ && proposal_->outcome == MeshLossOutcome::restored
            && rel >= deadline;
        if (!frozen_ && proposal_ && proposal_->decider == self_ && !unpledged_restoration) {
            if (auto confirmation = policy_->confirmation(rel, present_seats(now))) {
                frozen_ = *confirmation;
                if (!policy_->commit(self_, *confirmation, rel)) { leave(mesh_errors::no_decision, "The agreement could not be committed."); return core::Result<void>::success(); }
                confirmed_ = true;
                seals_[self_] = seal_for_others(incident_, confirmation_statement(*frozen_));
                auto frame = encode_mesh_confirmation(*frozen_, seals_);
                if (!frame) return core::Result<void>::failure(frame.error());
                last_resend_ = now;
                // Everyone, including a seat that will leave, must learn the frozen result.
                if (auto sent = broadcast(static_cast<MeshSeats>(active_ & ~mesh_seat(self_)), frame.value()); !sent) return sent;
            }
        } else if (frozen_ && rel <= deadline + decision_window && now - last_resend_ >= options_.report_interval) {
            auto frame = encode_mesh_confirmation(*frozen_, seals_);
            if (!frame) return core::Result<void>::failure(frame.error());
            last_resend_ = now;
            if (auto sent = broadcast(static_cast<MeshSeats>(active_ & ~mesh_seat(self_)), frame.value()); !sent) return sent;
        }
    } else if (frozen_ && rel <= deadline + decision_window && now - last_resend_ >= options_.report_interval) {
        auto frame = encode_mesh_confirmation(*frozen_, seals_);
        if (!frame) return core::Result<void>::failure(frame.error());
        last_resend_ = now;
        if (auto sent = broadcast(static_cast<MeshSeats>(active_ & ~mesh_seat(self_)), frame.value()); !sent) return sent;
    }
    switch (policy_->state(rel)) {
    case MeshLossState::restored: {
        MeshIncidentResult result;
        result.kind = MeshIncidentResult::Kind::restored; result.incident = incident_; result.survivors = active_;
        finish(std::move(result));
        incident_ = next_incident(incident_);
        // The decider keeps resending the frozen confirmation until the pledge window closes (a late seat may still need it).
        if (frozen_) tails_.push_back({*frozen_, base_ + round_offset_ + deadline + decision_window, now, seals_});
        phase_ = Phase::quiet; policy_.reset(); proposal_.reset(); frozen_.reset(); confirmed_ = false;
        break;
    }
    case MeshLossState::settling:
        if (phase_ == Phase::running) {
            const auto& decision = *policy_->decision();
            MeshIncidentResult result;
            result.kind = MeshIncidentResult::Kind::departure; result.incident = incident_;
            result.survivors = decision.survivors;
            result.removed = static_cast<MeshSeats>(decision.active & ~decision.survivors);
            for (PeerIndex seat = 0; seat < max_match_seats; ++seat)
                if (decision.reported & mesh_seat(seat))
                    result.lost[seat] = static_cast<MeshSeats>(decision.active & ~mesh_seat(seat) & ~decision.reports[seat].open);
            removed_ = result.removed;
            finish(std::move(result));
            phase_ = Phase::settling;
        }
        break;
    case MeshLossState::leave: {
        const auto& decision = policy_->decision();
        if (phase_ == Phase::settling) leave(mesh_errors::overlap, "A further connection loss happened while a player was being removed.");
        else if (confirmed_ && decision && !(decision->survivors & mesh_seat(self_)) && decision->outcome == MeshLossOutcome::departure)
            leave(mesh_errors::left, "This player was removed because a connection could not be restored.");
        else if (!decision || (options_.relay_holds && decision->outcome == MeshLossOutcome::restored && !confirmed_)) {
            // Nobody pledged and nothing was confirmed to this seat: the window passed without a decision. While the pairs are
            // still being repaired, the next window is a new chance (every seat counts the same incident time, so all of them
            // start it together); only after the last round does the match end.
            // A dropped player has the room's hold to come back, so a window without a decision is not the end while the return is
            // still possible, or while a release the room just reported can still be agreed. Decided once, so that a seat which
            // returns while this one waits for the next window gets it.
            if (!extend_) extend_ = return_possible(now);
            if ((round_ + 1 < std::max(1U, options_.rounds) || *extend_) && !confirmed_ && rel >= deadline) {
                if (rel >= deadline + decision_window + mesh_receiver_tolerance) next_round();
            } else leave(mesh_errors::no_majority, "No player could decide which connection to give up.");
        }
        else leave(mesh_errors::no_decision, "The decision on the lost connection did not arrive in time.");
        break;
    }
    default: break;
    }
    return core::Result<void>::success();
}

std::optional<MeshIncidentResult> MeshIncident::take_result() {
    auto result = std::move(result_);
    result_.reset();
    return result;
}

void MeshIncident::settled() {
    if (phase_ != Phase::settling || !policy_) return;
    policy_->settled();
    if (const auto& taken = policy_->confirmation_taken(); taken && (taken->proposal.active & ~taken->survivors) != 0 && departed_.size() < max_match_seats)
        departed_.push_back({*taken, static_cast<MeshSeats>(taken->proposal.active & ~taken->survivors), Time{0}, seals_});
    const auto survivors = policy_->decision() ? policy_->decision()->survivors : active_;
    incident_ = next_incident(incident_);
    phase_ = Phase::quiet; policy_.reset(); proposal_.reset(); frozen_.reset(); removed_ = 0; confirmed_ = false;
    active_ = static_cast<MeshSeats>(survivors & active_);
    was_open_ &= active_;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) if (!(active_ & mesh_seat(seat))) { losses_[seat].clear(); heard_[seat].reset(); }
    flapping_ &= active_;
}

std::array<std::optional<MeshLinkReport>, max_match_seats> MeshIncident::rtt_reports(Time now) const {
    std::array<std::optional<MeshLinkReport>, max_match_seats> reports;
    for (PeerIndex seat = 0; seat < max_match_seats; ++seat) {
        if (!(active_ & mesh_seat(seat))) continue;
        if (seat == self_) {
            MeshLinkReport own;
            for (PeerIndex remote = 0; remote < max_match_seats; ++remote) {
                if (remote == self_ || !(active_ & mesh_seat(remote))) continue;
                std::optional<std::uint32_t> rtt;
                if (options_.rtt_ms) rtt = options_.rtt_ms(remote);
                else if (const auto stats = transport_->link_stats(remote); stats && stats->sample_count != 0) rtt = round_up_ms(stats->smoothed_rtt);
                own.rtt_ms[remote] = rtt ? std::min(*rtt, max_rtt_ms) : mesh_rtt_unmeasured;
            }
            reports[seat] = own;
        } else if (heard_[seat] && now - heard_[seat]->at <= options_.report_freshness) reports[seat] = heard_[seat]->report;
    }
    return reports;
}

} // namespace eawr::net
