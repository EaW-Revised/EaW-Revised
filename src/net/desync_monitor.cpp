#include "eawr/net/desync_monitor.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/net/transport.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace eawr::net {
namespace {
constexpr std::size_t hash_size = 64;
constexpr std::uint64_t max_window = 4096;
// A peer can repeat evidence without its rows for a whole match. The bundle lists this many per peer and counts the rest.
constexpr std::uint64_t max_stale_evidence_notes = 8;

core::Diagnostic diagnostic(std::string message) {
    core::Diagnostic result;
    result.code = "EAWR-NET-0401";
    result.severity = core::Severity::error;
    result.message = std::move(message);
    return result;
}
// A bad envelope belongs to its sender. Leave the local hash gate intact
// while lockstep resolves that link, including any genuine freeze in progress.
core::Result<void> invalid_frame(std::string message) {
    return core::Result<void>::failure(diagnostic(std::move(message)));
}
bool valid_hash(std::string_view hash) {
    return hash.size() == hash_size && std::all_of(hash.begin(), hash.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
void append_u64(std::vector<std::uint8_t>& bytes, std::uint64_t value) {
    for (unsigned shift = 0; shift < 64; shift += 8)
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}
void append_u32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}
void append_hash(std::vector<std::uint8_t>& bytes, const std::string& value) {
    bytes.insert(bytes.end(), value.begin(), value.end());
}
struct Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t offset{};
    bool u64(std::uint64_t& value) {
        if (bytes.size() - offset < 8) return false;
        value = 0;
        for (unsigned shift = 0; shift < 64; shift += 8)
            value |= static_cast<std::uint64_t>(bytes[offset++]) << shift;
        return true;
    }
    bool u32(std::uint32_t& value) {
        if (bytes.size() - offset < 4) return false;
        value = 0;
        for (unsigned shift = 0; shift < 32; shift += 8)
            value |= static_cast<std::uint32_t>(bytes[offset++]) << shift;
        return true;
    }
    bool hash(std::string& value) {
        if (bytes.size() - offset < hash_size) return false;
        value.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
            bytes.begin() + static_cast<std::ptrdiff_t>(offset + hash_size));
        offset += hash_size;
        return valid_hash(value);
    }
};
} // namespace

DesyncMonitor::DesyncMonitor(MessageTransport& transport, DesyncOptions options)
    : transport_(transport), options_(std::move(options)) {
    comparison_input_delay_ = options_.input_delay;
    valid_ = options_.exchange_every > 0 && options_.exchange_every <= max_window
        && options_.input_delay <= max_window
        && (!options_.deferred_compare || options_.input_delay < options_.exchange_every)
        && (!options_.final_tick || *options_.final_tick >= options_.initial_tick)
        && options_.keep_exchange_points > 0 && options_.keep_exchange_points <= 64
        && options_.max_retained_bytes > 0 && options_.max_retained_bytes <= 256 * 1024 * 1024
        && transport_.peer_count() >= 2 && transport_.peer_count() <= max_match_seats
        && transport_.self() < transport_.peer_count();
    next_first_ = options_.initial_tick;
    const auto limit = options_.max_retained_bytes;
    if (options_.match_setup.size() > limit || options_.match_identity.size() > limit
        || options_.build_identity.size() > limit) valid_ = false;
    else if (options_.match_setup.size() + options_.match_identity.size() + options_.build_identity.size() > limit)
        valid_ = false;
    retained_bytes_ = options_.match_setup.size() + options_.match_identity.size() + options_.build_identity.size();
    if (valid_) {
        active_peers_.assign(transport_.peer_count(), true);
        departure_ticks_.resize(transport_.peer_count());
    }
}

bool DesyncMonitor::needs_encoding(std::uint64_t tick, bool match_end) const noexcept {
    return valid_ && (tick == options_.initial_tick || tick % options_.exchange_every == 0 || match_end);
}

core::Result<void> DesyncMonitor::fail(std::string message) {
    failed_ = true;
    frozen_ = true;
    return core::Result<void>::failure(diagnostic(std::move(message)));
}

void DesyncMonitor::keep_encoding(std::uint64_t tick, std::vector<std::uint8_t> bytes) {
    if (bytes.empty()) return;
    if (!checkpoints_.empty() && checkpoints_.back().tick == tick) return;
    std::size_t existing_encoding_bytes = 0;
    for (const auto& checkpoint : checkpoints_) existing_encoding_bytes += checkpoint.bytes.size();
    // If this encoding cannot fit even after evicting all others, preserve the
    // last usable point instead of discarding it for an unavailable new point.
    if (bytes.size() > options_.max_retained_bytes - (retained_bytes_ - existing_encoding_bytes)) return;
    while (!checkpoints_.empty() && (checkpoints_.size() >= options_.keep_exchange_points
        || bytes.size() > options_.max_retained_bytes - retained_bytes_)) {
        retained_bytes_ -= checkpoints_.front().bytes.size();
        checkpoints_.pop_front();
    }
    if (bytes.size() > options_.max_retained_bytes - retained_bytes_) return;
    // The budget counts sizes: a buffer that carries much spare capacity is copied to its size rather than kept.
    if (bytes.capacity() - bytes.size() > bytes.size() / 8) bytes = std::vector<std::uint8_t>(bytes.begin(), bytes.end());
    retained_bytes_ += bytes.size();
    checkpoints_.push_back({tick, std::move(bytes)});
}

core::Result<void> DesyncMonitor::record(std::uint64_t tick, std::string_view hash,
    std::span<const std::uint8_t> encoding, std::span<const std::uint8_t> input, bool end) {
    return record_owned(tick, hash, {encoding.begin(), encoding.end()}, input, end);
}

core::Result<void> DesyncMonitor::record_owned(std::uint64_t tick, std::string_view hash,
    std::vector<std::uint8_t> encoding, std::span<const std::uint8_t> input, bool end) {
    if (!valid_) return fail("invalid desync options or peer roster");
    // LAN-6 notifies a local sealed quit before recording its completed frame.
    // This peer has left hash agreement; that final hook call is a harmless tail.
    if (!active_peers_[transport_.self()]) return core::Result<void>::success();
    if (failed_ || frozen_ || ended_ || waiting()) return fail("cannot record while the monitor gates advancement");
    if ((!started_ && tick != options_.initial_tick) || (started_ && (completed_ == std::numeric_limits<std::uint64_t>::max()
        || tick != completed_ + 1))) return fail("completed ticks must start at the agreed boundary and be contiguous");
    if (!valid_hash(hash)) return fail("state hash must be a canonical SHA-256 hex digest");
    // Input payloads are bounded as well as checkpoint encodings. Refuse a window
    // that exceeds the configured diagnostic budget rather than grow without bound.
    while (!checkpoints_.empty() && input.size() > options_.max_retained_bytes - retained_bytes_) {
        retained_bytes_ -= checkpoints_.front().bytes.size();
        checkpoints_.pop_front();
    }
    if (input.size() > options_.max_retained_bytes - retained_bytes_) return fail("canonical input window exceeds diagnostic budget");
    started_ = true;
    completed_ = tick;
    if (freeze_at_ && completed_ >= *freeze_at_) frozen_ = true;
    rows_.push_back({tick, std::string(hash), core::sha256_hex(input)});
    inputs_[tick] = {input.begin(), input.end()};
    retained_bytes_ += input.size();
    if (needs_encoding(tick, end)) return exchange(end, std::move(encoding));
    // Hold here at a contradicted end, but answer it later: the caller may still end the match at this very tick.
    return compare_ends(false);
}

core::Result<void> DesyncMonitor::finish(std::span<const std::uint8_t> encoding, std::string_view full_state_hash) {
    if (valid_ && !active_peers_[transport_.self()]) return core::Result<void>::success();
    // A mismatch still being compared in an older window may have frozen this tick. The end waits for that comparison.
    if (!valid_ || !started_ || (frozen_ && !inflight_) || failed_) return fail("cannot finish an inactive or failed monitor");
    if (ended_) return core::Result<void>::success();
    if (waiting_ && !pending_end_) return fail("finish must wait for the pending exchange to agree");
    if (inflight_ && rows_.empty()) {
        // An exact exchange boundary has no partial end window, but its
        // outstanding agreement still belongs to the synchronous finish.
        pending_end_ = true; waiting_ = true; ended_ = true;
        return evaluate_inflight();
    }
    // An exact exchange boundary has already been compared; there is no new row.
    if (rows_.empty()) { ended_ = true; return core::Result<void>::success(); }
    if (!full_state_hash.empty()) {
        if (!valid_hash(full_state_hash)) return fail("state hash must be a canonical SHA-256 hex digest");
        if (rows_.back().tick == completed_) rows_.back().state = std::string(full_state_hash);
    }
    return exchange(true, {encoding.begin(), encoding.end()});
}

bool DesyncMonitor::ready_for_resync() const {
    if (inflight_) return valid_ && !failed_ && frozen_ && report_ && !report_->diagnostic_only
        && inflight_->summaries.size() >= active_remote_count() && waiting_for_peers().empty();
    return valid_ && !failed_ && frozen_ && report_ && !report_->diagnostic_only
        && local_summary_ && summaries_.size() >= active_remote_count()
        && waiting_for_peers().empty();
}

core::Result<void> DesyncMonitor::on_resync(std::uint64_t tick, std::string_view hash) {
    if (!ready_for_resync() || tick != completed_ || !valid_hash(hash))
        return fail("resync requires a diagnosed completed barrier");
    const bool end = ended_;
    recovered_report_ = std::move(report_);
    report_.reset(); frozen_ = false; ended_ = false;
    auto reset = on_reconnect(tick, hash, {});
    ended_ = end;
    return reset;
}

std::optional<PeerIndex> DesyncMonitor::checkpoint_recovery_source() const {
    if (!ready_for_resync()) return {};
    const auto count = static_cast<std::size_t>(std::count(active_peers_.begin(), active_peers_.end(), true));
    if (count < 3) return {};
    const auto choose = [&](const Summary& local, const auto& summaries) -> std::optional<PeerIndex> {
        std::map<std::string, std::vector<PeerIndex>> votes;
        votes[local.hash].push_back(transport_.self());
        std::size_t seen = 1;
        for (const auto& [peer, summary] : summaries) {
            if (peer >= active_peers_.size() || !active_peers_[peer]) continue;
            if (summary.first != local.first || summary.last != local.last) return {};
            votes[summary.hash].push_back(peer); ++seen;
        }
        if (seen != count) return {};
        for (const auto& [hash, peers] : votes)
            if (peers.size() > count / 2 && hash != local.hash) return *std::min_element(peers.begin(), peers.end());
        return {};
    };
    if (previous_frozen_ && previous_) return choose(previous_->local, previous_->summaries);
    if (inflight_) return choose(inflight_->local, inflight_->summaries);
    return local_summary_ ? choose(*local_summary_, summaries_) : std::nullopt;
}

core::Result<void> DesyncMonitor::on_reconnect(std::uint64_t tick, std::string_view hash,
    std::span<const PeerIndex> inactive) {
    if (!valid_ || failed_ || frozen_ || report_ || ended_ || !valid_hash(hash)
        || (started_ && tick < completed_) || !active_peers_[transport_.self()])
        return fail("cannot reset a failed/frozen monitor at reconnect");
    for (const auto peer : inactive) {
        if (peer >= active_peers_.size() || peer == transport_.self()) return fail("invalid recovered monitor roster");
        active_peers_[peer] = false;
        departure_ticks_[peer] = tick;
    }
    // The independent all-peer proof is the new hash frontier. Existing departure
    // membership is preserved; no suspected divergent state is cleared here.
    completed_ = tick;
    started_ = true;
    setup_agreed_ = true;
    waiting_ = false;
    rows_sent_ = false;
    rows_.clear(); inputs_.clear(); checkpoints_.clear(); retained_bytes_ = 0;
    summaries_.clear(); remote_rows_.clear(); future_summaries_.clear(); future_rows_.clear();
    early_ends_.clear(); early_end_rows_.clear(); answered_ends_.clear(); false_ends_.clear(); lost_voters_.clear();
    pending_end_summary_.reset(); disputing_ = ends_frozen_ = false;
    local_summary_.reset(); previous_.reset(); retired_summaries_.clear(); previous_frozen_ = false;
    inflight_.reset(); freeze_at_.reset(); deadline_ = 0; pending_end_ = false;
    next_first_ = tick + 1;
    reconnect_floor_ = tick;
    return core::Result<void>::success();
}

std::size_t DesyncMonitor::active_peers() const noexcept {
    return static_cast<std::size_t>(std::count(active_peers_.begin(), active_peers_.end(), true));
}

std::size_t DesyncMonitor::active_remote_count() const noexcept {
    std::size_t count = 0;
    for (PeerIndex peer = 0; peer < active_peers_.size(); ++peer) count += peer != transport_.self() && voter(peer) ? 1U : 0U;
    return count;
}

std::uint64_t DesyncMonitor::hold_tick_without(PeerIndex peer) const noexcept {
    if (!started_) return options_.initial_tick;
    if (inflight_ && !inflight_->summaries.contains(peer)) return deadline_;
    const bool open = waiting_ && !inflight_;
    if (open && !summaries_.contains(peer)) return completed_;
    // The peer has voted in every comparison open here, and perhaps already in the next one (a peer that is ahead of this one).
    const bool ahead = open ? future_summaries_.contains(peer) : summaries_.contains(peer);
    const auto every = options_.exchange_every;
    const auto next = ((inflight_ ? inflight_->local.last : completed_) / every + (ahead ? 2U : 1U)) * every;
    // As in exchange(): a deferred comparison lets the match run on by the input delay in force.
    return options_.deferred_compare && comparison_input_delay_ < every ? next + comparison_input_delay_ : next;
}

std::vector<PeerIndex> DesyncMonitor::false_match_ends() const {
    std::vector<PeerIndex> peers;
    if (!valid_ || failed_ || frozen_) return peers;
    std::copy_if(false_ends_.begin(), false_ends_.end(), std::back_inserter(peers), [&](PeerIndex peer) { return active_peers_[peer]; });
    return peers;
}

std::uint64_t DesyncMonitor::peers_ahead() const {
    std::uint64_t ahead = 0;
    for (const auto* votes : {&early_ends_, &summaries_, &future_summaries_})
        for (const auto& [peer, vote] : *votes) if (counted(peer)) ahead = std::max(ahead, vote.last);
    return ahead;
}

const std::vector<DesyncMonitor::Row>* DesyncMonitor::rows_of(std::uint64_t first) const {
    if (inflight_ && inflight_->local.first == first) return &inflight_->rows;
    return !rows_.empty() && rows_.front().tick == first ? &rows_ : nullptr;
}

const DesyncMonitor::Summary* DesyncMonitor::sealed(std::uint64_t first) const {
    if (inflight_ && inflight_->local.first == first) return &inflight_->local;
    if (local_summary_ && local_summary_->first == first) return &*local_summary_;
    return pending_end_summary_ && pending_end_summary_->first == first ? &*pending_end_summary_ : nullptr;
}

bool DesyncMonitor::contradicts(const Summary& end) const {
    if (!rows_of(end.first)) return false;
    const auto* own = sealed(end.first);
    return own ? own->last != end.last || own->end != end.end : end.last < completed_;
}

void DesyncMonitor::distrust(PeerIndex peer) {
    false_ends_.insert(peer);
    early_ends_.erase(peer); early_end_rows_.erase(peer); answered_ends_.erase(peer);
}

core::Result<void> DesyncMonitor::settle_match_ends(std::span<const PeerIndex> lost) {
    if (!valid_ || failed_ || !active_peers_[transport_.self()]) return core::Result<void>::success();
    std::set<PeerIndex> voters(lost.begin(), lost.end());
    const auto refuted = false_ends_.size();
    const bool changed = voters != lost_voters_;
    lost_voters_ = std::move(voters);
    if (auto compared = compare_ends(true); !compared) return compared;
    return changed || false_ends_.size() != refuted ? evaluate() : core::Result<void>::success();
}

// `answer` allows sending. Every call derives the hold and the freeze anew, so a departure or a refuted peer ends both.
core::Result<void> DesyncMonitor::compare_ends(bool answer) {
    disputing_ = ends_frozen_ = false;
    std::vector<PeerIndex> refuted;
    for (const auto& [peer, end] : early_ends_) {
        if (!counted(peer) || !contradicts(end)) continue;
        const auto& rows = *rows_of(end.first);
        const auto* own = sealed(end.first);
        // An ordinary exchange tick never ends a match, so this end cannot be somebody's real one.
        if (own && own->last == end.last) { refuted.push_back(peer); continue; }
        if (answer && !answered_ends_.contains(peer)) {
            answered_ends_.insert(peer);
            // While our window is open these rows come without a vote: they show how far we played, and we play no further
            // until the peer's rows are here.
            if (!(inflight_ && &rows == &inflight_->rows ? inflight_->rows_sent : rows_sent_))
                if (auto sent = send_rows(peer, rows); !sent) return sent;
        }
        const auto theirs = early_end_rows_.find(peer);
        if (theirs == early_end_rows_.end()) { disputing_ = true; continue; }
        const auto common = std::min(rows.size(), theirs->second.size());
        const bool same = std::equal(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(common), theirs->second.begin(),
            [](const Row& a, const Row& b) { return a.state == b.state && a.input == b.input; });
        // Equal ticks cannot end one match and not the other.
        if (same) { refuted.push_back(peer); continue; }
        if (!answer) { disputing_ = true; continue; }
        ends_frozen_ = true;
        const std::map<std::uint32_t, std::vector<Row>> pair{*theirs};
        diagnose(rows, pair, true, false);
        if (options_.share_evidence) send_evidence(rows, pair, peer);
    }
    for (const auto peer : refuted) distrust(peer);
    if (ends_frozen_) frozen_ = true;
    return core::Result<void>::success();
}

std::vector<PeerIndex> DesyncMonitor::waiting_for_peers() const {
    std::vector<PeerIndex> peers;
    if (!valid_ || (!waiting_ && !inflight_ && !disputing_) || failed_) return peers;
    if (disputing_) for (PeerIndex peer = 0; peer < active_peers_.size(); ++peer)
        if (voter(peer) && unproven_match_end(peer)) peers.push_back(peer);
    if (!waiting_ && !inflight_) return peers;
    // Session liveness and wait accounting consult this even after a successful
    // step. An unchecked window is not a hash wait until its deadline (or end).
    if (inflight_ && !waiting_ && completed_ < deadline_) return peers;
    const auto& summaries = inflight_ ? inflight_->summaries : summaries_;
    const auto& remote = inflight_ ? inflight_->remote : remote_rows_;
    const bool details = inflight_ ? inflight_->rows_sent : rows_sent_;
    for (PeerIndex peer = 0; peer < active_peers_.size(); ++peer) {
        if (peer == transport_.self() || !voter(peer)) continue;
        // Its match ends at another tick than ours: the comparison of the two ends takes the place of this vote.
        if (const auto end = early_ends_.find(peer); end != early_ends_.end() && contradicts(end->second)) continue;
        const auto vote = summaries.find(peer);
        // While two match ends are compared, a peer that agrees with us can be past sending its rows.
        const bool rows_due = details && !remote.contains(peer)
            && !(ends_frozen_ && vote != summaries.end() && vote->second.hash == (inflight_ ? inflight_->local.hash : local_summary_->hash));
        if (vote == summaries.end() || rows_due) peers.push_back(peer);
    }
    return peers;
}

core::Result<void> DesyncMonitor::on_input_delay(std::uint64_t delay, std::uint64_t retained_delay) {
    // A failed monitor already holds its first failure; the session re-reports every agreed delay, so a second
    // failure here would mask the real cause.
    if (failed_) return core::Result<void>::success();
    if (!valid_ || failed_ || delay == 0 || delay > max_window || retained_delay < delay || retained_delay > max_window)
        return fail("invalid agreed input delay");
    options_.input_delay = delay;
    retained_input_delay_ = retained_delay;
    // Direct monitor users report the active delay here. A session separately
    // supplies activated retention; the larger horizon may be a pending proposal.
    comparison_input_delay_ = delay;
    return core::Result<void>::success();
}

core::Result<void> DesyncMonitor::on_activated_input_delay(std::uint64_t delay, std::uint64_t retained_delay) {
    if (!options_.deferred_compare || failed_) return core::Result<void>::success();
    if (!valid_ || delay == 0 || retained_delay < delay || retained_delay > max_window)
        return fail("invalid activated input delay");
    comparison_input_delay_ = retained_delay;
    return core::Result<void>::success();
}

core::Result<void> DesyncMonitor::on_departure(PeerIndex peer, std::uint64_t tick) {
    if (!valid_ || failed_ || peer >= active_peers_.size()) return fail("invalid desync membership change");
    if (departure_ticks_[peer]) {
        if (*departure_ticks_[peer] != tick) return fail("conflicting desync departure tick");
        return core::Result<void>::success();
    }
    if (tick < completed_ || tick - completed_ > sealed_input_horizon(std::max(options_.input_delay, retained_input_delay_)))
        return fail("departure cutoff is past or exceeds the sealed-input horizon");
    departure_ticks_[peer] = tick;
    active_peers_[peer] = false;
    // Retain evidence, but a departed peer no longer participates in agreement.
    future_summaries_.erase(peer);
    future_rows_.erase(peer);
    early_ends_.erase(peer);
    early_end_rows_.erase(peer);
    answered_ends_.erase(peer);
    if (report_) report_->departures.push_back({peer, tick});
    if (peer == transport_.self()) {
        ended_ = true;
        waiting_ = false;
        return core::Result<void>::success();
    }
    if (report_ && report_->remote_peer == peer) {
        report_->diagnostic_only = true;
        if (inflight_) build_bundle();
        else if (local_summary_) build_bundle();
        else if (previous_) build_bundle();
    }
    frozen_ = false;
    if (auto result = evaluate_previous(); !result) return result;
    return evaluate();
}

core::Result<void> DesyncMonitor::on_vacant_peer(PeerIndex peer, std::uint64_t since) {
    // Also on a frozen or failed monitor: a player whose match is over keeps its table in step for its return.
    if (!valid_ || peer != active_peers_.size() || peer >= max_match_seats || transport_.peer_count() != peer + 1)
        return core::Result<void>::failure(diagnostic("invalid new peer of a running match"));
    active_peers_.push_back(false);
    departure_ticks_.push_back(since);
    return core::Result<void>::success();
}

core::Result<void> DesyncMonitor::on_link_repair(PeerIndex peer, std::function<bool(PeerIndex)> ownership) {
    repair_enabled_ = true;
    if (ownership) repair_ownership_ = std::move(ownership);
    if (peer >= active_peers_.size() || !active_peers_[peer] || peer == transport_.self()) return core::Result<void>::success();
    const auto send = [&](const Summary& summary, const std::vector<Row>& rows, bool details) {
        std::vector<std::uint8_t> frame{desync_combined_kind};
        append_u64(frame, summary.first); append_u64(frame, summary.last); append_hash(frame, summary.hash); frame.push_back(summary.end ? 1 : 0);
        auto result = transport_.send(peer, frame);
        if (!result || !details) return result;
        frame = {desync_rows_kind}; append_u64(frame, summary.first); append_u64(frame, summary.last);
        for (const auto& row : rows) { append_hash(frame, row.state); append_hash(frame, row.input); }
        return transport_.send(peer, frame);
    };
    if (previous_) {
        auto sent = send(previous_->local, previous_->rows, previous_->rows_sent);
        if (!sent) return sent;
    }
    if (inflight_) {
        auto sent = send(inflight_->local, inflight_->rows, inflight_->rows_sent);
        if (!sent) return sent;
    }
    if (local_summary_) return send(*local_summary_, rows_, rows_sent_ || answered_ends_.contains(peer));
    if (pending_end_summary_) return send(*pending_end_summary_, rows_, answered_ends_.contains(peer));
    if (const auto end = early_ends_.find(peer); end != early_ends_.end() && answered_ends_.contains(peer) && !rows_.empty()
        && rows_.front().tick == end->second.first) return send_rows(peer, rows_);
    return core::Result<void>::success();
}

core::Result<void> DesyncMonitor::send_to(PeerIndex peer, std::span<const std::uint8_t> frame) {
    auto sent = transport_.send(peer, frame);
    // Closure can be discovered while the core drains a delivered hash
    // frame, before its membership check. Leave this voter pending: the
    // core will agree departure (opt-in) or return typed link_closed.
    if (sent || transport_.link(peer) == LinkState::closed
        || (repair_enabled_ && repair_ownership_ && repair_ownership_(peer))) return core::Result<void>::success();
    failed_ = true; frozen_ = true; return sent;
}

core::Result<void> DesyncMonitor::send_rows(PeerIndex peer, const std::vector<Row>& rows) {
    std::vector<std::uint8_t> frame{desync_rows_kind};
    append_u64(frame, rows.front().tick); append_u64(frame, rows.back().tick);
    for (const auto& row : rows) { append_hash(frame, row.state); append_hash(frame, row.input); }
    return send_to(peer, frame);
}

core::Result<void> DesyncMonitor::broadcast(std::span<const std::uint8_t> frame, const std::set<PeerIndex>& except) {
    for (std::uint32_t peer = 0; peer < transport_.peer_count(); ++peer) {
        if (peer == transport_.self() || !active_peers_[peer] || except.contains(peer)) continue;
        if (auto sent = send_to(peer, frame); !sent) return sent;
    }
    return core::Result<void>::success();
}

core::Result<void> DesyncMonitor::exchange(bool end, std::vector<std::uint8_t> encoding) {
    keep_encoding(completed_, std::move(encoding));
    if (inflight_) {
        if (!end) return fail("overlapping deferred desync windows");
        // Preserve the final partial rows until the older sealed window agrees.
        pending_end_ = true; waiting_ = true; ended_ = true;
    }
    std::vector<std::uint8_t> history;
    const std::string domain = "eawr-net-desync-v1";
    history.insert(history.end(), domain.begin(), domain.end());
    for (const auto& row : rows_) {
        append_u64(history, row.tick);
        append_hash(history, row.state);
        append_hash(history, row.input);
    }
    Summary own{rows_.front().tick, completed_, core::sha256_hex(history), end};
    std::vector<std::uint8_t> frame{desync_combined_kind};
    append_u64(frame, own.first);
    append_u64(frame, own.last);
    append_hash(frame, own.hash);
    frame.push_back(end ? 1 : 0);
    if (inflight_) {
        // Say already where our match ended: a peer behind us can then reach it without any further help (#12827).
        pending_end_summary_ = std::move(own);
        if (auto sent = broadcast(frame); !sent) return sent;
        return evaluate_inflight();
    }
    const bool announced = pending_end_summary_.has_value();
    pending_end_summary_.reset();
    local_summary_ = std::move(own);
    waiting_ = true;
    ended_ = end;
    // A vote for another end of this window is no vote for ours. compare_ends() settles it.
    if (end) for (auto vote = summaries_.begin(); vote != summaries_.end();) {
        if (vote->second.last == local_summary_->last && vote->second.end) { ++vote; continue; }
        if (auto rows = remote_rows_.extract(vote->first)) early_end_rows_.insert(std::move(rows));
        early_ends_.insert(summaries_.extract(vote++));
    }
    if (end) for (auto early = early_ends_.begin(); early != early_ends_.end();) {
        if (early->second.first != local_summary_->first || early->second.last != local_summary_->last) { ++early; continue; }
        if (auto rows = early_end_rows_.extract(early->first)) remote_rows_.insert(std::move(rows));
        summaries_.insert(early_ends_.extract(early++));
    }
    // A runtime activated lead may outgrow a short test/custom interval. Use
    // the unchanged synchronous exchange for that window rather than overlap.
    if (options_.deferred_compare && setup_agreed_ && !end && comparison_input_delay_ < options_.exchange_every) {
        const auto delay = comparison_input_delay_;
        if (completed_ > std::numeric_limits<std::uint64_t>::max() - delay)
            return fail("deferred desync deadline overflows completed ticks");
        deadline_ = completed_ + delay;
        if (options_.final_tick) deadline_ = std::min(deadline_, *options_.final_tick);
        inflight_ = AgreedWindow{*local_summary_, std::move(rows_), std::move(summaries_), std::move(remote_rows_), rows_sent_};
        next_first_ = completed_ + 1;
        local_summary_.reset(); rows_.clear(); summaries_.clear(); remote_rows_.clear(); rows_sent_ = false;
        waiting_ = false;
    }
    if (!announced) if (auto sent = broadcast(frame); !sent) return sent;
    return evaluate();
}

core::Result<void> DesyncMonitor::receive(std::uint32_t from, std::span<const std::uint8_t> frame) {
    if (from < active_peers_.size() && false_ends_.contains(from)) return core::Result<void>::success();
    bool well_formed = false;
    auto result = receive_checked(from, frame, well_formed);
    // A bad message counts against its sender alone: whatever else it said about our state proves nothing now. Once our match is
    // over a false statement is no error of ours either; false_match_ends() still names the sender to a session that can close the
    // link. A frame damaged in its form stays a typed error for the owner of the ended match.
    if (result || failed_ || from >= active_peers_.size() || from == transport_.self()) return result;
    distrust(from);
    if (auto settled = evaluate(); !settled) return settled;
    return ended_ && well_formed ? core::Result<void>::success() : result;
}

core::Result<void> DesyncMonitor::receive_checked(std::uint32_t from, std::span<const std::uint8_t> frame, bool& well_formed) {
    if (!valid_ || failed_) return fail("inactive desync monitor");
    if (from >= transport_.peer_count() || from == transport_.self() || frame.empty())
        return invalid_frame("invalid desync sender or empty frame");
    if (frame[0] == desync_evidence_kind) return receive_evidence(from, frame);
    if (frame[0] != desync_combined_kind && frame[0] != desync_rows_kind) return invalid_frame("unknown desync message kind");
    Reader reader{frame, 1};
    Summary summary;
    if (!reader.u64(summary.first) || !reader.u64(summary.last) || summary.last < summary.first
        || summary.last - summary.first >= options_.exchange_every
        || (summary.first == options_.initial_tick && summary.last != options_.initial_tick)) return invalid_frame("malformed desync window");
    std::vector<Row> decoded;
    if (frame[0] == desync_combined_kind) {
        if (!reader.hash(summary.hash) || reader.offset + 1 != frame.size() || frame[reader.offset] > 1)
            return invalid_frame("malformed combined hash");
        summary.end = frame[reader.offset] != 0;
        if (!summary.end && summary.last != options_.initial_tick && summary.last % options_.exchange_every != 0)
            return invalid_frame("unexpected desync exchange point");
    } else {
        const auto count = summary.last - summary.first + 1;
        if (frame.size() - reader.offset != count * (2 * hash_size)) return invalid_frame("malformed desync row count");
        for (std::uint64_t tick = summary.first; ; ++tick) {
            Row row{tick, {}, {}};
            if (!reader.hash(row.state) || !reader.hash(row.input)) return invalid_frame("malformed desync row hash");
            decoded.push_back(std::move(row));
            if (tick == summary.last) break;
        }
        std::vector<std::uint8_t> history;
        const std::string domain = "eawr-net-desync-v1";
        history.insert(history.end(), domain.begin(), domain.end());
        for (const auto& row : decoded) { append_u64(history, row.tick); append_hash(history, row.state); append_hash(history, row.input); }
        summary.hash = core::sha256_hex(history);
    }
    // Even an ignored in-flight tail must be structurally valid.
    well_formed = true;
    if (reconnect_floor_ && summary.last <= *reconnect_floor_) return core::Result<void>::success();
    if (!active_peers_[transport_.self()]) return core::Result<void>::success();
    const bool inflight = inflight_ && summary.first == inflight_->local.first;
    const bool previous = !inflight && previous_ && summary.first == previous_->local.first;
    if (!active_peers_[from] && !inflight && !previous && summary.first != next_first_)
        return core::Result<void>::success();
    if (repair_enabled_ && !inflight && !previous && summary.first != next_first_) {
        const auto retired = retired_summaries_.find(from);
        if (retired != retired_summaries_.end() && summary.first == retired->second.first) {
            if (summary.last != retired->second.last || summary.hash != retired->second.hash
                || (frame[0] == desync_combined_kind && summary.end != retired->second.end))
                return invalid_frame("replayed retired desync window contradicts agreed digest");
            return core::Result<void>::success();
        }
    }
    // Validate ahead-of-time frames on their own stream. Completing a window
    // must never return another sender's error or discard another peer's vote.
    const bool future = !inflight && !previous && summary.first != next_first_ && local_summary_ && !local_summary_->end
        && local_summary_->last != std::numeric_limits<std::uint64_t>::max()
        && summary.first == local_summary_->last + 1;
    const auto announced = early_ends_.find(from);
    // A peer that ended in the window after this one: we still have to complete this one, and it has voted here already.
    const auto voted = summaries_.find(from);
    const bool later_end = !local_summary_ && !inflight && !previous && voted != summaries_.end() && voted->second.last + 1 == summary.first
        && (frame[0] == desync_combined_kind ? summary.end : announced != early_ends_.end());
    // The two sides already compare an earlier window in which only one of them ended.
    if (announced != early_ends_.end() && summary.first > announced->second.last && contradicts(announced->second))
        return core::Result<void>::success();
    if (!later_end && !future && !inflight && !previous && summary.first != next_first_) return invalid_frame("out-of-window desync frame: peer=" + std::to_string(from)
        + " received=" + std::to_string(summary.first) + ".." + std::to_string(summary.last)
        + " next=" + std::to_string(next_first_) + " previous="
        + (previous_ ? std::to_string(previous_->local.first) + ".." + std::to_string(previous_->local.last) : "none"));
    const auto* own = previous ? nullptr : sealed(summary.first);
    // Its match ends inside a window that ours plays through, or the other way round.
    const bool other_end = own && summary.last != own->last && (own->end || (summary.end && summary.last < own->last));
    const bool early = !previous && (frame[0] == desync_combined_kind ? other_end || (!own && summary.end)
        : announced != early_ends_.end() && announced->second.first == summary.first);
    auto& summaries = early ? early_ends_ : future ? future_summaries_ : inflight ? inflight_->summaries : previous ? previous_->summaries : summaries_;
    auto& remote = early ? early_end_rows_ : future ? future_rows_ : inflight ? inflight_->remote : previous ? previous_->remote : remote_rows_;
    if (frame[0] == desync_combined_kind) {
        // One statement per window: a peer that already voted for it cannot also have ended elsewhere in it, nor the reverse.
        if ((other_end || early) ? (inflight ? inflight_->summaries : future ? future_summaries_ : summaries_).contains(from) && !later_end
            : announced != early_ends_.end() && announced->second.first == summary.first)
            return invalid_frame("two different ends of one desync window");
        const auto* local = other_end ? nullptr : inflight ? &inflight_->local : previous ? &previous_->local :
            (!future && local_summary_ ? &*local_summary_ : nullptr);
        if (summary.first != options_.initial_tick && (summary.first - 1) / options_.exchange_every
            != (summary.last - 1) / options_.exchange_every)
            return invalid_frame("desync window crosses an exchange point");
        if (local && (summary.last != local->last || summary.end != local->end))
            return invalid_frame("peers disagree on the desync exchange frontier or match end");
        const auto prior = summaries.find(from);
        if (prior != summaries.end()) {
            if (!repair_enabled_ || prior->second.first != summary.first || prior->second.last != summary.last
                || prior->second.hash != summary.hash || prior->second.end != summary.end) return invalid_frame("duplicate combined hash");
            return core::Result<void>::success();
        }
        summaries.emplace(from, std::move(summary));
    } else {
        if (!summaries.contains(from)) {
            if (!active_peers_[from]) return core::Result<void>::success();
            // Its match did not end where ours did, and these rows show how far it played.
            if (own && own->end && summary.last > own->last) {
                early_ends_[from] = summary; early_end_rows_[from] = std::move(decoded);
                return evaluate();
            }
            // It asks about an end that we never announced. Our rows tell it so.
            if (const auto* mine = rows_of(summary.first); mine && !ended_) {
                if (!answered_ends_.insert(from).second) return core::Result<void>::success();
                return send_rows(from, *mine);
            }
            return invalid_frame("unsolicited desync hash rows");
        }
        if (summary.last != summaries.at(from).last || summary.hash != summaries.at(from).hash)
            return invalid_frame("hash rows do not authenticate the combined hash");
        const auto prior = remote.find(from);
        if (prior != remote.end()) {
            if (!repair_enabled_ || prior->second.size() != decoded.size() || !std::equal(prior->second.begin(), prior->second.end(), decoded.begin(),
                [](const Row& a, const Row& b) { return a.tick == b.tick && a.state == b.state && a.input == b.input; }))
                return invalid_frame("duplicate desync hash rows");
            return core::Result<void>::success();
        }
        remote.emplace(from, std::move(decoded));
    }
    if (early) return evaluate();
    if (future) return core::Result<void>::success();
    if (previous) return evaluate_previous();
    if (inflight) return evaluate_inflight();
    return evaluate();
}

core::Result<void> DesyncMonitor::evaluate() {
    if (auto compared = compare_ends(true); !compared) return compared;
    if (inflight_) {
        if (auto result = evaluate_inflight(); !result) return result;
        if (inflight_) return core::Result<void>::success();
    }
    if (!local_summary_) return core::Result<void>::success();
    bool mismatch = false;
    for (const auto& [peer, summary] : summaries_) {
        if (!counted(peer)) continue;
        if (summary.first != local_summary_->first || summary.last != local_summary_->last || summary.end != local_summary_->end)
            return fail("peers disagree on the desync exchange frontier or match end");
        mismatch = mismatch || summary.hash != local_summary_->hash;
    }
    const bool notice = std::any_of(remote_rows_.begin(), remote_rows_.end(),
        [&](const auto& entry) { return counted(entry.first); });
    frozen_ = previous_frozen_ || ends_frozen_ || mismatch || notice;
    diagnose(rows_, remote_rows_, false);
    // MP-24: freeze advancement on the first mismatch, keeping the transport live.
    if (mismatch || frozen_) {
        frozen_ = true;
        if (!rows_sent_) {
            rows_sent_ = true;
            std::vector<std::uint8_t> frame{desync_rows_kind};
            append_u64(frame, local_summary_->first);
            append_u64(frame, local_summary_->last);
            for (const auto& row : rows_) { append_hash(frame, row.state); append_hash(frame, row.input); }
            if (auto sent = broadcast(frame, answered_ends_); !sent) return sent;
        }
    }
    const auto active_summaries = static_cast<std::size_t>(std::count_if(summaries_.begin(), summaries_.end(),
        [&](const auto& entry) { return voter(entry.first); }));
    if (active_summaries != active_remote_count()) return core::Result<void>::success();
    const auto active_rows = static_cast<std::size_t>(std::count_if(remote_rows_.begin(), remote_rows_.end(),
        [&](const auto& entry) { return voter(entry.first); }));
    if (mismatch && active_rows != active_remote_count()) return core::Result<void>::success();
    diagnose(rows_, remote_rows_);
    if (!mismatch) {
        // Equal active summaries fully authenticate agreement. A detail notice
        // alone cannot change that result; late rows are checked against the
        // retained agreed window rather than holding an unnecessary row gate.
        frozen_ = previous_frozen_ || ends_frozen_;
        if (frozen_) return core::Result<void>::success();
        if (completed_ == options_.initial_tick) setup_agreed_ = true;
        next_first_ = completed_ + 1;
        retired_summaries_.clear();
        if (repair_enabled_ && previous_) retired_summaries_ = std::move(previous_->summaries);
        previous_ = AgreedWindow{*local_summary_, std::move(rows_), std::move(summaries_), std::move(remote_rows_), rows_sent_};
        rows_.clear();
        remote_rows_ = std::exchange(future_rows_, {});
        rows_sent_ = false;
        // Keep the two most recent input batches for context preceding the next window.
        while (inputs_.size() > 2) { retained_bytes_ -= inputs_.begin()->second.size(); inputs_.erase(inputs_.begin()); }
        local_summary_.reset();
        summaries_ = std::exchange(future_summaries_, {});
        waiting_ = false;
        return core::Result<void>::success();
    }
    if (report_ && !report_->diagnostic_only) return core::Result<void>::success();
    return fail("combined hash mismatch without a divergent row");
}

core::Result<void> DesyncMonitor::evaluate_inflight() {
    if (!inflight_) return core::Result<void>::success();
    auto& window = *inflight_;
    bool mismatch = false;
    for (const auto& [peer, summary] : window.summaries) {
        if (!counted(peer)) continue;
        if (summary.first != window.local.first || summary.last != window.local.last || summary.end != window.local.end)
            return fail("peers disagree on the desync exchange frontier or match end");
        mismatch = mismatch || summary.hash != window.local.hash;
    }
    const auto active_count = [&](const auto& entries) {
        return static_cast<std::size_t>(std::count_if(entries.begin(), entries.end(),
            [&](const auto& entry) { return voter(entry.first); }));
    };
    const bool notice = std::any_of(window.remote.begin(), window.remote.end(), [&](const auto& entry) { return counted(entry.first); });
    if (mismatch || notice) {
        freeze_at_ = pending_end_ ? std::min(deadline_, completed_) : deadline_;
        if (!window.rows_sent) {
            window.rows_sent = true;
            std::vector<std::uint8_t> frame{desync_rows_kind};
            append_u64(frame, window.local.first); append_u64(frame, window.local.last);
            for (const auto& row : window.rows) { append_hash(frame, row.state); append_hash(frame, row.input); }
            if (auto sent = broadcast(frame, answered_ends_); !sent) return sent;
        }
    } else freeze_at_.reset();
    frozen_ = previous_frozen_ || ends_frozen_ || (freeze_at_ && completed_ >= *freeze_at_);
    // Diagnosis and evidence always refer to the sealed window, even as rows_
    // grows toward the common recovery frontier.
    diagnose(window.rows, window.remote);
    if (active_count(window.summaries) != active_remote_count()) return core::Result<void>::success();
    if (mismatch) {
        if (active_count(window.remote) != active_remote_count()) return core::Result<void>::success();
        if (report_ && !report_->diagnostic_only) {
            if (options_.share_evidence) send_evidence(window.rows, window.remote);
            build_bundle();
        }
        if (report_ && !report_->diagnostic_only) return core::Result<void>::success();
        return fail("combined hash mismatch without a divergent row");
    }
    freeze_at_.reset(); frozen_ = previous_frozen_ || ends_frozen_;
    if (frozen_) return core::Result<void>::success();
    retired_summaries_.clear();
    if (repair_enabled_ && previous_) retired_summaries_ = std::move(previous_->summaries);
    previous_ = std::move(inflight_);
    inflight_.reset();
    // Late authenticated detail can still diagnose this sealed window. Keep
    // its input batches, two preceding context batches and all unchecked rows.
    const auto keep_from = previous_->local.first > 2 ? previous_->local.first - 2 : 0;
    while (!inputs_.empty() && inputs_.begin()->first < keep_from) {
        retained_bytes_ -= inputs_.begin()->second.size(); inputs_.erase(inputs_.begin());
    }
    if (pending_end_) {
        pending_end_ = false; waiting_ = false;
        if (rows_.empty()) return core::Result<void>::success();
        return exchange(true, {});
    }
    return core::Result<void>::success();
}

core::Result<void> DesyncMonitor::evaluate_previous() {
    previous_frozen_ = false;
    if (!previous_) return core::Result<void>::success();
    for (const auto& [peer, remote] : previous_->remote) {
        if (!active_peers_[peer]) continue;
        for (std::size_t i = 0; i < previous_->rows.size(); ++i)
            previous_frozen_ = previous_frozen_ || previous_->rows[i].state != remote[i].state
                || previous_->rows[i].input != remote[i].input;
    }
    diagnose(previous_->rows, previous_->remote);
    frozen_ = frozen_ || previous_frozen_;
    // An honest active peer's rows authenticate an already equal summary, so
    // this defensive branch is reachable only if the digest's binding fails.
    if (previous_frozen_ && !previous_->rows_sent) {
        previous_->rows_sent = true;
        std::vector<std::uint8_t> frame{desync_rows_kind};
        append_u64(frame, previous_->local.first); append_u64(frame, previous_->local.last);
        for (const auto& row : previous_->rows) { append_hash(frame, row.state); append_hash(frame, row.input); }
        return broadcast(frame);
    }
    return core::Result<void>::success();
}

void DesyncMonitor::diagnose(const std::vector<Row>& rows, const std::map<std::uint32_t, std::vector<Row>>& remotes, bool allow_active,
    bool ship_evidence) {
    bool notes_changed = false;
    for (const auto& [peer, remote] : remotes) {
        if (active_peers_[peer]) continue;
        for (std::size_t i = 0; i < std::min(rows.size(), remote.size()); ++i) {
            if (remote[i].tick > *departure_ticks_[peer]) break;
            const bool world = rows[i].state != remote[i].state;
            if (!world && rows[i].input == remote[i].input) continue;
            auto old = std::find_if(departed_divergences_.begin(), departed_divergences_.end(),
                [&](const auto& note) { return note.peer == peer; });
            DepartedDivergence note{peer, rows[i].tick, world ? rows[i].state : rows[i].input,
                world ? remote[i].state : remote[i].input, world ? "world/script" : "canonical input"};
            if (old == departed_divergences_.end()) { departed_divergences_.push_back(std::move(note)); notes_changed = true; }
            else if (note.tick < old->tick) { *old = std::move(note); notes_changed = true; }
            break;
        }
    }
    if (report_ && notes_changed) {
        report_->departed_divergences = departed_divergences_;
        build_bundle();
    }
    // Prefer an active disagreement; departed evidence is an informational note.
    for (bool active : {true, false}) for (std::size_t i = 0; i < rows.size(); ++i) {
        for (const auto& [peer, remote] : remotes) {
            if ((active && !allow_active) || active_peers_[peer] != active || i >= remote.size()
                || (!active && remote[i].tick > *departure_ticks_[peer])) continue;
            const bool world = rows[i].state != remote[i].state;
            if (!world && rows[i].input == remote[i].input) continue;
            if (report_ && !report_->diagnostic_only && !active) return;
            if (report_ && (!report_->diagnostic_only || !active)
                && report_->first_divergent_tick <= rows[i].tick) return;
            DesyncReport report;
            report.diagnostic_only = !active;
            report.departed_divergences = departed_divergences_;
            report.first_divergent_tick = rows[i].tick;
            report.detected_at = completed_;
            report.local_peer = transport_.self(); report.remote_peer = peer;
            report.local_hash = world ? rows[i].state : rows[i].input;
            report.remote_hash = world ? remote[i].state : remote[i].input;
            report.channel = world ? "world/script" : "canonical input";
            for (PeerIndex departed = 0; departed < departure_ticks_.size(); ++departed)
                if (departure_ticks_[departed]) report.departures.push_back({departed, *departure_ticks_[departed]});
            const bool active_report = !report.diagnostic_only;
            report_ = std::move(report);
            // Deferred peers can diagnose from the first row reply. Wait for
            // the full active set before shipping the once-only input evidence.
            if (active_report && ship_evidence && options_.share_evidence && !inflight_) send_evidence(rows, remotes);
            build_bundle();
            return;
        }
    }
}

void DesyncMonitor::send_evidence(const std::vector<Row>& rows, const std::map<std::uint32_t, std::vector<Row>>& remotes,
    std::optional<PeerIndex> only) {
    std::vector<PeerIndex> receivers; // once each
    for (PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
        if (peer != transport_.self() && active_peers_[peer] && (!only || *only == peer) && !evidence_sent_.contains(peer)) receivers.push_back(peer);
    if (receivers.empty() || rows.empty()) return;
    evidence_sent_.insert(receivers.begin(), receivers.end());
    // The ticks any active peer disagrees on, earliest first, within the frame budget.
    std::vector<std::uint8_t> entries;
    std::uint32_t count = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        bool differs = false;
        for (const auto& [peer, remote] : remotes)
            differs = differs || (active_peers_[peer] && i < remote.size() && remote[i].input != rows[i].input);
        const auto batch = inputs_.find(rows[i].tick);
        if (!differs || batch == inputs_.end()) continue;
        if (entries.size() + 12U + batch->second.size() > options_.max_evidence_bytes) {
            evidence_notes_ += "tick " + std::to_string(rows[i].tick) + ": input batch of " + std::to_string(batch->second.size())
                + " bytes not shipped, over the " + std::to_string(options_.max_evidence_bytes) + " byte evidence budget\n";
            continue;
        }
        append_u64(entries, rows[i].tick);
        append_u32(entries, static_cast<std::uint32_t>(batch->second.size()));
        entries.insert(entries.end(), batch->second.begin(), batch->second.end());
        ++count;
    }
    std::vector<std::uint8_t> frame{desync_evidence_kind};
    append_u64(frame, rows.front().tick);
    append_u64(frame, rows.back().tick);
    append_u32(frame, count);
    frame.insert(frame.end(), entries.begin(), entries.end());
    // A peer whose link is already gone cannot take part; the bundle simply lacks its evidence.
    for (const auto peer : receivers)
        if (auto sent = transport_.send(peer, frame); !sent)
            evidence_notes_ += "evidence for peer " + std::to_string(peer) + " (" + std::to_string(frame.size())
                + " bytes) was not sent: " + sent.error().code + " " + sent.error().message + "\n";
}

core::Result<void> DesyncMonitor::receive_evidence(std::uint32_t from, std::span<const std::uint8_t> frame) {
    Reader reader{frame, 1};
    std::uint64_t first{}, last{};
    std::uint32_t count{};
    if (!reader.u64(first) || !reader.u64(last) || !reader.u32(count) || last < first
        || last - first >= options_.exchange_every || count > last - first + 1)
        return invalid_frame("malformed desync evidence");
    if (!active_peers_[from] || !active_peers_[transport_.self()]) return core::Result<void>::success();
    // The window the evidence belongs to: the current one, else the retired one an incident can still name.
    const std::vector<Row>* remote_rows = nullptr;
    if (const auto end = early_ends_.find(from); end != early_ends_.end() && end->second.first == first) {
        if (const auto found = early_end_rows_.find(from); found != early_end_rows_.end()) remote_rows = &found->second;
    } else if (inflight_ && first == inflight_->local.first) {
        if (const auto found = inflight_->remote.find(from); found != inflight_->remote.end()) remote_rows = &found->second;
    } else if (local_summary_ && first == local_summary_->first) {
        if (const auto found = remote_rows_.find(from); found != remote_rows_.end()) remote_rows = &found->second;
    } else if (previous_ && first == previous_->local.first) {
        if (const auto found = previous_->remote.find(from); found != previous_->remote.end()) remote_rows = &found->second;
    }
    // Rows always precede evidence on the sender's ordered stream; anything else is a stale tail. Note it, so an
    // ordering change shows up in the bundle instead of silently dropping the evidence.
    if (!remote_rows || remote_rows->empty() || remote_rows->front().tick != first || remote_rows->back().tick != last) {
        if (++stale_evidence_[from] <= max_stale_evidence_notes)
            evidence_notes_ += "evidence from peer " + std::to_string(from) + " for window " + std::to_string(first) + ".."
                + std::to_string(last) + " arrived without its rows and was ignored\n";
        return core::Result<void>::success();
    }
    if (evidence_received_.contains(from)) return invalid_frame("duplicate desync evidence");
    std::map<std::uint64_t, std::vector<std::uint8_t>> accepted;
    std::uint64_t previous_tick = 0;
    bool any = false;
    for (std::uint32_t entry = 0; entry < count; ++entry) {
        std::uint64_t tick{};
        std::uint32_t length{};
        if (!reader.u64(tick) || !reader.u32(length) || tick < first || tick > last || (any && tick <= previous_tick)
            || length > options_.max_evidence_bytes || frame.size() - reader.offset < length)
            return invalid_frame("malformed desync evidence entry");
        any = true;
        previous_tick = tick;
        const std::span<const std::uint8_t> batch = frame.subspan(reader.offset, length);
        reader.offset += length;
        if (core::sha256_hex(batch) != (*remote_rows)[static_cast<std::size_t>(tick - first)].input)
            return invalid_frame("desync evidence does not match the peer's authenticated input hash");
        accepted.emplace(tick, std::vector<std::uint8_t>(batch.begin(), batch.end()));
    }
    if (reader.offset != frame.size()) return invalid_frame("malformed desync evidence length");
    remote_inputs_[from] = std::move(accepted);
    evidence_received_.insert(from);
    if (report_ && !report_->diagnostic_only) build_bundle();
    return core::Result<void>::success();
}

void DesyncMonitor::build_bundle() {
    const auto contains = [&](const std::vector<Row>& rows) {
        return !rows.empty() && rows.front().tick <= report_->first_divergent_tick
            && report_->first_divergent_tick <= rows.back().tick;
    };
    const bool inflight = inflight_ && contains(inflight_->rows);
    const bool current = !inflight && contains(rows_);
    const bool previous = !inflight && !current && previous_ && contains(previous_->rows);
    const bool available = inflight || current || previous;
    const auto& local_rows = inflight ? inflight_->rows : (current ? rows_ : (previous ? previous_->rows : rows_));
    const auto& remote_rows = inflight ? inflight_->remote : (current ? remote_rows_ : (previous ? previous_->remote : remote_rows_));
    auto& report = *report_;
    if (available) report.bundle = {};
    // A location stays until a newer one replaces it: when the sink refuses this rebuild, the earlier folder is still there.
    report.bundle_error.reset();
    report.bundle.id = "tick-" + std::to_string(report.first_divergent_tick) + "-peer-" + std::to_string(report.local_peer);
    const auto binary = [&](const char* name, std::span<const std::uint8_t> bytes) {
        auto old = std::find_if(report.bundle.files.begin(), report.bundle.files.end(),
            [&](const auto& file) { return file.name == name; });
        if (old != report.bundle.files.end()) {
            report.bundle.size_bytes -= old->bytes.size();
            old->bytes.assign(bytes.begin(), bytes.end());
        } else report.bundle.files.push_back({name, {bytes.begin(), bytes.end()}});
        report.bundle.size_bytes += bytes.size();
    };
    const auto text_file = [&](const char* name, const std::string& value) {
        binary(name, {reinterpret_cast<const std::uint8_t*>(value.data()), value.size()});
    };
    std::string notes;
    for (const auto& note : report.departed_divergences)
        notes += "departed peer " + std::to_string(note.peer) + " diverged at tick " + std::to_string(note.tick)
            + " channel=" + note.channel + " local_hash=" + note.local_hash + " remote_hash=" + note.remote_hash + "\n";
    text_file("report.txt", "first_divergent_tick=" + std::to_string(report.first_divergent_tick)
        + "\ndiagnostic_only=" + (report.diagnostic_only ? std::string("yes") : std::string("no"))
        + "\ndetected_at=" + std::to_string(report.detected_at) + "\nchannel=" + report.channel
        + "\nlocal_peer=" + std::to_string(report.local_peer) + "\nremote_peer=" + std::to_string(report.remote_peer)
        + "\nlocal_hash=" + report.local_hash + "\nremote_hash=" + report.remote_hash + "\n" + notes);
    std::string departures = "peer,input_cutoff_tick\n";
    for (const auto& departed : report.departures)
        departures += std::to_string(departed.peer) + "," + std::to_string(departed.input_cutoff_tick) + "\n";
    text_file("departures.csv", departures);
    if (!available) {
        // The incident has aged beyond both retained hash windows. Its bundle
        // is the durable snapshot; update notes without replacing that evidence.
        if (options_.diagnostic_sink) {
            auto published = options_.diagnostic_sink(report.bundle);
            if (published) report.bundle_location = std::move(published).value();
            else report.bundle_error = published.error();
        }
        return;
    }
    const Checkpoint* nearest = nullptr;
    const auto distance = [&](std::uint64_t tick) {
        return tick > report.first_divergent_tick ? tick - report.first_divergent_tick : report.first_divergent_tick - tick;
    };
    for (const auto& point : checkpoints_) {
        if (!nearest || distance(point.tick) < distance(nearest->tick)) nearest = &point;
    }
    if (nearest) { report.encoding_tick = nearest->tick; binary("session.bin", nearest->bytes); }
    else binary("session.bin", {});
    text_file("encoding.txt", "completed_tick=" + std::to_string(report.encoding_tick)
        + "\nretained=" + (nearest ? std::string("yes") : std::string("no (encoding unavailable or exceeded budget)")) + "\n");
    std::vector<std::uint8_t> input_bytes;
    // Versioned framing: magic, then repeated LE u64 completed tick, LE u64 byte count, canonical batch.
    const std::string magic = "eawr-desync-input-v1\n";
    input_bytes.insert(input_bytes.end(), magic.begin(), magic.end());
    for (const auto& [tick, bytes] : inputs_) {
        append_u64(input_bytes, tick); append_u64(input_bytes, bytes.size());
        input_bytes.insert(input_bytes.end(), bytes.begin(), bytes.end());
    }
    binary("inputs.bin", input_bytes);
    std::string diff;
    for (const auto& [peer, batches] : remote_inputs_) {
        std::vector<std::uint8_t> remote_bytes(magic.begin(), magic.end());
        for (const auto& [tick, bytes] : batches) {
            append_u64(remote_bytes, tick);
            append_u64(remote_bytes, bytes.size());
            remote_bytes.insert(remote_bytes.end(), bytes.begin(), bytes.end());
            const auto local = inputs_.find(tick);
            diff += "tick " + std::to_string(tick) + " peer " + std::to_string(peer) + " remote_bytes=" + std::to_string(bytes.size())
                + " remote_sha256=" + core::sha256_hex(bytes);
            if (local == inputs_.end()) { diff += " local=not retained\n"; continue; }
            std::size_t at = 0;
            while (at < bytes.size() && at < local->second.size() && bytes[at] == local->second[at]) ++at;
            diff += " local_bytes=" + std::to_string(local->second.size()) + " local_sha256=" + core::sha256_hex(local->second)
                + " first_differing_offset=" + std::to_string(at) + "\n";
        }
        binary(("remote-peer-" + std::to_string(peer) + "-inputs.bin").c_str(), remote_bytes);
    }
    if (!diff.empty()) text_file("input-diff.txt", diff);
    std::string evidence_notes = evidence_notes_;
    for (const auto& [peer, count] : stale_evidence_)
        if (count > max_stale_evidence_notes)
            evidence_notes += "peer " + std::to_string(peer) + " sent " + std::to_string(count - max_stale_evidence_notes)
                + " more evidence messages without their rows; they were ignored and are not listed\n";
    if (!evidence_notes.empty()) text_file("evidence-notes.txt", evidence_notes);
    if (options_.replay_journal) {
        if (!journal_cache_) journal_cache_ = options_.replay_journal();
        const auto& journal = *journal_cache_;
        if (!journal.empty() && journal.size() <= options_.max_journal_bytes) binary("session-journal.bin", journal);
        else text_file("session-journal.txt", journal.empty() ? std::string("no replay journal available\n")
            : "replay journal of " + std::to_string(journal.size()) + " bytes exceeds the "
                + std::to_string(options_.max_journal_bytes) + " byte budget\n");
    }
    binary("setup.bin", options_.match_setup);
    text_file("identity.txt", "match=" + options_.match_identity + "\nbuild=" + options_.build_identity + "\n");
    std::string csv = "peer,completed_tick,state_hash,input_hash\n";
    const auto add_rows = [&](std::uint32_t peer, const std::vector<Row>& rows) {
        for (const auto& row : rows) csv += std::to_string(peer) + "," + std::to_string(row.tick) + "," + row.state + "," + row.input + "\n";
    };
    add_rows(transport_.self(), local_rows);
    for (const auto& [peer, rows] : remote_rows) add_rows(peer, rows);
    for (const auto& [peer, rows] : early_end_rows_) if (!remote_rows.contains(peer) && contains(rows)) add_rows(peer, rows);
    text_file("hashes.csv", csv);
    text_file("README.txt", "EAWR desync diagnostics v1\nActive disagreement freezes the match; diagnostic_only=yes records departed-peer evidence without stopping survivors.\n"
        "report.txt names the first divergent completed tick (zero means setup).\n"
        "hashes.csv contains authenticated local and remote rows since the last agreed exchange.\n"
        "session.bin is this peer's nearest retained canonical session encoding; encoding.txt gives its tick.\n"
        "session.bin is the hashing encoding of the world, not a restorable save; it cannot be replayed on its own.\n"
        "session-journal.bin (when present) is the replayable record: setup, sealed seat inputs and the per-tick world hash.\n"
        "remote-peer-N-inputs.bin (when present) holds peer N's differing canonical input batches, each authenticated\n"
        "against that peer's exchanged input hash; input-diff.txt lists the first differing byte offset per tick.\n"
        "inputs.bin contains canonical batches framed by LE u64 completed tick and LE u64 byte count, after its magic line.\n"
        "setup.bin and identity.txt contain the supplied setup, match and build identities.\n"
        "departures.csv records agreed input cutoffs; later departed-peer rows do not qualify the search.\n"
        "Payload retention is capped by max_retained_bytes; hash rows are capped by exchange_every and the agreed peer count.\n"
        "No automatic recovery or corrective world transfer is performed.\n");
    if (options_.diagnostic_sink) {
        auto published = options_.diagnostic_sink(report.bundle);
        if (published) report.bundle_location = std::move(published).value();
        else report.bundle_error = published.error();
    }
}

} // namespace eawr::net
