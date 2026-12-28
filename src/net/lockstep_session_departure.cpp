#include "lockstep_session_internal.hpp"
#include "eawr/core/sha256.hpp"
#include <algorithm>
#include <array>
#include <limits>

namespace eawr::net {
using namespace lockstep_detail;

core::Result<void> LockstepSession::broadcast_departure(const Bytes& frame) {
    if (settles_alone()) return core::Result<void>::success(); // nobody else votes
    // Agreement retires a voter immediately, even while its command awaits cutoff.
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer) {
        if (peer == self_ || departed_[peer] || agreed_departures_.contains(peer) || peer == agreement_->target || mesh_excluded(peer)) continue;
        // A second loss can occur after this voter sent its first ack. Drain
        // that ordered proof before settling; never invent an absent vote.
        if (transport_->link(peer) == LinkState::closed && !(mesh_ && mesh_->owns_closed_link(peer))) continue;
        if (auto sent = send_mesh_control(peer, frame); !sent) return sent;
    }
    return core::Result<void>::success();
}

core::Result<void> LockstepSession::begin_departure(PeerIndex target, DepartureReason reason, bool expired) {
    if (resync_ || (options_.resync && monitor_ && monitor_->frozen()))
        return refused<void>(resync_errors::overlap, "departure overlaps desync recovery");
    if (!encode_departure_ || target >= seats_.size() || target == self_
        || (reason != DepartureReason::disconnect && reason != DepartureReason::timeout && reason != DepartureReason::pair_loss)
        || (reason == DepartureReason::pair_loss && !(mesh_ && mesh_->removal_confirmed(target))))
        return refused<void>(departure_errors::agreement, "invalid departing peer or unsupported mode");
    if (held_ && held_->target != target)
        return refused<void>(departure_errors::reconnect_hold, "another departure cannot replace a held-seat recovery");
    if (agreement_) {
        if (agreement_->target == target) {
            if (expired) agreement_->reconnect_expired = true;
            return core::Result<void>::success();
        }
        // Local closure is rechecked after the first agreement settles. Its
        // immutable votes still require every original survivor's ack.
        return core::Result<void>::success();
    }
    if (timing_ && !timing_->retained)
        return core::Result<void>::success(); // Retain the full timing vote, or let its bounded deadline expire.
    Agreement state;
    state.target = target;
    state.frontiers.resize(seats_.size());
    state.reasons.resize(seats_.size(), DepartureReason::timeout);
    state.ready.resize(seats_.size());
    state.acknowledgements.resize(seats_.size());
    state.since_ms = last_now_.value_or(0);
    state.pair_loss = reason == DepartureReason::pair_loss;
    state.reconnect_expired = expired || state.pair_loss || (held_ && held_->target == target && held_->expiry_sent);
    if (options_.reconnect && options_.reconnect->allow_rejoin && !state.reconnect_expired) {
        if (reconnect_epoch_ == std::numeric_limits<std::uint64_t>::max())
            return refused<void>(reconnect_errors::epoch, "reconnect epoch exhausted");
        state.reconnect_epoch = ++reconnect_epoch_;
    }
    state.frontiers[self_] = received_through_[target];
    state.reasons[self_] = reason;
    state.ready[self_] = true;
    agreement_ = std::move(state);
    return send_departure_vote(target, reason);
}

core::Result<void> LockstepSession::send_departure_vote(PeerIndex target, DepartureReason reason,
    std::optional<PeerIndex> recipient) {
    const auto send = [&](const Bytes& frame) {
        return recipient ? send_mesh_control(*recipient, frame) : broadcast_departure(frame);
    };
    Bytes proposal{departure_proposal_kind};
    append(proposal, target, 4); append(proposal, static_cast<std::uint8_t>(reason), 1);
    append(proposal, received_through_[target], 8);
    if (auto sent = send(proposal); !sent) return sent;
    for (const auto& [tick, batch] : recovery_[target]) {
        static_cast<void>(tick);
        auto encoded = encode_batch(batch);
        if (!encoded) return core::Result<void>::failure(encoded.error());
        Bytes frame{departure_recovery_kind}; append(frame, target, 4);
        frame.insert(frame.end(), encoded.value().begin(), encoded.value().end());
        if (auto sent = send(frame); !sent) return sent;
    }
    Bytes ready{departure_ready_kind}; append(ready, target, 4);
    return send(ready);
}

LockstepSession::Pair LockstepSession::pair() const noexcept {
    if (options_.unconfirmed_departure != UnconfirmedDeparture::host_continues) return {};
    std::array<PeerIndex, 2> stay{};
    std::size_t staying{}, voters{};
    PeerIndex last{};
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer) {
        if (peer == self_ || !timing_voter(peer)) continue;
        ++voters; last = peer;
        if (quit_seen_[peer]) continue;
        if (staying < stay.size()) stay[staying] = peer;
        ++staying;
    }
    if (staying == 2 && agreement_ && (agreement_->target == stay[0] || agreement_->target == stay[1])) {
        const auto other = agreement_->target == stay[0] ? stay[1] : stay[0];
        if (agreement_->pair_loss || agreement_->frontiers[other]) return {true, other};
    }
    if (staying > 1) return {};
    if (staying == 1) return {true, stay[0]};
    return {true, voters == 1 ? std::optional{last} : std::nullopt};
}

bool LockstepSession::settles_alone() const {
    if (alone_) return true;
    const auto two = pair();
    if (!two.applies) return false;
    if (!two.other || lost_guest_ == two.other) return true;
    return stream_closed(*two.other) && !(mesh_ && mesh_->owns_closed_link(*two.other));
}

bool LockstepSession::lost_pair_departs() const noexcept {
    if (holds_pair()) return false;
    const auto two = pair();
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer)
        if (peer != self_ && !departed_[peer] && transport_->link(peer) == LinkState::closed
            && (two.other ? two.other == peer : two.applies && agreed_departures_.contains(peer))) return true;
    return false;
}

core::Result<void> LockstepSession::lose_peer(PeerIndex peer, std::string_view cause) {
    if (!keeps_campaign() || pair().other != peer || !encode_departure_) return core::Result<void>::failure(connection_loss(peer, cause));
    abandon_timing(); // a delay vote only the silent peer still holds up; its departure would wait for it
    return begin_departure(peer, DepartureReason::timeout);
}

void LockstepSession::observe_guest_stream() {
    if (!encode_departure_ || !host_of_two() || holds_pair()) return;
    const auto guest = *pair().other;
    if (lost_guest_ == guest) return;
    if (watched_guest_ != guest) {
        watched_guest_ = guest; guest_edge_ = 0;
        // In a match that came down to two the stream was open before; a session that has not stepped yet may still be connecting.
        guest_seen_open_ = adapter_->completed_tick() != initial_tick_;
        // See create(): a hash this stream refuses stays pending.
        if (monitor_ && !mesh_) static_cast<void>(monitor_->on_link_repair(self_, [guest](PeerIndex peer) { return peer == guest; }));
    }
    if (transport_->link(guest) != LinkState::open) { if (guest_seen_open_) lost_guest_ = guest; return; }
    const auto edge = transport_->edge_identity(guest); // zero: this transport names no connections
    if (guest_edge_ == 0) guest_edge_ = edge;
    guest_seen_open_ = true;
    if (edge != 0 && edge != guest_edge_) lost_guest_ = guest;
}

bool LockstepSession::depart_returning_guest(const PeerIndex peer) noexcept {
    if (!encode_departure_ || peer >= seats_.size() || departed_[peer] || !keeps_campaign()) return false;
    if (pair().other != peer) // its departure is agreed already, or on its way
        return agreed_departures_.contains(peer) || mesh_excluded(peer) || (agreement_ && agreement_->target == peer);
    if (lost_guest_ != peer && holds_pair()) mesh_->abandon_pair();
    lost_guest_ = peer;
    return true;
}

bool LockstepSession::can_continue_alone() const noexcept {
    // Without a failure: the replacement core of a return that the host took back before its release.
    return awaits_host() && encode_departure_ && (!failure_ || connection_lost_peer_) && adapter_->completed_tick() < options_.final_tick_count;
}

core::Result<void> LockstepSession::continue_alone() {
    if (!can_continue_alone())
        return refused<void>(session_errors::admission, "only the guest of a two-player match that lost its host can continue alone");
    // The loss changed nothing agreed: the simulation stands at its last completed tick and the host's sealed input up to the
    // receive frontier is retained. The next pump departs the host there, whatever its link says by then.
    failure_.reset(); connection_lost_peer_.reset();
    agreement_.reset(); waiting_.reset(); monitor_wait_.reset(); abandon_timing();
    alone_ = true; lost_guest_.reset();
    // The hold for the other player ends with the choice: from here on the lost pair is this session's own departure.
    mesh_.reset(); mesh_replay_.clear(); mesh_pending_.clear(); mesh_removed_ = 0;
    mesh_early_.clear(); mesh_early_since_ms_.clear(); mesh_early_usage_ = {};
    return abort_checkpoint("the connection to the host was lost", false);
}

core::Result<void> LockstepSession::receive_departure(const Received& received, bool deferred) {
    if (rejected_[received.from]) return core::Result<void>::success();
    if (received.frame.front() > departure_ack_kind)
        return reject_frame(received.from, departure_errors::malformed, "unknown reserved departure message kind");
    auto bytes = std::span<const std::uint8_t>(received.frame).subspan(1);
    std::uint64_t target_value{};
    if (!read(bytes, target_value, 4) || target_value >= seats_.size()
        || target_value == self_ || target_value == received.from)
        return reject_frame(received.from, departure_errors::malformed, "invalid departure target or voter");
    const auto target = static_cast<PeerIndex>(target_value);
    // A seat that departed votes no more. One that does not know yet repeats its last vote on a connection that is back.
    if (departed_[received.from] || agreed_departures_.contains(received.from)) return core::Result<void>::success();
    // A seat the mesh removed no longer votes; whatever it still sends over a surviving pair is not part of the roster.
    if (mesh_excluded(received.from)) return core::Result<void>::success();
    if (departed_[target] && !agreed_departures_.contains(target)) {
        // A lagging voter can already have the sealed quit in its input prefix
        // but still need our vote and ACK. Search the whole retained history
        // and reply privately without reopening the local departure.
        std::uint64_t reason{}, frontier{};
        if (received.frame.front() != departure_proposal_kind || !read(bytes, reason, 1)
            || !read(bytes, frontier, 8) || !bytes.empty() || reason < 1 || reason > 2
            || frontier > options_.final_tick_count || transport_->link(received.from) != LinkState::open)
            return core::Result<void>::success();
        // The reply itself includes a proposal. Two settled peers must not
        // echo it indefinitely, but a replacement stream may need a replay.
        const auto pair_key = std::make_pair(target, received.from);
        const auto edge = transport_->edge_identity(received.from);
        const auto prior = quit_reply_edges_.find(pair_key);
        if (prior != quit_reply_edges_.end() && prior->second == edge) return core::Result<void>::success();
        for (const auto& [tick, batch] : recovery_[target]) {
            static_cast<void>(tick);
            for (const auto& command : batch.commands) {
                if (!adapter_->is_departure(command)) continue;
                quit_reply_edges_[pair_key] = edge;
                if (auto sent = send_departure_vote(target, static_cast<DepartureReason>(reason), received.from); !sent) return sent;
                Bytes ack{departure_ack_kind}; append(ack, target, 4); append(ack, command.key.tick, 8);
                return send_mesh_control(received.from, ack);
            }
        }
        return core::Result<void>::success();
    }
    if (agreed_departures_.contains(target)) {
        // Reliable-stream duplicates cannot change an already agreed decision.
        if (received.frame.front() == departure_ack_kind && bytes.size() == 8) {
            std::uint64_t cutoff{}; read(bytes, cutoff, 8);
            if (cutoff == agreed_departures_.at(target).key.tick) return core::Result<void>::success();
        }
        const auto edge = mesh_replay_.find(received.from);
        const bool replaced = edge != mesh_replay_.end() && edge->second.initial_generation != 0
            && transport_->edge_identity(received.from) != 0
            && transport_->edge_identity(received.from) != edge->second.initial_generation;
        if (mesh_ && replaced) {
            if (received.frame.front() == departure_ready_kind && bytes.empty()) return core::Result<void>::success();
            if (received.frame.front() == departure_proposal_kind) {
                std::uint64_t reason{}, frontier{};
                if (read(bytes, reason, 1) && read(bytes, frontier, 8) && bytes.empty() && reason >= 1 && reason <= 3
                    && frontier < options_.final_tick_count
                    && mesh_settled_votes_.contains(target)) {
                    const auto& votes = mesh_settled_votes_.at(target);
                    if (votes.frontiers[received.from] && *votes.frontiers[received.from] == frontier
                        && votes.reasons[received.from] == static_cast<DepartureReason>(reason))
                        return core::Result<void>::success();
                }
            }
            if (received.frame.front() == departure_recovery_kind) {
                auto batch = decode_batch(bytes);
                if (batch && batch.value().sender == target) {
                    const auto tick = batch.value().tick;
                    if (accepted_[target].holds(tick) ? accepted_[target].matches(tick, core::sha256(bytes))
                        : tick >= agreed_departures_.at(target).key.tick) return core::Result<void>::success();
                }
            }
        }
        return reject_frame(received.from, departure_errors::agreement, "message reopens a settled departure");
    }
    if (resync_ || (options_.resync && monitor_ && monitor_->frozen()))
        return refused<void>(resync_errors::overlap, "remote departure overlaps desync recovery");
    if (held_ && held_->target != target)
        return refused<void>(departure_errors::reconnect_hold, "remote departure overlaps held-seat recovery");
    const bool proposal = received.frame.front() == departure_proposal_kind;
    std::uint64_t reason{}, frontier{};
    if (proposal && (!read(bytes, reason, 1) || !read(bytes, frontier, 8) || !bytes.empty()
        || reason < 1 || reason > 3 || frontier >= options_.final_tick_count
        || frontier > adapter_->completed_tick() + input_horizon()))
        return reject_frame(received.from, departure_errors::malformed, "invalid departure proposal");
    const bool pair_loss = reason == static_cast<std::uint64_t>(DepartureReason::pair_loss);
    if (!deferred) {
        const bool queued_sender = deferred_departures_.contains(received.from);
        const bool pending_timing = timing_ && !timing_->retained && !agreement_;
        const bool other_target = agreement_ && agreement_->target != target;
        if (other_target && !queued_sender && !agreement_->acknowledgements[received.from])
            return reject_frame(received.from, departure_errors::agreement, "overlapping departure precedes sender acknowledgement");

        // A live target can supply more input while the vote waits behind a
        // timing or roster decision. Only the voter's own recovery can cover
        // a gap in its original proposal. Check it before starting a departure.
        std::optional<PendingFrontier> pending;
        if (proposal && !pair_loss && (!agreement_ || other_target) && frontier > received_through_[target])
            pending = PendingFrontier{frontier, received_through_[target], last_now_.value_or(0)};
        if (queued_sender || pending_timing || other_target || pending) {
            const auto frame_limit = departure_frame_limit(input_horizon(), seats_.size() - 1);
            if (!deferred_departure_usage_[received.from].reserve(received.frame.size(), frame_limit, max_batch_bytes))
                return reject_frame(received.from, session_errors::resource_limit, "deferred departure controls exceed budget");
            deferred_departures_[received.from].push_back({received, target, pending});
            return core::Result<void>::success();
        }
    }
    if (proposal) {
        // A pair-loss proposal needs the matching accepted decision; the other reasons must not join one.
        if (pair_loss != (mesh_ && mesh_->removal_confirmed(target)))
            return reject_frame(received.from, departure_errors::agreement, "departure reason disagrees with the accepted pair-loss decision");
        if (auto begun = begin_departure(target, static_cast<DepartureReason>(reason)); !begun) return begun;
        if (agreement_ && agreement_->pair_loss != pair_loss)
            return reject_frame(received.from, departure_errors::agreement, "voters disagree whether this is a pair-loss departure");
        auto& previous = agreement_->frontiers[received.from];
        if (previous && (*previous != frontier || agreement_->reasons[received.from] != static_cast<DepartureReason>(reason)))
            return reject_frame(received.from, departure_errors::agreement, "voter changed its departure proposal");
        previous = frontier;
        agreement_->reasons[received.from] = static_cast<DepartureReason>(reason);
        return core::Result<void>::success();
    }
    if (!agreement_ || agreement_->target != target || !agreement_->frontiers[received.from])
        return reject_frame(received.from, departure_errors::agreement, "departure data without voter proposal");
    if (received.frame.front() == departure_recovery_kind) {
        if (agreement_->ready[received.from])
            return reject_frame(received.from, departure_errors::agreement, "recovery after voter ready");
        auto decoded = decode_batch(bytes);
        if (!decoded || decoded.value().sender != target
            || decoded.value().tick >= *agreement_->frontiers[received.from])
            return reject_frame(received.from, departure_errors::malformed, "invalid recovered batch provenance");
        // The voter owns this envelope even though the enclosed batch names the lost seat.
        auto accepted = receive_batch({target, Bytes(bytes.begin(), bytes.end())}, true);
        if (!accepted) return reject_frame(received.from, accepted.error());
        return accepted;
    }
    if (received.frame.front() == departure_ready_kind) {
        if (!bytes.empty()) return reject_frame(received.from, departure_errors::malformed, "trailing ready bytes");
        if (received_through_[target] < *agreement_->frontiers[received.from])
            return reject_frame(received.from, departure_errors::agreement, "voter did not deliver its proposed input frontier");
        agreement_->ready[received.from] = true;
        return core::Result<void>::success();
    }
    std::uint64_t cutoff{};
    if (!read(bytes, cutoff, 8) || !bytes.empty() || cutoff >= options_.final_tick_count
        || !agreement_->ready[received.from])
        return reject_frame(received.from, departure_errors::malformed, "invalid departure acknowledgement");
    auto& previous = agreement_->acknowledgements[received.from];
    if (previous && *previous != cutoff) return reject_frame(received.from, departure_errors::agreement, "voter changed acknowledgement");
    previous = cutoff;
    return advance_departure();
}

core::Result<void> LockstepSession::advance_departure() {
    // Receive still drains at match end, but cannot finalize another departure
    // after replay admission has ended (the same boundary as pump).
    if (adapter_->completed_tick() == options_.final_tick_count) return core::Result<void>::success();
    if (resync_ || (options_.resync && monitor_ && monitor_->frozen()))
        return refused<void>(resync_errors::overlap, "departure finalization overlaps desync recovery");
    auto& state = *agreement_;
    if (mesh_ && mesh_->running() && !state.pair_loss && mesh_->state() != MeshLossState::settling)
        state.since_ms = last_now_.value_or(0);
    std::vector<PeerIndex> unready;
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer)
        if (peer != state.target && !departed_[peer] && !agreed_departures_.contains(peer) && !mesh_excluded(peer)
            && (!state.frontiers[peer] || !state.ready[peer])) unready.push_back(peer);
    const auto two = pair();
    bool alone = settles_alone();
    if (!alone && last_now_.value_or(0) - wait_start(state.since_ms, unready) >= options_.completeness_timeout_ms) {
        // The match is down to two and the other one never finished this vote. The host settles it by itself and gives the guest up:
        // that one may have settled it at another tick, so it can only come back on a fresh base.
        if (!two.other || *two.other == state.target)
            return refused<void>(departure_errors::timeout, "departure agreement timed out");
        if (*two.other < self_) return core::Result<void>::failure(connection_loss(*two.other, "Departure agreement timed out"));
        lost_guest_ = two.other;
        alone = true;
    }
    if (alone && !state.cutoff) state.frontiers[self_] = received_through_[state.target]; // with what the lost voter still delivered
    std::uint64_t cutoff{};
    DepartureReason reason = DepartureReason::timeout;
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer) {
        if (peer == state.target || departed_[peer] || agreed_departures_.contains(peer) || mesh_excluded(peer) || (alone && peer != self_)) continue;
        if (!state.frontiers[peer] || !state.ready[peer]) return core::Result<void>::success();
        cutoff = std::max(cutoff, *state.frontiers[peer]);
        reason = std::min(reason, state.reasons[peer]);
    }
    if (state.pair_loss) reason = DepartureReason::pair_loss;
    if (state.cutoff) cutoff = *state.cutoff; // voted already; a voter lost since then does not change it
    std::optional<sim::SeatCommandKey> sealed_quit;
    for (const auto& [tick, batch] : recovery_[state.target]) {
        static_cast<void>(tick);
        for (const auto& command : batch.commands)
            if (adapter_->is_departure(command) && (!sealed_quit || command.key < *sealed_quit)) sealed_quit = command.key;
    }
    if (sealed_quit) { cutoff = sealed_quit->tick; reason = DepartureReason::quit; }
    if (!state.cutoff) {
        if (cutoff >= options_.final_tick_count
            || (sealed_quit ? received_through_[state.target] <= cutoff
                : cutoff < adapter_->completed_tick() || received_through_[state.target] != cutoff))
            return refused<void>(departure_errors::agreement, "recovery does not cover agreed frontier");
        state.cutoff = cutoff;
        state.acknowledgements[self_] = cutoff;
        Bytes ack{departure_ack_kind}; append(ack, state.target, 4); append(ack, cutoff, 8);
        if (auto sent = broadcast_departure(ack); !sent) return sent;
    }
    bool received_survivor_vote{};
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer) {
        if (peer == state.target || departed_[peer] || agreed_departures_.contains(peer) || mesh_excluded(peer) || (alone && peer != self_)) continue;
        if (!state.acknowledgements[peer]) return core::Result<void>::success();
        if (*state.acknowledgements[peer] != cutoff)
            return refused<void>(departure_errors::agreement, "departure cutoff votes disagree");
        received_survivor_vote = received_survivor_vote || peer != self_;
    }
    if (mesh_) {
        mesh_departure_ack_ = std::make_pair(state.target, cutoff);
        mesh_settled_votes_[state.target] = {state.frontiers, state.reasons};
    }
    // An opted-in diagnosed freeze failed above; it cannot turn the same vote
    // into a locally chosen ordinary departure instead of a reconnect hold.
    if (options_.reconnect && options_.reconnect->allow_rejoin && reconnect_available_ && !state.reconnect_expired && !state.pair_loss && !sealed_quit
        && (options_.resync || !monitor_ || !monitor_->frozen())) {
        held_ = HeldSeat{state.target, cutoff, last_now_.value_or(0), state.reconnect_epoch,
            std::vector<bool>(seats_.size()), std::vector<bool>(seats_.size()), std::vector<bool>(seats_.size()),
            false, false, false, false, false, {}, 0};
        held_->reason = reason;
        held_->progress_since_ms = held_->since_ms;
        agreement_.reset();
        return core::Result<void>::success();
    }
    // GCMP-09 / D5 may continue a campaign alone with fallback control. This never bypasses a required survivor
    // vote: all original survivors proved their frontiers/acks above. MP-34/36 retain connection loss by default.
    // With two seats left the host keeps the campaign, and the guest waits for its player's choice.
    const bool plays_on = !received_survivor_vote
        && options_.unconfirmed_departure != UnconfirmedDeparture::connection_loss && !awaits_host();
    if (!sealed_quit && !state.pair_loss && !plays_on
        && (reason == DepartureReason::timeout || !received_survivor_vote)) {
        auto loss = connection_loss(alone && awaits_host() ? *two.other : state.target, "Peer departure was not confirmed");
        if (awaits_host() && reason != DepartureReason::timeout)
            loss = diagnostic(session_errors::link_closed, "The connection to the host was lost.");
        return core::Result<void>::failure(std::move(loss));
    }
    if (plays_on && !sealed_quit && !keeps_campaign()) recovery_split_ = true;
    const auto cursor = command_cursors_[state.target];
    if (cursor && *cursor == std::numeric_limits<std::uint64_t>::max())
        return refused<void>(departure_errors::agreement, "departure sequence exhausted");
    if (monitor_ && !departed_[state.target]) {
        auto changed = monitor_->on_departure(state.target, cutoff);
        if (!changed) return changed;
    }
    quit_in_batch_[state.target] = sealed_quit.has_value();
    agreed_departures_[state.target] = {sealed_quit.value_or(sim::SeatCommandKey{
        cutoff, seats_[state.target].seat, cursor ? *cursor + 1 : 0}), reason};
    completed_reconnect_epoch_ = std::max(completed_reconnect_epoch_, state.reconnect_epoch);
    pending_rejoin_.reset(); pending_rejoin_proofs_.clear(); pending_expiry_proofs_.clear();
    agreement_.reset();
    return core::Result<void>::success();
}

core::Result<void> LockstepSession::check_departure_prefix(PeerIndex sender) {
    auto& frames = deferred_departures_.at(sender);
    auto& proposal = frames.front();
    auto& claim = *proposal.pending;
    // Inspect each new frame once, leaving the stream intact for normal admission
    // after READY. An incomplete prefix must not publish inputs or open a vote.
    while (claim.checked < frames.size()) {
        const auto& next = frames[claim.checked++];
        if (next.target != proposal.target)
            return reject_frame(sender, departure_errors::agreement, "departure target changed before ready");
        const auto& frame = next.message.frame;
        const auto payload = std::span<const std::uint8_t>(frame).subspan(5); // kind and validated target
        if (frame.front() == departure_recovery_kind) {
            auto batch = decode_batch(payload);
            if (!batch || batch.value().sender != proposal.target || batch.value().tick >= claim.claimed
                || batch.value().tick > claim.through)
                return reject_frame(sender, departure_errors::malformed, "invalid recovery prefix");
            if (batch.value().tick == claim.through) ++claim.through;
        } else if (frame.front() == departure_ready_kind) {
            if (!payload.empty() || claim.through != claim.claimed)
                return reject_frame(sender, departure_errors::agreement, "ready without the promised recovery prefix");
            proposal.pending.reset();
            return core::Result<void>::success();
        } else if (frame != proposal.message.frame) {
            return reject_frame(sender, departure_errors::agreement, "unexpected message before recovery ready");
        }
    }
    if (last_now_.value_or(0) - claim.since_ms >= options_.completeness_timeout_ms)
        return reject_frame(sender, departure_errors::timeout, "missing departure recovery prefix");
    return core::Result<void>::success();
}

core::Result<void> LockstepSession::service_departures(bool receive_drained) {
    observe_guest_stream();
    if (agreement_) {
        if (auto advanced = advance_departure(); !advanced) return advanced;
    }
    // Different streams may be on different decisions. A later decision on
    // one stream cannot obstruct another stream's votes for the current one.
    bool progressed = true;
    while (progressed) {
        progressed = false;
        for (auto entry = deferred_departures_.begin(); entry != deferred_departures_.end();) {
            const auto sender = entry->first;
            auto& next = entry->second.front();
            // The target may have quit while READY was in flight. Its proposal
            // still needs the private reply, even during another agreement.
            const bool settled = departed_[next.target] || agreed_departures_.contains(next.target);
            if (!settled && ((timing_ && !timing_->retained && !agreement_)
                || (agreement_ && agreement_->target != next.target))) {
                ++entry;
                continue;
            }
            if (!settled && next.pending && !rejected_[sender] && !departed_[sender]) {
                if (auto checked = check_departure_prefix(sender); !checked) return checked;
            }
            if (rejected_[sender] || departed_[sender] || (!settled && next.pending && transport_->link(sender) == LinkState::closed)) {
                deferred_departure_usage_[sender] = {};
                entry = deferred_departures_.erase(entry);
                continue;
            }
            if (!settled && next.pending) { ++entry; continue; }
            auto frame = std::move(next.message);
            auto& usage = deferred_departure_usage_[frame.from];
            usage.bytes -= frame.frame.size();
            --usage.frames;
            entry->second.pop_front();
            if (entry->second.empty()) entry = deferred_departures_.erase(entry);
            else ++entry;
            if (auto accepted = receive_departure(frame, true); !accepted) return accepted;
            progressed = true;
        }
        if (agreement_) {
            if (auto advanced = advance_departure(); !advanced) return advanced;
        }
    }
    // Scan after settling/draining: a previously postponed local loss must
    // begin before any timing service or simulation advancement sees its voter.
    for (std::size_t pass = 0; pass < seats_.size(); ++pass) {
        while (!agreement_ && !mesh_pending_.empty() && receive_drained) {
            const auto target = mesh_pending_.front();
            if (departed_[target] || agreed_departures_.contains(target)) { mesh_pending_.pop_front(); continue; }
            if (auto begun = begin_departure(target, DepartureReason::pair_loss); !begun) return begun;
            break;
        }
        // While three or more seats are active, a closed pair belongs to the mesh incident, not to a single-seat departure.
        if (encode_departure_ && receive_drained)
            for (PeerIndex peer = 0; peer < seats_.size(); ++peer) {
                if (peer == self_ || departed_[peer] || agreed_departures_.contains(peer) || (mesh_ && mesh_->owns_closed_link(peer))
                    || (held_ && held_->target == peer) || (!stream_closed(peer) && !alone_)) continue;
                if (auto begun = begin_departure(peer, options_.closed_link_reason ? options_.closed_link_reason(peer)
                    : DepartureReason::disconnect); !begun) return begun;
            }
        if (!agreement_) return core::Result<void>::success();
        if (auto advanced = advance_departure(); !advanced) return advanced;
        if (agreement_ || held_) return core::Result<void>::success();
    }
    return core::Result<void>::success();
}

} // namespace eawr::net
