#include "lockstep_session_internal.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/net/desync_monitor.hpp"
#include "eawr/net/galactic_join.hpp"
#include "eawr/net/setup.hpp"
#include "eawr/sim/galactic/types.hpp"
#include <algorithm>
#include <chrono>
#include <limits>

namespace eawr::net {
using namespace lockstep_detail;

namespace {
core::Result<void> validate_batch(const SealedBatch& batch) {
    if (batch.sender >= max_match_seats || batch.tick >= sim::galactic::galactic_max_ticks || batch.sequence != batch.tick
        || batch.commands.size() > max_batch_commands)
        return refused<void>(session_errors::malformed, "invalid sealed batch envelope");
    std::optional<sim::SeatCommandKey> previous;
    std::size_t size = 25;
    for (const auto& command : batch.commands) {
        if (command.key.tick != batch.tick || command.key.seat.value == 0 || command.bytes.empty()
            || (previous && (previous->seat != command.key.seat || previous->sequence >= command.key.sequence)))
            return refused<void>(session_errors::malformed, "sealed command key disagrees with envelope or order");
        if (size > max_batch_bytes - 16 || command.bytes.size() > max_batch_bytes - size - 16)
            return refused<void>(session_errors::resource_limit, "sealed batch exceeds byte limit");
        size += 16 + command.bytes.size();
        previous = command.key;
    }
    return core::Result<void>::success();
}
} // namespace

core::Result<Bytes> encode_batch(const SealedBatch& batch) {
    if (auto valid = validate_batch(batch); !valid) return core::Result<Bytes>::failure(valid.error());
    Bytes frame{sealed_batch_kind};
    append(frame, batch.sender, 4);
    append(frame, batch.tick, 8);
    append(frame, batch.sequence, 8);
    append(frame, batch.commands.size(), 4);
    for (const auto& command : batch.commands) {
        append(frame, command.key.seat.value, 4);
        append(frame, command.key.sequence, 8);
        append(frame, command.bytes.size(), 4);
        frame.insert(frame.end(), command.bytes.begin(), command.bytes.end());
    }
    return core::Result<Bytes>::success(std::move(frame));
}

core::Result<SealedBatch> decode_batch(std::span<const std::uint8_t> frame) {
    if (frame.empty() || frame.size() > max_batch_bytes || frame.front() != sealed_batch_kind)
        return refused<SealedBatch>(session_errors::malformed, "invalid batch kind or frame size");
    frame = frame.subspan(1);
    std::uint64_t sender{}, tick{}, sequence{}, count{};
    if (!read(frame, sender, 4) || !read(frame, tick, 8) || !read(frame, sequence, 8)
        || !read(frame, count, 4) || count > max_batch_commands || count > frame.size() / 16)
        return refused<SealedBatch>(session_errors::malformed, "truncated batch or invalid command count");
    SealedBatch batch{static_cast<PeerIndex>(sender), tick, sequence, {}};
    for (std::uint64_t index = 0; index < count; ++index) {
        std::uint64_t seat{}, command_sequence{}, length{};
        if (!read(frame, seat, 4) || !read(frame, command_sequence, 8) || !read(frame, length, 4)
            || length == 0 || length > frame.size())
            return refused<SealedBatch>(session_errors::malformed, "truncated command or invalid payload length");
        batch.commands.push_back({{tick, sim::SeatId{static_cast<std::uint32_t>(seat)}, command_sequence},
            Bytes(frame.begin(), frame.begin() + static_cast<std::ptrdiff_t>(length))});
        frame = frame.subspan(static_cast<std::size_t>(length));
    }
    if (!frame.empty()) return refused<SealedBatch>(session_errors::malformed, "trailing batch bytes");
    if (auto valid = validate_batch(batch); !valid) return core::Result<SealedBatch>::failure(valid.error());
    return core::Result<SealedBatch>::success(std::move(batch));
}

core::Result<sim::SeatCommandKey> LockstepSession::submit(
    const EncodeIntent& encode, const std::optional<std::uint64_t> input_epoch) {
    if (failure_) return core::Result<sim::SeatCommandKey>::failure(*failure_);
    if (checkpoint_ || recovery_rejoin_ || departed_[self_] || agreement_ || held_ || resync_
        || (options_.resync && monitor_ && monitor_->frozen())
        || (options_.reconnect && options_.reconnect->rejoin_source))
        return refused<sim::SeatCommandKey>(session_errors::admission, "seat departed or agreement pending");
    const auto completed = adapter_->completed_tick();
    if (input_epoch && (!options_.keep_admission_tick_open || *input_epoch > completed))
        return refused<sim::SeatCommandKey>(session_errors::admission, "invalid LAN producer epoch");
    auto tick = std::max(next_seal_, input_epoch.value_or(completed) + options_.input_delay);
    // A decrease must not put a newer seat sequence before an older pending command.
    if (options_.adaptive_timing && !pending_.empty()) tick = std::max(tick, pending_.rbegin()->first);
    if (!seats_[self_].may_submit || !encode || tick >= options_.final_tick_count
        || next_sequence_ == std::numeric_limits<std::uint64_t>::max())
        return refused<sim::SeatCommandKey>(session_errors::admission, "no authorized open input tick or sequence");
    const sim::SeatCommandKey key{tick, seats_[self_].seat, next_sequence_};
    auto encoded = encode(key);
    if (!encoded) return core::Result<sim::SeatCommandKey>::failure(encoded.error());
    SeatInput input{key, std::move(encoded).value()};
    if (auto valid = adapter_->validate(input); !valid) return core::Result<sim::SeatCommandKey>::failure(valid.error());
    auto candidate = pending_[tick];
    candidate.push_back(std::move(input));
    auto frame = encode_batch({self_, tick, tick, candidate});
    if (!frame) return core::Result<sim::SeatCommandKey>::failure(frame.error());
    pending_[tick] = std::move(candidate);
    ++next_sequence_;
    return core::Result<sim::SeatCommandKey>::success(key);
}

bool LockstepSession::admit_history_order(PeerIndex peer, const SeatInput& input) {
    if (!options_.reconnect) return true;
    const auto& policy = *options_.reconnect;
    return history_budgets_[peer].admit(input, policy.max_log_bytes - policy.setup.size(), seats_.size(),
        [&] { return adapter_->is_departure(input); });
}

core::Result<void> LockstepSession::seal() {
    const auto completed = adapter_->completed_tick();
    auto through = completed + options_.input_delay
        - (options_.keep_admission_tick_open ? 1U : 0U);
    if (options_.keep_admission_tick_open && options_.pending_input_epoch)
        if (const auto epoch = options_.pending_input_epoch(); epoch && *epoch <= completed)
            through = std::min(through, *epoch + options_.input_delay - 1U);
    if (checkpoint_) {
        const auto limit = checkpoint_->cutoff.value_or(*checkpoint_->drains[self_]);
        if (limit == 0) return refused<void>(session_errors::options, "invalid save cutoff");
        through = std::min(through, limit - 1);
    }
    while (next_seal_ < options_.final_tick_count && next_seal_ <= through) {
        SealedBatch batch{self_, next_seal_, next_seal_, {}};
        if (auto found = pending_.find(next_seal_); found != pending_.end()) {
            batch.commands = std::move(found->second);
            pending_.erase(found);
        }
        auto frame = encode_batch(batch);
        if (!frame) return core::Result<void>::failure(frame.error());
        for (PeerIndex peer = 0; peer < seats_.size(); ++peer) {
            if (peer == self_ || departed_[peer] || agreed_departures_.contains(peer) || mesh_excluded(peer)
                || (agreement_ && agreement_->target == peer) || (held_ && held_->target == peer)
                || stream_closed(peer)) continue;
            if (mesh_) {
                const auto replay = mesh_replay_.find(peer);
                if (replay != mesh_replay_.end() && (replay->second.cursor < next_seal_ || !replay->second.controls.empty())) continue;
            }
            auto sent = transport_->send(peer, frame.value());
            if (sent) last_sent_batch_[peer] = next_seal_;
            if (sent && mesh_) {
                const auto replay = mesh_replay_.find(peer);
                if (replay != mesh_replay_.end()) replay->second.cursor = next_seal_ + 1;
            }
            // A stream can close during send. Already received complete ticks remain usable;
            // a missing batch from this peer is diagnosed by completeness below.
            if (!sent && !send_lost(peer) && !(mesh_ && mesh_->owns_closed_link(peer))) return sent;
        }
        if (stage_observer_) for (const auto& input : batch.commands)
            stage_observer_("seal", input, adapter_->completed_tick());
        if (mesh_ && !mesh_tail_unavailable_) {
            constexpr std::size_t tail_limit = 8 * max_batch_bytes;
            if (frame.value().size() > tail_limit - mesh_tail_bytes_) {
                mesh_tail_unavailable_ = true; recovery_[self_].clear(); mesh_tail_bytes_ = 0;
                for (auto& [peer, replay] : mesh_replay_) {
                    if (replay.cursor >= next_seal_ && replay.controls.empty()) continue;
                    transport_->fail_repair(peer, 1794); replay.controls.clear(); replay.bytes = 0;
                }
            } else {
                recovery_[self_].emplace(next_seal_, batch); mesh_tail_bytes_ += frame.value().size();
            }
        }
        // Preserve wire digests, recovery evidence and producer cursors. Only admitted
        // orders enter the open reconnect frontier and, later, the simulation.
        if (!batch.commands.empty()) command_cursors_[self_] = batch.commands.back().key.sequence;
        std::erase_if(batch.commands, [&](const auto& input) { return !admit_history_order(self_, input); });
        ready_[next_seal_].emplace(self_, std::move(batch));
        ++next_seal_;
    }
    return core::Result<void>::success();
}

core::Result<void> LockstepSession::pump_galactic_recovery(bool obsolete_owner, bool published_owner, std::optional<PeerIndex> needed) {
    if (!galactic_recovery_handler_ || (!obsolete_owner && !published_owner && !failure_ && (!encode_departure_ || !departed_[self_])))
        return core::Result<void>::success();
    // Preserve the old active owner on a pre-commit refusal, and give the
    // published owner a boundary at release. Both must retain gameplay frames.
    const auto budget = obsolete_owner || published_owner ? std::size_t{1} : options_.max_frames_per_pump;
    for (std::size_t count = 0; count < budget; ++count) {
        auto frame = transport_->poll();
        if (!frame) break;
        const auto from = frame->from;
        if (from >= seats_.size() || from == self_) continue;
        if (!frame->frame.empty() && galactic_recovery_kind(frame->frame.front()))
            galactic_recovery_handler_(std::move(*frame));
        else if (!frame->frame.empty() && frame->frame.front() == busy_notice_kind) continue; // nothing to retain
        else if (published_owner || (obsolete_owner && !failure_ && (!encode_departure_ || !departed_[self_]))) {
            if (rejected_[from]) { // what was still under way from a connection that was refused
                const auto edge = transport_->edge_identity(from);
                if (edge == 0 || edge == *rejected_[from]) continue;
            }
            constexpr std::size_t byte_limit = 8 * max_batch_bytes;
            const auto frame_limit = departure_frame_limit(input_horizon(), seats_.size() - 1);
            if (frame->frame.size() <= max_batch_bytes + 5
                && galactic_recovery_usage_[from].reserve(frame->frame.size(), frame_limit, byte_limit)) {
                galactic_recovery_input_.push_back(std::move(*frame));
                continue;
            }
            // Too much costs the player who sent it, never this one, unless this one cannot go on without that player.
            if (needed == from) return refused<void>(session_errors::resource_limit, "retained recovery input exceeds its bound");
            std::erase_if(galactic_recovery_input_, [&](const Received& kept) { return kept.from == from; });
            galactic_recovery_usage_[from] = {};
            rejected_[from].reset(); // an earlier refusal was of another connection: this one is closed as well
            static_cast<void>(reject_frame(from, session_errors::resource_limit, "retained recovery input exceeds its bound"));
        }
    }
    return core::Result<void>::success();
}
void LockstepSession::adopt_galactic_recovery_input(LockstepSession& replaced) {
    for (auto& frame : replaced.galactic_recovery_input_) galactic_recovery_input_.push_back(std::move(frame));
    for (std::size_t peer = 0; peer < galactic_recovery_usage_.size(); ++peer) {
        galactic_recovery_usage_[peer].frames += replaced.galactic_recovery_usage_[peer].frames;
        galactic_recovery_usage_[peer].bytes += replaced.galactic_recovery_usage_[peer].bytes;
    }
    replaced.galactic_recovery_input_.clear();
    replaced.galactic_recovery_usage_ = {};
}
core::Result<void> LockstepSession::receive(Received received) {
    const auto from = received.from;
    if (from >= seats_.size() || from == self_)
        return refused<void>(session_errors::malformed, "invalid transport sender");
    if (rejected_[from]) {
        const auto edge = transport_->edge_identity(from);
        if (edge == 0 || edge == *rejected_[from]) return core::Result<void>::success();
        // A campaign's return, and a new person on that seat, come over a new stream too. Only their own messages pass: the seat stays
        // out of this session, and the one that replaces it at the return begins with a clean record.
        if (galactic_recovery_handler_ && !received.frame.empty() && galactic_recovery_kind(received.frame.front())) {
            galactic_recovery_handler_(std::move(received));
            return core::Result<void>::success();
        }
        // A replacement stream for an active seat must be able to exchange mesh votes and replay
        // its sealed tail. Once removal is confirmed, only the held-seat handshake can admit it.
        const bool repair = mesh_ && mesh_->owns_closed_link(from) && (mesh_active() & mesh_seat(from))
            && !mesh_->removal_confirmed(from);
        const bool rejoin = held_ && held_->target == from && !received.frame.empty() && received.frame.front() == rejoin_hello_kind;
        if (!repair && !rejoin) return core::Result<void>::success();
        rejected_[from].reset();
    }
    heard_ms_[from] = last_now_.value_or(0);
    // #10791: valid in every state of the session, a held or restoring one included: it changes only the waits below.
    if (!received.frame.empty() && received.frame.front() == busy_notice_kind) {
        if (received.frame.size() != 9)
            return reject_frame(received.from, session_errors::malformed, "busy notice has invalid sender or size");
        busy_heard_[received.from] = last_now_.value_or(0);
        return core::Result<void>::success();
    }
    if (galactic_recovery_handler_ && !received.frame.empty() && galactic_recovery_kind(received.frame.front())) {
        galactic_recovery_handler_(std::move(received));
        return core::Result<void>::success();
    }
    if (!received.frame.empty() && (received.frame.front() == timing_proposal_kind || received.frame.front() == timing_ready_kind)) {
        if (received.frame.size() != 17)
            return reject_frame(received.from, timing_errors::malformed, "timing frame has invalid sender or size");
        return receive_timing(received);
    }
    if (received.frame.empty() || received.frame.size() > max_batch_bytes + 5)
        return reject_frame(received.from, session_errors::malformed, "frame has invalid transport sender or size");
    const auto kind = received.frame.front();
    if (kind == session_abort_kind) return receive_abort(received);
    if (kind >= checkpoint_drain_kind && kind <= checkpoint_release_kind) return receive_checkpoint(received);
    if (kind >= mesh_report_kind && kind <= mesh_confirm_kind) {
        if (!mesh_ && alone_) return core::Result<void>::success(); // this guest no longer waits for the host
        if (!mesh_) return reject_frame(received.from, mesh_errors::malformed, "pair-loss control without a room mesh");
        auto result = mesh_->receive(received, std::chrono::milliseconds(last_now_.value_or(0)));
        if (!result && result.error().code == mesh_errors::malformed) return reject_frame(from, result.error());
        return result;
    }
    if (kind >= resync_vote_kind && kind <= resync_abort_kind) return receive_resync(received);
    if (options_.reconnect && !options_.reconnect->allow_rejoin && kind >= rejoin_hello_kind && kind <= rejoin_expire_kind)
        return receive_reconnect(received);
    if (resync_ && kind >= rejoin_hello_kind && kind <= rejoin_expire_kind)
        return reject_frame(received.from, resync_errors::overlap, "reconnect overlaps desync recovery");
    if (kind >= rejoin_hello_kind && kind <= rejoin_expire_kind) return receive_reconnect(received);
    // A replacement stream cannot submit gameplay before its barrier proof.
    if (options_.reconnect && options_.reconnect->rejoin_source && !rejoin_restored_) {
        reconnect_notice(reconnect_errors::stale, "ignored pre-restoration traffic on the replacement stream");
        return core::Result<void>::success();
    }
    if (held_ && received.from == held_->target && kind == sealed_batch_kind && !held_->resuming) {
        reconnect_notice(reconnect_errors::stale, "ignored delayed gameplay from a held seat");
        return core::Result<void>::success();
    }
    if (kind >= departure_proposal_kind && kind <= 55) {
        bool queued{};
        if (auto early = queue_mesh_departure(received, queued); !early) return early;
        if (queued) return core::Result<void>::success();
        return receive_departure(received);
    }
    if (kind != sealed_batch_kind) {
        // The old monitor window ends at the independently proved rejoin barrier.
        // Its in-flight exchanges cannot gate headless advancement to that barrier.
        if (resync_ && kind >= 32 && kind <= 39 && received.frame.size() >= 17) {
            auto envelope = std::span<const std::uint8_t>(received.frame).subspan(1);
            std::uint64_t first{}, last{};
            if (read(envelope, first, 8) && read(envelope, last, 8) && last > resync_->tick) {
                if (resync_->monitor_counts[from] >= 2)
                    return reject_frame(received.from, resync_errors::malformed, "resync monitor tail exceeds its bound");
                ++resync_->monitor_counts[from];
                resync_->monitor_frames.push_back(std::move(received));
                return core::Result<void>::success();
            }
        }
        if (held_ && kind >= 32 && kind <= 39) return core::Result<void>::success();
        if (kind >= 32 && kind <= 39 && monitor_) return receive_monitor(received);
        if (!handler_) return reject_frame(from, session_errors::malformed, "unhandled session message kind");
        // A well-formed refusal is its sender's decision, not a damaged message. During setup the room ends the attempt and
        // still has to tell that player so; in a match of two it ends the match with the sender's reason. In a larger
        // running match only the sender leaves.
        const bool refusal = kind == setup_refuse_kind && (!encode_departure_ || seats_.size() == 2)
            && decode_setup_refusal(received.frame);
        auto result = handler_(std::move(received));
        if (!result && !refusal) return reject_frame(from, result.error());
        return result;
    }
    auto accepted = receive_batch(received, false);
    if (!accepted) return reject_frame(from, accepted.error());
    return accepted;
}

core::Result<void> LockstepSession::receive_monitor(const Received& received) {
    if (rejected_[received.from]) return core::Result<void>::success();
    // The session knows the agreed end even before record() seals this window.
    // A standalone monitor can instead be finished at an arbitrary partial tick.
    if (received.frame.front() == desync_combined_kind && received.frame.size() == 1 + 8 + 8 + 64 + 1) {
        auto bytes = std::span<const std::uint8_t>(received.frame).subspan(1 + 8);
        std::uint64_t last{};
        // A victory can end the match at any earlier tick. The monitor checks such an end against our own (false_match_ends).
        if (!read(bytes, last, 8) || last > options_.final_tick_count
            || (received.frame.back() == 0 && last == options_.final_tick_count))
            return reject_frame(received.from, "EAWR-NET-0401", "desync summary contradicts the agreed match end");
    }
    auto result = monitor_->receive(received);
    // A monitor can also fail while sending its own evidence.
    if (!result && result.error().code == "EAWR-NET-0401") return reject_frame(received.from, result.error());
    return result;
}

// Only peer validation errors come here. Local service failures and accepted
// aborts still propagate to pump. A setup or fixed-roster session cannot install
// a departure, so retain its typed refusal without announcing a simulation error.
core::Result<void> LockstepSession::reject_frame(PeerIndex from, core::Diagnostic error) {
    if (!rejected_[from]) {
        rejected_[from] = transport_->edge_identity(from);
        transport_->fail_repair(from, 101); // EAWR-NET-0101, malformed session message
    }
    if (!encode_departure_ || (options_.reconnect && options_.reconnect->rejoin_source))
        return core::Result<void>::failure(std::move(error));
    return core::Result<void>::success();
}

core::Result<void> LockstepSession::reject_frame(PeerIndex from, std::string_view code, std::string message) {
    return reject_frame(from, diagnostic(code, std::move(message)));
}

core::Result<void> LockstepSession::receive_batch(const Received& received, bool recovery) {
    const auto sender = received.from;
    if (departed_[sender] || agreed_departures_.contains(sender)) return core::Result<void>::success();
    if (agreement_ && agreement_->target == sender && !recovery) return core::Result<void>::success();
    auto decoded = decode_batch(received.frame);
    if (!decoded) return core::Result<void>::failure(decoded.error());
    const auto& batch = decoded.value();
    if (batch.sender != sender)
        return refused<void>(session_errors::admission, "batch sender does not match authenticated stream");
    const auto digest = core::sha256(received.frame);
    const auto expected = received_through_[sender];
    if (batch.tick < expected) {
        if (accepted_[sender].matches(batch.tick, digest)) return core::Result<void>::success();
        return refused<void>(session_errors::conflicting_duplicate, "late batch contradicts accepted sealed input");
    }
    if (batch.tick != expected)
        return refused<void>(session_errors::stream_gap, "reliable stream lost or reordered a sealed batch");
    if (received.received_at) {
        const auto now = std::chrono::steady_clock::now();
        const auto age = std::chrono::duration_cast<std::chrono::microseconds>(now - *received.received_at).count();
        if (age >= 0) {
            auto& stats = input_receipts_[sender];
            if (!stats.window_at || now - *stats.window_at >= std::chrono::seconds(1)) { stats = {}; stats.window_at = now; }
            ++stats.samples; stats.total_us += static_cast<std::uint64_t>(age);
            stats.max_us = std::max(stats.max_us, static_cast<std::uint64_t>(age));
        }
    }
    if (batch.tick >= options_.final_tick_count || batch.tick > adapter_->completed_tick() + input_horizon() - 1)
        return refused<void>(session_errors::resource_limit, "batch exceeds reachable input horizon");
    auto cursor = command_cursors_[sender];
    bool quit = false;
    for (const auto& input : batch.commands) {
        if (!seats_[sender].may_submit || input.key.seat != seats_[sender].seat
            || (cursor && input.key.sequence <= *cursor))
            return refused<void>(session_errors::admission, "seat not bound to sender or command sequence does not advance");
        if (auto valid = adapter_->validate(input); !valid) return valid;
        cursor = input.key.sequence;
        if (adapter_->is_departure(input)) quit = true;
    }
    if (quit) quit_seen_[sender] = true;
    command_cursors_[sender] = cursor;
    accepted_[sender].push(digest, input_horizon());
    recovery_[sender].emplace(batch.tick, batch);
    if (stage_observer_) for (const auto& input : batch.commands)
        stage_observer_("receive", input, adapter_->completed_tick());
    // As on the sealing peer, charge in stream order, once, after duplicate checks.
    std::erase_if(decoded.value().commands, [&](const auto& input) { return !admit_history_order(sender, input); });
    ready_[batch.tick].emplace(sender, std::move(decoded).value());
    ++received_through_[sender];
    if (!recovery) drop_overtaken_vote(sender);
    return core::Result<void>::success();
}


core::Result<void> LockstepSession::broadcast_checkpoint(const Bytes& frame) {
    if (checkpoint_) ++checkpoint_->frames_out;
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer) {
        if (peer == self_ || !(checkpoint_ ? checkpoint_->voters[peer] : timing_voter(peer))) continue;
        if (stream_closed(peer)) continue;
        auto sent = transport_->send(peer, frame);
        // A voter of this barrier that has departed since needs no word of it, and a pair the mesh owns is its decision.
        if (!sent && !send_lost(peer) && timing_voter(peer) && !(mesh_ && mesh_->owns_closed_link(peer))) return sent;
    }
    return core::Result<void>::success();
}
namespace {
// The barrier epoch a save control names (its first field after the kind byte); 0 for a truncated frame.
std::uint64_t checkpoint_control_epoch(const Received& received) {
    std::uint64_t epoch{};
    auto body = std::span<const std::uint8_t>(received.frame);
    if (body.empty()) return 0;
    body = body.subspan(1);
    return read(body, epoch, 8) ? epoch : 0;
}
} // namespace

// Controls for this epoch (or older, which are stale) leave the early queue; those of a later barrier stay for their own
// begin. Only this barrier's own controls are replayed, so a later barrier's control can never fail this one.
std::vector<Received> LockstepSession::take_early_checkpoint(std::uint64_t epoch) {
    std::vector<Received> mine;
    std::deque<Received> later;
    for (auto& message : std::exchange(early_checkpoint_, {})) {
        const auto at = checkpoint_control_epoch(message);
        if (at == epoch) mine.push_back(std::move(message));
        else if (at > epoch) later.push_back(std::move(message));
    }
    early_checkpoint_ = std::move(later);
    return mine;
}
namespace {
std::uint64_t micros_between(const std::chrono::steady_clock::time_point from, const std::chrono::steady_clock::time_point to) {
    return to > from ? static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(to - from).count()) : 0U;
}
} // namespace
// Observer only: turns the barrier phase marks into the report the save log line prints. Reads the clock once.
void LockstepSession::report_checkpoint(const CheckpointBarrier& barrier, const bool agreed, std::string refusal,
    const std::uint64_t commit_us) {
    if (!checkpoint_callbacks_ || !checkpoint_callbacks_->report) return;
    const auto& marks = barrier.marks;
    const auto now = std::chrono::steady_clock::now();
    CheckpointReport out;
    out.epoch = barrier.epoch; out.cutoff_tick = barrier.cutoff.value_or(0); out.attempt = checkpoint_attempts_;
    out.self = self_; out.leader = barrier.leader; out.agreed = agreed; out.refusal = std::move(refusal);
    out.voters = static_cast<std::uint32_t>(std::count(barrier.voters.begin(), barrier.voters.end(), true));
    if (marks.has_cutoff) out.begin_to_cutoff_us = micros_between(marks.begin, marks.cutoff);
    if (marks.has_cutoff && marks.has_limit) out.cutoff_to_limit_us = micros_between(marks.cutoff, marks.limit);
    if (barrier.captured) out.capture_us = micros_between(marks.capture_start, marks.capture_end);
    if (marks.has_proofs) out.proof_wait_us = micros_between(marks.capture_end, marks.proofs);
    if (marks.has_release && marks.has_proofs) out.release_wait_us = micros_between(marks.proofs, marks.release);
    out.commit_us = commit_us; out.total_us = micros_between(marks.begin, now);
    out.frames_out_per_peer = barrier.frames_out;
    for (PeerIndex peer = 0; peer < barrier.voters.size(); ++peer) {
        if (!barrier.voters[peer]) continue;
        CheckpointPeerReport row; row.peer = peer;
        if (peer < barrier.drain_at.size() && barrier.drain_at[peer]) row.drain_us = micros_between(marks.begin, *barrier.drain_at[peer]);
        if (peer < barrier.proof_at.size() && barrier.proof_at[peer]) row.proof_us = micros_between(marks.begin, *barrier.proof_at[peer]);
        if (peer < barrier.frames_in.size()) row.frames_in = barrier.frames_in[peer];
        out.frames_in += row.frames_in;
        if (peer != self_ && barrier.proof_at.size() > peer && barrier.proof_at[peer] && (!out.has_slowest || row.proof_us > out.slowest_proof_us)) {
            out.has_slowest = true; out.slowest = peer; out.slowest_proof_us = row.proof_us;
        }
        out.peers.push_back(row);
    }
    if (barrier.captured) {
        const auto own = micros_between(marks.begin, marks.capture_end);
        if (!out.has_slowest || own >= out.slowest_proof_us) { out.has_slowest = true; out.slowest = self_; out.slowest_proof_us = own; }
    }
    // A diagnostic consumer cannot end a match or change a barrier.
    try { checkpoint_callbacks_->report(out); } catch (...) {}
}
core::Result<void> LockstepSession::abort_checkpoint(std::string message, bool broadcast, bool busy) {
    if (!checkpoint_) return core::Result<void>::success();
    const auto epoch = checkpoint_->epoch;
    if (broadcast && self_ != checkpoint_->leader) {
        // A peer can request refusal, but cannot withdraw its proof or decide
        // locally: the host may already have committed and sent its release.
        if (!checkpoint_->refusal_requested) {
            checkpoint_->refusal_requested = true;
            Bytes frame{checkpoint_release_kind}; append(frame, epoch, 8); append(frame, 0, 1);
            const auto host = checkpoint_->leader;
            if (!stream_closed(host)) {
                auto sent = transport_->send(host, frame);
                if (!sent && !send_lost(host) && !(mesh_ && mesh_->owns_closed_link(host))) return sent;
            }
        }
        return core::Result<void>::success();
    }
    if (broadcast) {
        Bytes frame{checkpoint_release_kind}; append(frame, epoch, 8); append(frame, 0, 1);
        if (auto sent = broadcast_checkpoint(frame); !sent) return sent;
        refused_checkpoint_ = epoch;
    }
    report_checkpoint(*checkpoint_, false, message, 0);
    completed_checkpoint_ = epoch; checkpoint_.reset(); static_cast<void>(take_early_checkpoint(epoch));
    if (checkpoint_callbacks_->refused)
        checkpoint_callbacks_->refused(diagnostic(busy ? session_errors::capture_busy : session_errors::admission, "Save failed: " + message));
    return core::Result<void>::success();
}
core::Result<void> LockstepSession::begin_checkpoint() {
    if (!checkpoint_callbacks_ || !checkpoint_callbacks_->capture || !checkpoint_callbacks_->commit
        || seats_.empty())
        return refused<void>(session_errors::options, "save barrier callbacks are incomplete");
    const auto epoch = adapter_->completed_tick();
    if (!epoch) return refused<void>(session_errors::admission, "save barrier requires a completed trigger tick");
    const auto drain = std::max({epoch, next_seal_, pending_.empty() ? epoch : pending_.rbegin()->first + 1});
    CheckpointBarrier barrier;
    barrier.epoch = epoch; barrier.since_ms = last_now_.value_or(0); barrier.drains.resize(seats_.size());
    barrier.voters.resize(seats_.size());
    barrier.marks.begin = std::chrono::steady_clock::now();
    barrier.drain_at.resize(seats_.size()); barrier.proof_at.resize(seats_.size()); barrier.frames_in.resize(seats_.size());
    ++checkpoint_attempts_;
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer) {
        barrier.voters[peer] = timing_voter(peer);
        if (!barrier.voters[peer]) barrier.drains[peer] = epoch;
    }
    // The leader is the lowest peer whose departure has not executed by the trigger tick: the executed departures are
    // ordered by the sealed input, so every peer derives the same leader (unlike the local agreement/mesh flags that
    // timing_voter also reads). A peer that locally already treats that leader as gone refuses and the save retries.
    barrier.leader = self_;
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer)
        if (!departed_[peer]) { barrier.leader = peer; break; }
    if (const auto other = pair().other; other && holds_pair()) barrier.pair_edge = std::pair{*other, transport_->edge_identity(*other)};
    barrier.drains[self_] = drain; checkpoint_ = std::move(barrier);
    if (agreement_ || held_ || resync_ || timing_ || (mesh_ && mesh_->running()) || !checkpoint_->voters[checkpoint_->leader]) {
        // The host may already have refused this epoch (it reaches the trigger tick first, and its timing
        // transition spans ours): that refusal sits in the early queue and settles the barrier here. Without
        // it a non-host peer would wait for a refusal that was sent before the barrier existed.
        for (const auto& message : take_early_checkpoint(epoch)) {
            if (auto accepted = receive_checkpoint(message); !accepted) return accepted;
            if (!checkpoint_) return core::Result<void>::success();
        }
        return abort_checkpoint("a roster or timing transition overlaps capture", true, true);
    }
    Bytes frame{checkpoint_drain_kind}; append(frame, epoch, 8); append(frame, drain, 8);
    if (auto sent = broadcast_checkpoint(frame); !sent) return sent;
    for (const auto& message : take_early_checkpoint(epoch)) {
        if (auto accepted = receive_checkpoint(message); !accepted) return accepted;
    }
    return core::Result<void>::success();
}
core::Result<void> LockstepSession::receive_checkpoint(const Received& received) {
    if (rejected_[received.from]) return core::Result<void>::success();
    if (!checkpoint_callbacks_)
        return reject_frame(received.from, session_errors::malformed, "save control without an agreed save service");
    if (!(checkpoint_ ? checkpoint_->voters[received.from] : timing_voter(received.from)))
        return core::Result<void>::success();
    const auto kind = received.frame.front();
    const std::size_t expected_size = kind == checkpoint_proof_kind ? 105U : (kind == checkpoint_release_kind ? 10U : 17U);
    if (received.frame.size() != expected_size)
        return reject_frame(received.from, session_errors::malformed, "invalid save control size");
    auto body = std::span<const std::uint8_t>(received.frame).subspan(1);
    std::uint64_t epoch{};
    if (!read(body, epoch, 8) || !epoch)
        return reject_frame(received.from, session_errors::malformed, "truncated save epoch");
    if (epoch <= completed_checkpoint_) {
        // A held pair: the guest reached the save after its connection was replaced, and the refusal went down with the old one. It has
        // no timeout of its own for this, so it is told again.
        if (holds_pair() && keeps_campaign() && epoch == refused_checkpoint_
            && (kind == checkpoint_drain_kind || (kind == checkpoint_release_kind && body.front() == 0))) {
            Bytes refusal{checkpoint_release_kind}; append(refusal, epoch, 8); append(refusal, 0, 1);
            static_cast<void>(transport_->send(received.from, refusal));
        }
        return core::Result<void>::success();
    }
    if (!checkpoint_) {
        // Another peer can finish the trigger tick before this peer. Controls
        // cannot activate a barrier: only the sealed SaveRequest can do that.
        // The bounded queue is consumed on begin; controls of later barriers wait in it for their own begin.
        if (epoch <= adapter_->completed_tick() || epoch > adapter_->completed_tick() + input_horizon())
            return reject_frame(received.from, session_errors::malformed, "save control outside the pending sealed horizon");
        // Controls of barriers this peer has already passed can never begin; they must not count against the bound.
        std::erase_if(early_checkpoint_, [&](const Received& queued) {
            return checkpoint_control_epoch(queued) <= adapter_->completed_tick();
        });
        // An identical control from the same sender is a repeat, not a new barrier's: ignore it.
        if (std::any_of(early_checkpoint_.begin(), early_checkpoint_.end(), [&](const Received& queued) {
                return queued.from == received.from && queued.frame == received.frame; }))
            return core::Result<void>::success();
        // Nothing is ever evicted: a control that goes missing from this queue strands the peer in a barrier the host decided
        // (it has no timeout of its own), so the queue is sized from the protocol and anything beyond that is refused loudly.
        // A sender's queued controls name distinct epochs inside the sealed horizon (the prune above and the horizon check
        // keep them there), and one barrier carries at most a drain, a cutoff, a proof and a release per sender, so an
        // honest sender never holds more than input_horizon() x 4 here.
        const std::size_t sender_bound = 4 * static_cast<std::size_t>(input_horizon());
        const auto queued_from_sender = static_cast<std::size_t>(std::count_if(early_checkpoint_.begin(), early_checkpoint_.end(),
            [&](const Received& queued) { return queued.from == received.from; }));
        if (queued_from_sender >= sender_bound)
            return reject_frame(received.from, session_errors::malformed, "save controls from one sender exceed the sealed horizon");
        early_checkpoint_.push_back(received);
        return core::Result<void>::success();
    }
    auto& barrier = *checkpoint_;
    if (epoch != barrier.epoch) return reject_frame(received.from, session_errors::malformed, "overlapping save epochs");
    const auto arrived = std::chrono::steady_clock::now();
    if (received.from < barrier.frames_in.size()) ++barrier.frames_in[received.from];
    if (kind == checkpoint_drain_kind) {
        if (received.from < barrier.drain_at.size() && !barrier.drain_at[received.from]) barrier.drain_at[received.from] = arrived;
        std::uint64_t drain{};
        if (!read(body, drain, 8) || !body.empty() || drain < epoch
            || drain > options_.final_tick_count || drain > epoch + input_horizon())
            return reject_frame(received.from, session_errors::malformed, "invalid save drain frontier");
        auto& previous = barrier.drains[received.from];
        if (previous && *previous != drain) return reject_frame(received.from, session_errors::conflicting_duplicate, "save drain frontier changed");
        previous = drain;
    } else if (kind == checkpoint_cutoff_kind) {
        std::uint64_t cutoff{};
        if (received.from != checkpoint_->leader || !read(body, cutoff, 8) || !body.empty()
            || cutoff < *barrier.drains[self_] || cutoff > epoch + input_horizon()
            || cutoff > options_.final_tick_count || (barrier.cutoff && *barrier.cutoff != cutoff))
            return reject_frame(received.from, session_errors::malformed, "invalid host save cutoff");
        barrier.cutoff = cutoff;
        if (!barrier.marks.has_cutoff) { barrier.marks.cutoff = arrived; barrier.marks.has_cutoff = true; }
    } else if (kind == checkpoint_proof_kind) {
        if (received.from < barrier.proof_at.size() && !barrier.proof_at[received.from]) barrier.proof_at[received.from] = arrived;
        if (body.size() != 96) return reject_frame(received.from, session_errors::malformed, "invalid save proof size");
        CheckpointProof proof{};
        for (auto& digest : proof) { std::copy_n(body.begin(), digest.size(), digest.begin()); body = body.subspan(digest.size()); }
        const auto [at, inserted] = barrier.proofs.emplace(received.from, proof);
        if (!inserted && at->second != proof) return reject_frame(received.from, session_errors::conflicting_duplicate, "save proof changed");
    } else if (kind == checkpoint_release_kind) {
        std::uint64_t success{};
        if (!read(body, success, 1) || success > 1 || !body.empty()
            || (success && received.from != checkpoint_->leader))
            return reject_frame(received.from, session_errors::malformed, "invalid save release");
        if (!success) {
            if (received.from == checkpoint_->leader)
                return abort_checkpoint("the host refused capture agreement", false, true);
            if (self_ != checkpoint_->leader)
                return reject_frame(received.from, session_errors::malformed, "save refusal request is not addressed to the host");
            return abort_checkpoint("a peer could not capture or agree", true, true);
        }
        barrier.release = true;
        if (!barrier.marks.has_release) { barrier.marks.release = arrived; barrier.marks.has_release = true; }
    }
    return core::Result<void>::success();
}
core::Result<bool> LockstepSession::service_checkpoint() {
    const auto refuse_save = [&](std::string message, bool busy = false) -> core::Result<bool> {
        auto aborted = abort_checkpoint(std::move(message), true, busy);
        if (!aborted) return core::Result<bool>::failure(aborted.error());
        return core::Result<bool>::success(checkpoint_.has_value());
    };
    auto& barrier = *checkpoint_;
    const auto finish = [&]() -> core::Result<bool> {
        if (self_ == barrier.leader && !barrier.release) {
            Bytes frame{checkpoint_release_kind}; append(frame, barrier.epoch, 8); append(frame, 1, 1);
            if (auto sent = broadcast_checkpoint(frame); !sent) return core::Result<bool>::failure(sent.error());
            barrier.release = true;
            barrier.marks.release = std::chrono::steady_clock::now(); barrier.marks.has_release = true;
        }
        if (!barrier.release) return core::Result<bool>::success(true);
        const auto commit_from = std::chrono::steady_clock::now();
        auto committed = checkpoint_callbacks_->commit();
        if (!committed) return core::Result<bool>::failure(committed.error());
        report_checkpoint(barrier, true, {}, micros_between(commit_from, std::chrono::steady_clock::now()));
        checkpoint_attempts_ = 0;
        completed_checkpoint_ = barrier.epoch; checkpoint_.reset();
        return core::Result<bool>::success(false);
    };
    // Only a host release resolves the barrier. An unresolvable hold ends the
    // session via its normal connection-loss route, without a history decision.
    const auto host = barrier.leader;
    if (self_ != host && !barrier.release
        && (!timing_voter(host) || transport_->link(host) == LinkState::closed || lost_peer_ == host))
        return core::Result<bool>::failure(connection_loss(host, "save barrier unresolved: host connection lost"));
    if (!barrier.proofs_matched && barrier.captured
        && barrier.proofs.size() == static_cast<std::size_t>(std::count(barrier.voters.begin(), barrier.voters.end(), true))) {
        barrier.proofs_matched = std::all_of(barrier.proofs.begin(), barrier.proofs.end(), [&](const auto& row) {
            return row.second == barrier.proofs.at(self_);
        });
    }
    if (barrier.proofs_matched && !barrier.decision_since_ms) barrier.decision_since_ms = last_now_.value_or(0);
    if (barrier.proofs_matched && !barrier.marks.has_proofs) { barrier.marks.proofs = std::chrono::steady_clock::now(); barrier.marks.has_proofs = true; }
    if (barrier.proofs_matched && barrier.release) return finish();
    // #8954: a capture takes as long as the save is big. Both waits below start again when the barrier gets a step further here
    // (the cutoff is known, this peer's own capture is done), and a busy notice from a peer inside its capture (or a long
    // step) extends them, bounded by busy_wait_cap_ms. A silent peer still runs into the plain limit.
    const auto now = last_now_.value_or(0);
    if (barrier.cutoff && !barrier.cutoff_since_ms) barrier.cutoff_since_ms = now;
    if (barrier.captured && !barrier.captured_since_ms) barrier.captured_since_ms = now;
    const auto from = std::max({barrier.since_ms, barrier.cutoff_since_ms.value_or(0), barrier.captured_since_ms.value_or(0),
        barrier.decision_since_ms.value_or(0)});
    std::vector<PeerIndex> missing; // whose drain, and after the cutoff whose proof, has not arrived (everybody gets both)
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer)
        if (peer != self_ && barrier.voters[peer] && (barrier.cutoff ? !barrier.proofs.contains(peer) : !barrier.drains[peer]))
            missing.push_back(peer);
    const auto answers = barrier.proofs.size() + static_cast<std::size_t>(std::count_if(barrier.drains.begin(), barrier.drains.end(),
        [](const auto& drain) { return drain.has_value(); }));
    if (answers != barrier.answers) { barrier.answers = answers; barrier.answered_ms = now; }
    // Two minutes permits delayed release beyond ordinary completeness timeout.
    // Wall-clock expiry terminates participation, never aborts or commits history.
    constexpr std::uint64_t decision_timeout_ms = 120'000;
    if (self_ != host) {
        // The leader decides before anybody else gives up on it. It starts its own wait when its capture ends, which its last
        // notice tells, and then waits for a busy voter for at most the cap: the same notices count here, from the same moment.
        // So does the last answer itself: from then on nobody is missing, and the leader's next word is still under way.
        // And so does each tick this peer still runs up to the cutoff: the leader hears it work and waits. Not in the leader's own
        // wait: that one must refuse the save before a missing input batch ends the match.
        if (adapter_->completed_tick() != barrier.own_tick) { barrier.own_tick = adapter_->completed_tick(); barrier.own_tick_ms = now; }
        const auto own_from = std::max(from, barrier.own_tick_ms);
        const auto cap = options_.busy_wait_cap_ms;
        const auto leader_from = std::min(std::max(own_from, busy_heard_[host]), own_from + cap);
        auto heard = barrier.answered_ms;
        for (const auto peer : missing) heard = std::max(heard, busy_heard_[peer]);
        const auto progress = std::max(leader_from, std::min(heard, leader_from + cap));
        if (now - progress >= decision_timeout_ms)
            return core::Result<bool>::failure(connection_loss(host, "save barrier unresolved: host connection lost"));
    }
    if (barrier.proofs_matched) return finish();
    if (barrier.refusal_requested) return core::Result<bool>::success(true);
    // With every answer in, the next step is the leader's own: a last answer that took long to come is no reason to refuse.
    if (self_ == barrier.leader && !missing.empty() && now - wait_start(from, missing) >= options_.completeness_timeout_ms)
        return refuse_save("capture agreement timed out");
    if (agreement_ || held_ || resync_ || timing_ || (mesh_ && mesh_->running()))
        return refuse_save("a roster or timing transition interrupted capture", true);
    for (PeerIndex peer = 0; peer < seats_.size(); ++peer) {
        if (barrier.voters[peer] != timing_voter(peer)) return refuse_save("the save voter roster changed", true);
        if (peer != self_ && barrier.voters[peer] && (stream_closed(peer) || (barrier.pair_edge && barrier.pair_edge->first == peer
                && (transport_->link(peer) != LinkState::open || transport_->edge_identity(peer) != barrier.pair_edge->second))))
            return refuse_save("a required peer stream closed");
    }
    if (self_ == barrier.leader && !barrier.cutoff
        && std::all_of(barrier.drains.begin(), barrier.drains.end(), [](const auto& value) { return value.has_value(); })) {
        std::uint64_t cutoff = barrier.epoch;
        for (const auto& drain : barrier.drains) cutoff = std::max(cutoff, *drain);
        barrier.cutoff = cutoff;
        barrier.marks.cutoff = std::chrono::steady_clock::now(); barrier.marks.has_cutoff = true;
        Bytes frame{checkpoint_cutoff_kind}; append(frame, barrier.epoch, 8); append(frame, cutoff, 8);
        if (auto sent = broadcast_checkpoint(frame); !sent) return core::Result<bool>::failure(sent.error());
        // A send only queues; the next pump puts it on the wire. Capturing in this pump would keep the cutoff here for the whole
        // capture, and the others would start theirs only after it (#8954).
        if (adapter_->completed_tick() >= cutoff) return core::Result<bool>::success(true);
    }
    const auto limit = barrier.cutoff.value_or(*barrier.drains[self_]);
    // #11426: a player's return holds everybody at the fence, and its last log waits for this save, so a cutoff after the fence would
    // leave the two waiting for each other. Only the leader decides, and the answer does not depend on when it heard of the fence:
    // nobody passes the fence, so such a save cannot have been captured by anybody. A cutoff up to the fence goes first.
    if (self_ == barrier.leader && galactic_recovery_fence_)
        if (const auto fence = galactic_recovery_fence_(); fence && limit > *fence)
            return refuse_save("a player's return holds the match before the save tick", true);
    if (adapter_->completed_tick() < limit) return core::Result<bool>::success(false);
    if (!barrier.cutoff) return core::Result<bool>::success(true);
    if (adapter_->completed_tick() != limit || !pending_.empty()) return refuse_save("accepted input remains beyond the save barrier");
    if (!barrier.marks.has_limit) { barrier.marks.limit = std::chrono::steady_clock::now(); barrier.marks.has_limit = true; }
    if (!barrier.captured) {
        std::map<sim::SeatId, std::uint64_t> sequences;
        for (PeerIndex peer = 0; peer < seats_.size(); ++peer)
            if (barrier.voters[peer] && command_cursors_[peer]) sequences.emplace(seats_[peer].seat, *command_cursors_[peer]);
        barrier.marks.capture_start = std::chrono::steady_clock::now();
        // The capture touches no transport, so the notifier may hold it meanwhile: the others hear that this peer is at work.
        auto captured = [&] {
            const auto notices = busy_span(adapter_->completed_tick());
            return checkpoint_callbacks_->capture(sequences);
        }();
        if (!captured) return refuse_save(captured.error().message);
        barrier.marks.capture_end = std::chrono::steady_clock::now();
        barrier.proofs.emplace(self_, captured.value()); barrier.captured = true;
        barrier.proof_at[self_] = barrier.marks.capture_end;
        Bytes frame{checkpoint_proof_kind}; append(frame, barrier.epoch, 8);
        for (const auto& digest : captured.value()) frame.insert(frame.end(), digest.begin(), digest.end());
        if (auto sent = broadcast_checkpoint(frame); !sent) return core::Result<bool>::failure(sent.error());
        // This pump's clock is from before the capture. Going on to the next tick now would start the wait for its input there,
        // and a capture of 30 s or more would end the match at the next pump. That pump decides, with a fresh clock (#8954).
        return core::Result<bool>::success(true);
    }
    if (barrier.proofs.size() != static_cast<std::size_t>(std::count(barrier.voters.begin(), barrier.voters.end(), true)))
        return core::Result<bool>::success(true);
    for (const auto& [peer, proof] : barrier.proofs) {
        (void)peer;
        if (proof != barrier.proofs.at(self_)) return refuse_save("canonical capture, state or frontier digests differ");
    }
    barrier.proofs_matched = true;
    barrier.decision_since_ms = last_now_.value_or(0);
    barrier.marks.proofs = std::chrono::steady_clock::now(); barrier.marks.has_proofs = true;
    return finish();
}

} // namespace eawr::net
