// Included inside GalacticLanMatch::State; all methods run on the live I/O owner.
using RecoveryRefusal = net::GalacticRecoveryRefusal;
using RecoveryStage = net::GalacticRecoveryStage;
struct RecoveryBegin {
    net::PeerIndex source{};
    std::promise<RecoveryRefusal> result;
};
using RecoveryPair = net::GalacticPairStream;
struct RecoveryIncident {
    RecoveryIncident(net::MessageTransport& raw, net::PeerIndex from, net::PeerIndex to) : source(from), target(to), pair(raw, from, to) {}
    // #11178: the transfer keeps a pointer to `pair` while the pacer pins the returner's link. The link's bounds go back before both
    // go away, however the attempt ends (published, refused, aborted, timed out, quarantined or the match closing).
    ~RecoveryIncident() { transfer.detach(pair); }
    net::PeerIndex source{}, target{};
    std::uint64_t epoch{}, started{}, progress{}, fence_started{};
    net::GalacticRecoveryRequest request;
    std::optional<std::uint64_t> barrier;
    RecoveryPair pair;
    net::GalacticCheckpointTransfer transfer{true};
    std::optional<net::GalacticRecoveryStream> stream;
    std::shared_ptr<const std::vector<std::uint8_t>> checkpoint;
    std::optional<net::GalacticRecoveryPackage> package;
    std::vector<std::uint8_t> sending;
    std::size_t sent{};
    std::optional<net::GalacticRecoveryWorker::Result> candidate;
    std::optional<net::GalacticRecoveryControl> expected;
    std::vector<net::GalacticRecoveryProof> proofs;
    std::vector<bool> published;
    std::optional<std::promise<RecoveryRefusal>> result;
    std::optional<std::future<RecoveryRefusal>> publication;
    bool initial_ready{}, worker_started{}, final_log{}, voted{}, commit_seen{}, commit_sent{}, request_sent{}, local_published{}, release_seen{}, refusal_sent{};
    std::uint8_t removed{};
    // Hot join PR S (G6): what the other participants said about a lost source, by peer: 0 nothing, 1 no commit seen, 2 commit seen.
    std::vector<std::uint8_t> settle;
    unsigned source_closed_passes{};
    bool settle_sent{};
    // Hot join PR B. Source: the agreed tick of the fresh base the returner is served (the serving waits for it), and the anchor of
    // the base it then served. Returner: the position of its final replay. Every holder of the fence: when the returner last moved.
    std::optional<std::uint64_t> rebase_tick;
    bool base_wait{};
    // #10113: this holder's log starts at a base taken for this very request (source and survivors).
    bool fresh_base{};
    net::GalacticRecoveryAnchor served_base;
    std::optional<std::uint64_t> staged_tick;
    std::vector<std::uint8_t> wire;
    // Source: the agreed saves made since the package it sent last, and the ticks from that package's frontier up to the latest of
    // them. The next delta takes the returner across.
    std::vector<net::GalacticRecoveryTick> lead;
    std::vector<net::GalacticRecoveryBase> bases;
    std::uint64_t fence_progress{}, fence_progress_at{}, progress_sent{}, progress_sent_at{};
    // #11316. Returner: the tick its private replay had reached at the last pass before the fence, when its rebuild began, and the
    // catch-up round it is in. Source: the returner stands ready on `staged_tick`; the running round's start and length, and the gap
    // the round began with.
    std::uint64_t restore_progress{}, restore_began{};
    std::optional<net::GalacticRecoveryControl> follow;
    bool follow_running{}, staged_ready{};
    std::uint64_t follow_started{}, follow_ticks{};
    bool follow_crossed{};          // that round took the returner across a save
    net::GalacticCatchUpJudge judge;
    std::optional<bool> judged;     // the answer for the frontier staged now: another round
    std::optional<std::uint64_t> links_wait; // hot join C3, returner: since when it waits for a first link to somebody
    std::optional<std::uint64_t> stands_since; // source of a new person's return: since when the match stands at the fence
    std::optional<std::uint64_t> committed_at; // when this peer saw the commit
    bool refused_by_message{};      // source: the reason this attempt ends with came from another player
    // #10108: why the committed return is being aborted, and that this survivor could not publish and waits for that abort.
    RecoveryRefusal abort{RecoveryRefusal::none};
    bool publication_failed{};
};
// #11316: the bounds of a return. The whole attempt (transfer, rebuild, catch-up rounds) and the rebuild alone.
static constexpr std::uint64_t recovery_whole_limit_ms = 1'800'000, recovery_restore_limit_ms = 600'000;
// Hot join PR B: a fresh recovery base announced for one agreed tick. Every survivor (the source included) takes it at that tick, held
// there by the recovery gate; it is a recovery control, never a command, so no save file, command table or replay changes.
struct RecoveryRebase { net::PeerIndex source{}, target{}; std::uint64_t epoch{}, tick{}; };
std::optional<RecoveryRebase> recovery_rebase_;
// A request witnessed on the target's own stream. Its next ordinary input makes the witness obsolete.
struct RecoveryIntent {
    net::PeerIndex source{};
    std::uint64_t epoch{}, next_seal{}, received_at{};
    net::GalacticRecoveryAnchor anchor;
};
std::array<std::optional<RecoveryIntent>, net::max_match_seats> recovery_intents_;
// Only the source whose base this survivor took may follow it with a fence at the same epoch.
std::optional<RecoveryRebase> recovery_rebased_;
std::optional<RecoveryBegin> recovery_begin_;
std::unique_ptr<RecoveryIncident> recovery_incident_;
net::GalacticRecoveryWorker recovery_worker_;
net::GalacticRecoveryAnchor recovery_worker_frontier_;
// A request comes from the returner and sets a floor for every source. A source can only advance its own
// announcements for that returner, even if it announces the largest possible epoch (#12482).
struct RecoveryEpochs {
    std::uint64_t requested{};
    std::array<std::uint64_t, net::max_match_seats> announced{};

    bool accept(const net::GalacticRecoveryControl& control, bool follows_rebase = false) {
        auto& previous = announced[control.source];
        if (control.transfer_epoch <= requested || control.transfer_epoch < previous
            || (control.transfer_epoch == previous && !follows_rebase)) return false;
        previous = control.transfer_epoch;
        return true;
    }
};
std::map<net::PeerIndex, RecoveryEpochs> recovery_epochs_;
std::vector<std::uint64_t> recovery_seen_edges_;
std::uint64_t recovery_request_epoch_{}, recovery_now_{}, recovery_retry_after_{};
    unsigned recovery_auto_attempts_{};

std::unique_ptr<RecoveryIncident> make_recovery_incident(const net::PeerIndex source, const net::PeerIndex target) {
    auto incident = std::make_unique<RecoveryIncident>(transport_, source, target);
    incident->transfer.allow_seats(table_seats());
    // The transfer's own lines (first chunk with its rate control, pace, released floors) reach the match log. Nothing of the live
    // game is read here: the last of these lines is written while the incident is being destroyed.
    incident->transfer.set_trace([this, target](const std::string_view event, const std::string& detail) {
        if (diagnostics_.sink) diagnostics_.emit("recovery-transfer", event, target, detail);
    });
    return incident;
}
void attach_recovery_receiver() {
    session_->set_galactic_recovery_handler([this](net::Received frame) { receive_live_recovery(std::move(frame)); });
    session_->set_galactic_recovery_gate([this] {
        return !recovery_quarantined_ && (!recovery_incident_ || !recovery_incident_->barrier
            || adapter_->completed_tick() < *recovery_incident_->barrier)
            && (!recovery_rebase_ || adapter_->completed_tick() < recovery_rebase_->tick);
    });
    session_->set_galactic_recovery_fence([this] { return recovery_incident_ ? recovery_incident_->barrier : std::nullopt; });
}
// One log line per recovery decision (no addresses, keys or payloads): the incident's start, every stop, refusal and quarantine.
// `site` is the source line of the decision, so a refusal on a real network can be traced to its cause.
void recovery_trace(std::string_view what, RecoveryRefusal reason, net::PeerIndex peer, unsigned site) {
    if (!diagnostics_.sink || !adapter_) return;
    diagnostics_.seat = transport_.self(); diagnostics_.tick = adapter_->completed_tick();
    diagnostics_.emit(what, net::galactic_recovery_reason(reason), peer, "site=" + std::to_string(site));
}
void recovery_notice(RecoveryRefusal reason) {
    recovery_refusal_ = std::string(net::galactic_recovery_reason(reason));
    const std::lock_guard lock(mutex_); view_.recovery_refusal = recovery_refusal_;
}
// An answer to a request names its sender as `target`: the sender's request number may equal the running attempt's (#11427).
// The last byte says whether a commit was seen (1), or that the source aborts a committed return before its release (2).
void send_recovery_refusal(net::PeerIndex peer, std::uint64_t epoch, RecoveryRefusal reason, std::optional<net::PeerIndex> target = {},
    unsigned site = __builtin_LINE(), bool aborted = false) {
    recovery_trace("recovery-refusal-sent", reason, peer, site);
    std::vector<std::uint8_t> bytes{net::gc_recovery_refusal_kind};
    for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<std::uint8_t>(epoch >> (8U * i)));
    bytes.push_back(static_cast<std::uint8_t>(reason));
    const auto seat = target.value_or(recovery_incident_ && recovery_incident_->epoch == epoch ? recovery_incident_->target : peer);
    for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(seat >> (8U * i)));
    const bool committed = recovery_incident_ && (recovery_incident_->commit_seen || recovery_incident_->commit_sent || recovery_incident_->local_published);
    bytes.push_back(static_cast<std::uint8_t>(aborted ? 2 : committed ? 1 : 0));
    if (peer != transport_.self() && transport_.link(peer) == net::LinkState::open)
        static_cast<void>(transport_.send(peer, bytes));
}
void stop_live_recovery(RecoveryRefusal reason, bool notify = true, unsigned site = __builtin_LINE()) {
    recovery_notice(reason);
    recovery_trace("recovery-stop", reason, transport_.self(), site);
    // All votes fix the new frontier. Late malformed/duplicate traffic cannot
    // roll an already committed membership back to the previous core.
    if (recovery_incident_ && (recovery_incident_->commit_seen || recovery_incident_->commit_sent || recovery_incident_->local_published)) return;
    // A sent vote may already have completed the source's proof set on another
    // pair stream. Without an all-peer abort proof this owner cannot roll back.
    if (recovery_incident_ && recovery_incident_->voted && transport_.self() != recovery_incident_->source) {
        if (notify && !recovery_incident_->refusal_sent) {
            recovery_incident_->refusal_sent = true;
            for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
                if (peer != transport_.self()) send_recovery_refusal(peer, recovery_incident_->epoch, reason);
        }
        // Keep the proved candidate and fence until the source's decision.
        // The existing bounded voted-owner timeout quarantines if none arrives.
        return;
    }
    recovery_worker_.cancel();
    if (!recovery_incident_) return;
    if (notify) for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
        if (peer != transport_.self()) send_recovery_refusal(peer, recovery_incident_->epoch, reason);
    auto incident = std::move(recovery_incident_);
    newcomer_return_failed(*incident, reason);
    if (incident->result) incident->result->set_value(reason);
}
// Hot join PR S (G1): the source's abort before any commit is the decision for everyone. A peer that already voted drops its
// candidate and fence at once; nothing was committed, so nobody leaves the match.
void release_uncommitted_recovery(RecoveryRefusal reason, unsigned site = __builtin_LINE()) {
    recovery_notice(reason);
    recovery_trace("recovery-release", reason, transport_.self(), site);
    recovery_worker_.cancel();
    auto incident = std::move(recovery_incident_);
    if (incident) newcomer_return_failed(*incident, reason);
    if (incident && incident->result) incident->result->set_value(reason);
}
// #11147: a return of this player is under way here: the source's incident, a base about to be taken for it, or a rejoin the
// new core has not applied yet.
[[nodiscard]] bool returning(const net::PeerIndex peer) const {
    return (recovery_incident_ && recovery_incident_->target == peer) || (recovery_rebase_ && recovery_rebase_->target == peer)
        || session_->recovery_rejoin_pending();
}
// #11147: every peer, on the simulation thread and outside mutex_. A removed player stays out: their leave is final, a return
// not yet committed ends at the same agreed tick everywhere, and their pair is retired.
void retire_removed() {
    while (retired_ < view_.removed_by_host.size()) {
        if (const auto peer = peer_of(view_.removed_by_host[retired_++])) shut_seat(*peer);
    }
}
void quarantine_live_recovery(RecoveryRefusal reason, unsigned site = __builtin_LINE(), bool tell = true) {
    recovery_notice(reason);
    recovery_trace("recovery-quarantine", reason, transport_.self(), site);
    if (tell && recovery_incident_) for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
        if (peer != transport_.self()) send_recovery_refusal(peer, recovery_incident_->epoch, reason);
    auto incident = std::move(recovery_incident_);
    if (incident && incident->result) incident->result->set_value(reason);
    recovery_worker_.cancel(); recovery_listening_ = recovery_quarantined_ = true;
    for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
        if (peer != transport_.self() && options_.quarantine_recovery_peer) options_.quarantine_recovery_peer(peer);
    failed_ = make_diagnostic(net::reconnect_errors::unavailable, std::string(net::galactic_recovery_reason(reason)));
    const std::lock_guard lock(mutex_);
    view_.phase = GalacticLanPhase::ended; view_.reason = GalacticLanReason::local_left;
    view_.message = "Recovery could not publish this peer; the surviving campaign continues.";
    view_.recovery_ended = true;
}
// #10108: a return that a survivor cannot publish costs only the returner. Until the source releases it, nobody has stepped on
// the new core: the source tells everyone, each survivor keeps or takes back the core it ran, and the returner ends.
void finish_aborted_recovery(unsigned site = __builtin_LINE()) {
    const auto reason = recovery_incident_->abort;
    if (transport_.self() == recovery_incident_->target) { quarantine_live_recovery(reason, site, false); return; }
    recovery_trace("recovery-abort", reason, recovery_incident_->target, site);
    if (transport_.self() == recovery_incident_->source)
        for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
            if (peer != transport_.self()) send_recovery_refusal(peer, recovery_incident_->epoch, reason, {}, site, true);
    // Hot join C3: the returner's own match has ended for good, so a new person's entry is over here as well.
    if (auto* entry = entry_of(recovery_incident_->target)) entry->stop = SeatRefusal::entry_refused;
    restore_recovery_rollback();
    release_uncommitted_recovery(reason, site);
}
// Source, after the commit: somebody who stayed in the match (this peer included) and is connected has not taken the new core yet.
[[nodiscard]] bool survivor_not_published(const RecoveryIncident& incident) const {
    if (!incident.package || !incident.package->session_frontier) return false;
    const auto& peers = incident.package->session_frontier->peers;
    for (net::PeerIndex peer = 0; peer < peers.size(); ++peer) {
        if (peer == incident.target || peers[peer].departed || (incident.removed & (1U << peer))) continue;
        if (peer == transport_.self() ? !incident.local_published : transport_.link(peer) == net::LinkState::open
            && (incident.published.size() <= peer || !incident.published[peer])) return true;
    }
    return false;
}
bool recovery_send_control(const net::GalacticRecoveryControl& control, bool all) {
    const auto bytes = net::encode_galactic_recovery_control(control);
    if (!bytes) return false;
    bool success = true;
    for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
        if (peer == transport_.self() || (!all && peer != control.source)) continue;
        // Departed seats outside this transaction are not voters.
        if (peer != control.target && recovery_incident_ && recovery_incident_->package
            && recovery_incident_->package->session_frontier
            && recovery_incident_->package->session_frontier->peers[peer].departed) continue;
        if (transport_.link(peer) != net::LinkState::open || !transport_.send(peer, bytes.value())) {
            if (control.stage != RecoveryStage::published && control.stage != RecoveryStage::progress) success = false;
        }
    }
    return success;
}
// Source: a connection that is just being made again gets the release when it is open, within the time after the commit. Until then
// nobody is released, so nobody plays on alone.
[[nodiscard]] bool release_waits_for_a_link(const RecoveryIncident& incident) const {
    const auto& peers = incident.package->session_frontier->peers;
    for (net::PeerIndex peer = 0; peer < peers.size(); ++peer)
        if (peer != transport_.self() && !(incident.removed & (1U << peer)) && (peer == incident.target || !peers[peer].departed)
            && transport_.link(peer) == net::LinkState::connecting) return true;
    return false;
}
// Source: the release goes out once. A player it cannot reach, because that player reads nothing and the queue is full, is one whose
// connection is lost: it is left out and the others are not kept waiting. The returner comes first, so the others hear if it is out.
void release_recovery(RecoveryIncident& incident) {
    auto release = *incident.expected; release.stage = RecoveryStage::release;
    const auto tell = [&](const net::PeerIndex peer) {
        if (peer == transport_.self() || (incident.removed & (1U << peer))
            || (peer != incident.target && incident.package->session_frontier->peers[peer].departed)) return;
        release.removed = incident.removed;
        const auto bytes = net::encode_galactic_recovery_control(release);
        if (bytes && transport_.link(peer) == net::LinkState::open && transport_.send(peer, bytes.value())) return;
        incident.removed = static_cast<std::uint8_t>(incident.removed | (1U << peer));
        recovery_trace("recovery-release-unsent", RecoveryRefusal::unavailable, peer, __builtin_LINE());
    };
    tell(incident.target);
    for (net::PeerIndex peer = 0; peer < incident.package->session_frontier->peers.size(); ++peer) if (peer != incident.target) tell(peer);
    incident.release_seen = true;
}
// #10113: a base taken for this request is transferred whole, so the tick and state of the base the returner kept do not matter: a player
// that diverged may hold one taken from its own wrong state. Its seat, campaign and epoch still have to match.
RecoveryRefusal recovery_package(const RecoveryIncident& incident, const bool fresh_base, net::GalacticRecoveryPackage& package) const {
    auto request = incident.request;
    const auto& own = recovery_log_->checkpoint_anchor();
    if (fresh_base && request.anchor.lineage == own.lineage && request.anchor.epoch <= own.epoch) request.anchor = own;
    return recovery_log_->package(incident.target, request, package);
}
// An agreed save is about to replace the recovery base. A return under way here goes on: the source keeps the ticks between what the
// returner has (or is being sent) and the save, and the returner takes the same base from its own replay. False when this attempt
// cannot be carried across: its final log is made, or the save gave no base the returner could take.
bool carry_return_across_save(const net::GalacticRecoveryAnchor& anchor, const std::vector<std::uint8_t>* bytes) {
    if (!recovery_incident_) return true;
    auto& incident = *recovery_incident_;
    if (incident.final_log || incident.voted || incident.commit_seen || incident.commit_sent || incident.local_published) return false;
    if (transport_.self() == incident.target) return false;
    if (transport_.self() != incident.source || !incident.package) return true; // nothing was sent from here: the new base simply counts
    net::GalacticRecoveryPackage before;
    if (!bytes || recovery_package(incident, incident.fresh_base, before) != RecoveryRefusal::none
        || before.frontier != anchor) return false;
    const auto from = incident.bases.empty() ? incident.package->frontier.completed_tick : incident.bases.back().anchor.completed_tick;
    if (from < before.checkpoint.completed_tick || from > anchor.completed_tick
        || (!incident.bases.empty() && from == anchor.completed_tick)) return false;
    incident.lead.insert(incident.lead.end(), std::make_move_iterator(before.ticks.begin()
        + static_cast<std::ptrdiff_t>(from - before.checkpoint.completed_tick)), std::make_move_iterator(before.ticks.end()));
    incident.bases.push_back({anchor, core::sha256(*bytes), save_sequences_});
    recovery_trace("recovery-carry-save", RecoveryRefusal::none, incident.target, __builtin_LINE());
    return true;
}
// The delta of a catch-up round or of the fence, from the tick the returner stands ready on. A base it does not have yet must be one
// of those the delta takes it across.
RecoveryRefusal prepare_recovery_delta(RecoveryIncident& incident) {
    if (!incident.staged_tick || (incident.bases.empty() && incident.package->checkpoint != incident.served_base)) return RecoveryRefusal::stale_barrier;
    auto delta = net::encode_galactic_recovery_delta(*incident.package, *incident.staged_tick);
    if (!delta) return RecoveryRefusal::malformed;
    if (delta.value().size() > options_.recovery_log_bytes) return RecoveryRefusal::limit;
    incident.wire = std::move(delta).value(); incident.sent = 0;
    incident.served_base = incident.package->checkpoint;
    incident.lead.clear(); incident.bases.clear(); incident.package->lead.clear(); incident.package->bases.clear();
    return RecoveryRefusal::none;
}
// What an agreed save does to a running game (see the checkpoint callbacks of the live session), on the returner's private one: the
// same cursors and clock state, the same capture, the same history rebase. Worker thread; touches nothing of the live match.
static core::Result<std::shared_ptr<const std::vector<std::uint8_t>>> take_agreed_base(net::SessionAdapter& owner,
    const net::GalacticRecoveryBase& base, const bool last) {
    using Taken = core::Result<std::shared_ptr<const std::vector<std::uint8_t>>>;
    auto& adapter = static_cast<net::GalacticSessionAdapter&>(owner);
    const auto game = adapter.owned_game();
    if (!game) return Taken::failure(make_diagnostic(net::reconnect_errors::log, "restore"));
    const std::map<sim::SeatId, std::uint64_t> sequences(base.sequences.begin(), base.sequences.end());
    if (auto kept = game->retain_network_producer_sequences(sequences); !kept) return Taken::failure(kept.error());
    if (auto kept = game->retain_network_resume_state(adapter.checkpoint_network_state()); !kept) return Taken::failure(kept.error());
    if (!last) { // a later base replaces this one: only the history moves
        auto boundary = game->history_frontier();
        if (!boundary) return Taken::failure(boundary.error());
        game->schedule_history_rebase(std::move(boundary).value());
        return Taken::success(nullptr);
    }
    auto captured = checkpoint::capture_game_agreement(*game, checkpoint::game_identities(game->galaxy().setup()));
    if (!captured) return Taken::failure(captured.error());
    game->schedule_history_rebase(captured.value().frontier);
    return Taken::success(std::make_shared<const std::vector<std::uint8_t>>(std::move(captured.value().bytes)));
}
// `final_log`: the package of the fence, taken at the barrier. Otherwise the base served or a catch-up round.
RecoveryRefusal recovery_snapshot(RecoveryIncident& incident, const bool final_log) {
    if (recovery_split_ || !recovery_log_) return recovery_split_ ? RecoveryRefusal::divergent_epoch : RecoveryRefusal::unavailable;
    net::GalacticRecoveryPackage package;
    auto refusal = recovery_package(incident, incident.fresh_base, package);
    if (refusal != RecoveryRefusal::none) return refusal;
    auto frontier = session_->recovery_frontier();
    if (!frontier) return RecoveryRefusal::busy;
    if (frontier.value().split) return RecoveryRefusal::divergent_epoch;
    package.session_frontier = std::move(frontier).value();
    package.lead = incident.lead; package.bases = incident.bases;
    if (final_log) {
        if (package.frontier.completed_tick != *incident.barrier) return RecoveryRefusal::stale_barrier;
        // The last tick a fenced seat seals follows the input delay in force (adaptive timing online), not the offered one (#10108):
        // a package taken one seal earlier is refused at publication by every peer that receives that seal afterwards.
        const auto horizon = std::min(options_.final_tick_count,
            *incident.barrier + package.session_frontier->input_delay + (session_->recovery_options().keep_admission_tick_open ? 0U : 1U));
        for (std::size_t peer = 0; peer < package.session_frontier->peers.size(); ++peer) {
            const auto& row = package.session_frontier->peers[peer];
            if (peer != incident.target && !row.departed && row.next_seal < horizon) return RecoveryRefusal::busy;
        }
    }
    auto encoded = net::encode_galactic_recovery_log(package);
    if (!encoded || encoded.value().size() > options_.recovery_log_bytes) return RecoveryRefusal::limit;
    incident.package = std::move(package); incident.sending = std::move(encoded).value(); incident.sent = 0;
    return RecoveryRefusal::none;
}
// #11316: the returner stands ready on `staged_tick`. Holding everybody while it replays all it missed froze a big mod's match for two
// minutes and then failed at the fence cap. So while the match plays on, the source sends what was played since, the returner replays
// that and stages again, and each round leaves a smaller gap. The fence comes when the hold left is short, or when the returner can
// replay the rest within the ordinary fence timeout and waiting brings nothing more: the gap no longer shrinks, or the attempt's time
// runs out. Otherwise the rounds go on, without holding anybody, until the limit of the whole attempt. The rounds do not stop at the
// fence's announcement: the match still plays the margin up to it.
void fence_or_follow(RecoveryIncident& incident) {
    if (battle_stops_new_person(incident)) return; // also when the returner's report starts this, before the owner pass
    const auto tick = adapter_->completed_tick();
    bool standing = monitor_->frozen(); // the match is not advancing: there is nothing to follow
    if (!standing) {
        // The returner's seat as it is now, not as the served package has it: a host of two may have given the guest up during the
        // rebuild and played on alone since. No frontier while an agreement (that departure, for one) runs: asked again on the next pass.
        const auto live = session_->recovery_frontier();
        if (!live) return;
        standing = !live.value().peers[incident.target].departed;
    }
    const auto gap = tick - std::min(tick, *incident.staged_tick);
    const auto margin = 64 + session_->input_delay();
    if (!standing) {
        if (!incident.judged) {
            // Taking a save's base costs the returner seconds with a big mod: in a round, not while everybody waits at the fence.
            incident.judged = incident.judge.another_round(gap, incident.follow_ticks, recovery_now_ - incident.follow_started, margin,
                options_.completeness_timeout_ms, recovery_whole_limit_ms - std::min(recovery_whole_limit_ms, recovery_now_ - incident.started),
                incident.follow_crossed) || !incident.bases.empty();
        }
        if (*incident.judged) { send_follow_round(incident); return; }
    }
    const auto barrier = standing ? tick : tick + margin;
    if (barrier >= options_.final_tick_count) { stop_live_recovery(RecoveryRefusal::stale_barrier); return; }
    incident.barrier = barrier; incident.fence_started = recovery_now_; incident.initial_ready = true;
    recovery_trace("recovery-fence", RecoveryRefusal::none, incident.target, __builtin_LINE());
    net::GalacticRecoveryControl fence{incident.epoch, barrier, incident.source, incident.target,
        RecoveryStage::fence, incident.request.anchor, {}};
    if (!recovery_send_control(fence, true)) stop_live_recovery(RecoveryRefusal::unavailable);
}
// The source's side of one round: what was played since the returner's staged frontier. Asked again on the next pass while the
// session has no frontier to give.
void send_follow_round(RecoveryIncident& incident) {
    const bool crosses_save = !incident.bases.empty();
    const auto refusal = recovery_snapshot(incident, false);
    if (refusal == RecoveryRefusal::busy) return;
    if (refusal != RecoveryRefusal::none) { stop_live_recovery(refusal); return; }
    if (const auto prepared = prepare_recovery_delta(incident); prepared != RecoveryRefusal::none) { stop_live_recovery(prepared); return; }
    const auto control = net::encode_galactic_recovery_control({incident.epoch, 0, incident.source, incident.target,
        RecoveryStage::follow, incident.package->frontier, core::sha256(incident.sending)});
    if (!control) { stop_live_recovery(RecoveryRefusal::malformed); return; }
    incident.staged_ready = false; incident.judged.reset();
    incident.follow_started = recovery_now_; incident.follow_crossed = crosses_save;
    incident.follow_ticks = std::max<std::uint64_t>(1U, incident.package->frontier.completed_tick - *incident.staged_tick);
    incident.progress = recovery_now_;
    recovery_trace("recovery-follow", RecoveryRefusal::none, incident.target, __builtin_LINE());
    if (!transport_.send(incident.target, control.value())) stop_live_recovery(RecoveryRefusal::unavailable);
}
// The returner replays a received delta (of a catch-up round or of the fence) on the game it holds: the delta joined to the staged
// package must be the package the source named, digest included. False when the attempt was stopped.
bool start_catch_up(RecoveryIncident& incident, const net::GalacticRecoveryAnchor& frontier, const net::RecoveryDigest& sealed) {
    if (!incident.checkpoint || !incident.candidate || !incident.candidate->owner) { stop_live_recovery(RecoveryRefusal::restore); return false; }
    auto package = net::decode_galactic_recovery_delta(incident.stream->bytes(), *incident.package);
    const auto whole = package ? net::encode_galactic_recovery_log(package.value()) : core::Result<std::vector<std::uint8_t>>::failure(package.error());
    if (!package || !whole || package.value().frontier != frontier || core::sha256(whole.value()) != sealed
        || (package.value().bases.empty() && package.value().checkpoint != incident.package->checkpoint)) { stop_live_recovery(RecoveryRefusal::state_hash); return false; }
    if (!incident.worker_started) { stop_live_recovery(RecoveryRefusal::restore); return false; }
    net::GalacticRecoveryPackage delta = package.value();
    const auto from = incident.candidate->frontier;
    if (delta.bases.empty()) {
        if (from.completed_tick < delta.checkpoint.completed_tick || from.completed_tick > delta.frontier.completed_tick) {
            stop_live_recovery(RecoveryRefusal::stale_barrier); return false;
        }
        delta.ticks.erase(delta.ticks.begin(), delta.ticks.begin() + static_cast<std::ptrdiff_t>(from.completed_tick - delta.checkpoint.completed_tick));
    } else {
        // Across an agreed save: every tick since the staged one, with the base taken on the way. The job starts on the game held now.
        if (from != incident.package->frontier) { stop_live_recovery(RecoveryRefusal::stale_barrier); return false; }
        delta.ticks.insert(delta.ticks.begin(), std::make_move_iterator(delta.lead.begin()), std::make_move_iterator(delta.lead.end()));
        delta.lead.clear();
        delta.bytes = incident.package->bytes; delta.checkpoint_digest = incident.package->checkpoint_digest;
        delta.rebases_history = incident.package->rebases_history;
        package.value().lead.clear(); package.value().bases.clear();
    }
    delta.checkpoint = from;
    auto owner = std::make_shared<std::unique_ptr<net::SessionAdapter>>(std::move(incident.candidate->owner));
    recovery_worker_frontier_ = delta.frontier;
    const auto refusal = recovery_worker_.start(std::move(delta), [owner](const auto&) mutable {
        return core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::move(*owner));
    }, take_agreed_base);
    if (refusal != RecoveryRefusal::none) { stop_live_recovery(refusal); return false; }
    incident.candidate.reset(); incident.package = std::move(package).value();
    return true;
}
// The finished replay of a delta. The bytes of a base it took on the way are the returner's own capture, checked against the digest
// the source named. False when the attempt was stopped.
bool accept_catch_up(RecoveryIncident& incident, net::GalacticRecoveryWorker::Result candidate) {
    if (candidate.refusal != RecoveryRefusal::none) { stop_live_recovery(candidate.refusal); return false; }
    if (!incident.package->bytes) incident.package->bytes = candidate.base;
    if (!incident.package->bytes) { stop_live_recovery(RecoveryRefusal::restore); return false; }
    incident.candidate = std::move(candidate); incident.progress = recovery_now_;
    return true;
}
// The returner's side of a catch-up round: replay the delta, report the position, stage again. False when the attempt was stopped.
bool service_follow_round(RecoveryIncident& incident, std::uint64_t now) {
    if (!incident.follow) return true;
    if (!incident.follow_running) {
        if (!incident.stream || !incident.stream->complete()) return true;
        if (!start_catch_up(incident, incident.follow->frontier, incident.follow->sealed_log)) return false;
        incident.follow_running = true; incident.progress = now;
        return true;
    }
    const auto replayed = recovery_worker_.progress();
    if (replayed > incident.restore_progress) {
        incident.restore_progress = replayed; incident.progress = now;
        if (incident.barrier) { incident.fence_progress = std::max(incident.fence_progress, replayed); incident.fence_progress_at = now; }
    }
    if (replayed > incident.progress_sent && (!incident.progress_sent_at || now - incident.progress_sent_at >= 250)) {
        incident.progress_sent = replayed; incident.progress_sent_at = now;
        auto report = net::GalacticRecoveryControl{incident.epoch, 0, incident.source, incident.target, RecoveryStage::progress, incident.follow->frontier, {}};
        report.frontier.completed_tick = std::min(replayed, incident.follow->frontier.completed_tick);
        // After the fence's announcement everybody's fence deadline runs, and this round may take most of it: everybody hears the report.
        if (incident.barrier) report.barrier = *incident.barrier;
        static_cast<void>(recovery_send_control(report, incident.barrier.has_value()));
    }
    auto candidate = recovery_worker_.take(recovery_worker_frontier_);
    if (!candidate) return true;
    if (!accept_catch_up(incident, std::move(*candidate))) return false;
    const net::GalacticRecoveryControl staged{incident.epoch, 0, incident.source, incident.target, RecoveryStage::staged,
        incident.follow->frontier, incident.follow->sealed_log};
    incident.follow.reset(); incident.follow_running = false;
    incident.stream.emplace(incident.epoch, options_.recovery_log_bytes); // the next round's or the final delta
    if (!recovery_send_control(staged, false)) { stop_live_recovery(RecoveryRefusal::unavailable); return false; }
    return true;
}
// Hot join PR B: serves the base the log holds now: the package, the checkpoint transfer and the manifest the returner restores from.
RecoveryRefusal serve_recovery_base(RecoveryIncident& incident) {
    const auto refusal = recovery_snapshot(incident, false);
    if (refusal != RecoveryRefusal::none) return refusal;
    net::SaveManifest manifest; manifest.epoch = incident.epoch; manifest.byte_length = incident.package->bytes->size();
    manifest.peers = {0, 1}; manifest.offer = *options_.recovery_offer;
    net::RecoveryTransferIdentity identity; identity.initial_tick = incident.package->checkpoint.completed_tick;
    identity.source = local_seat(); identity.target = options_.seats[incident.target].seat;
    identity.proof[0] = incident.package->checkpoint_digest; identity.proof[1] = incident.package->checkpoint.state;
    identity.proof[2] = core::sha256(incident.sending);
    const auto offer = net::encode_setup_offer(manifest.offer);
    if (!offer) return RecoveryRefusal::malformed;
    identity.proof[3] = core::sha256(offer.value()); manifest.recovery = identity;
    const auto selected = incident.transfer.select(incident.pair, std::move(manifest), incident.package->bytes,
        [](const auto&, auto) { return core::Result<void>::success(); }, recovery_now_);
    if (!selected) return RecoveryRefusal::restore;
    incident.served_base = incident.package->checkpoint; incident.base_wait = false; incident.progress = recovery_now_;
    recovery_trace("recovery-serve", RecoveryRefusal::none, incident.target, __builtin_LINE());
    return RecoveryRefusal::none;
}
// Hot join PR B, #10113: every returner is served a base taken for its own request, so it never matters which base a survivor kept from
// an earlier attempt that reached only some of them. The source names one tick that every survivor still has ahead of it, tells the
// other survivors, and takes the base itself at that tick; the serving starts then. The tick is:
// - the match plays on without the returner: the fence's own margin ahead of the source;
// - the match waits for the returner (a stalled peer): the first tick it has not sealed, or the tick where the match stops for its next
//   hash if that comes first (#11593). Nobody can pass it, and everybody gets there, because the returner sent its input and hashes to
//   all of them and sends nothing more while it asks;
// - a diagnosed desync froze the match: the tick it is frozen at.
// Only near the end of the campaign the retained base is served. `announced` is set when this call started a fresh one.
RecoveryRefusal plan_recovery_rebase(RecoveryIncident& incident, bool& announced) {
    announced = false;
    if (recovery_split_ || !recovery_log_) return recovery_split_ ? RecoveryRefusal::divergent_epoch : RecoveryRefusal::unavailable;
    auto frontier = session_->recovery_frontier();
    if (!frontier) return RecoveryRefusal::busy;
    if (frontier.value().split) return RecoveryRefusal::divergent_epoch;
    const auto& peers = frontier.value().peers;
    if (incident.target >= peers.size()) return RecoveryRefusal::none;
    const auto completed = adapter_->completed_tick();
    const auto tick = monitor_->frozen() ? completed : peers[incident.target].departed ? completed + 64 + frontier.value().input_delay
        : std::max(completed, std::min(peers[incident.target].next_seal, monitor_->hold_tick_without(incident.target)));
    if (tick >= options_.final_tick_count) return RecoveryRefusal::none;
    if (recovery_rebase_) return RecoveryRefusal::busy;
    // The request itself must be one this source can serve (seat binding, lineage); an expired log is what a fresh base cures.
    net::GalacticRecoveryPackage trial;
    const auto checked = recovery_package(incident, true, trial);
    if (checked != RecoveryRefusal::none && checked != RecoveryRefusal::log_too_old) return checked;
    const net::GalacticRecoveryControl rebase{incident.epoch, tick, incident.source, incident.target, RecoveryStage::rebase,
        incident.request.anchor, {}};
    const auto bytes = net::encode_galactic_recovery_control(rebase);
    if (!bytes) return RecoveryRefusal::malformed;
    std::vector<net::PeerIndex> others;
    for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
        if (peer == transport_.self() || peer == incident.target || (peer < peers.size() && peers[peer].departed)) continue;
        if (transport_.link(peer) != net::LinkState::open) return RecoveryRefusal::unavailable;
        others.push_back(peer);
    }
    for (const auto peer : others) if (!transport_.send(peer, bytes.value())) return RecoveryRefusal::unavailable;
    recovery_rebase_ = RecoveryRebase{incident.source, incident.target, incident.epoch, tick};
    incident.rebase_tick = tick; incident.base_wait = incident.fresh_base = true; announced = true;
    return RecoveryRefusal::none;
}
// #11427: a diagnosed desync froze the match while this source serves a departed player's rejoin, and now the repair of the diverged
// player `asking` starts: it asks this source, or another source announces a base for it, or it is this source itself. That rejoin
// cannot be agreed any more, because the diverged player would have to vote on it: it is let go before the commit, its player asks
// again by itself, and the repair goes first.
[[nodiscard]] bool rejoin_yields_to(const net::PeerIndex asking) const {
    if (!recovery_incident_ || failed_ || recovery_split_ || !monitor_->ready_for_resync()) return false;
    const auto& running = *recovery_incident_;
    if (running.source != transport_.self() || running.target == asking || running.commit_seen || running.commit_sent || running.local_published) return false;
    const auto frontier = session_->recovery_frontier();
    if (!frontier || asking >= frontier.value().peers.size() || running.target >= frontier.value().peers.size()) return false;
    return frontier.value().peers[running.target].departed && !frontier.value().peers[asking].departed;
}
// #12715: a player who is out of the match speaks only about their own return. A fence or a base they announce for somebody else would
// hold the others at its tick. The running session says who is out; an attempt this peer voted on, or returns by, goes by the seats of
// its own package instead, so its voters settle it together also when one of them drops meanwhile.
[[nodiscard]] bool out_of_match(const net::PeerIndex peer) const {
    const auto* running = recovery_incident_.get();
    const bool returns = running && running->target == transport_.self();
    if (running && (returns || running->voted) && running->package && running->package->session_frontier) {
        const auto& peers = running->package->session_frontier->peers;
        return peer >= peers.size() || peers[peer].departed;
    }
    return !returns && session_->out_of_session(peer);
}
// #12478: before asking the source, stage the request anchor with the other survivors. Only the source gets the
// later staged proof of the restored log. A missed notice fails closed on that survivor and the return can retry.
void announce_recovery_intent(const RecoveryIncident& incident) {
    const auto bytes = net::encode_galactic_recovery_control({incident.epoch, 0, incident.source, incident.target,
        RecoveryStage::staged, incident.request.anchor, {}});
    if (!bytes) return;
    for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
        if (peer != incident.target && peer != incident.source && transport_.link(peer) == net::LinkState::open)
            static_cast<void>(transport_.send(peer, bytes.value()));
}
[[nodiscard]] bool recovery_requested(const net::GalacticRecoveryControl& control) const {
    // A departed seat may still be rebuilding its links. Its departure is already known here.
    if (session_->out_of_session(control.target)) return true;
    const auto& intent = recovery_intents_[control.target];
    return intent && intent->source == control.source && intent->epoch == control.transfer_epoch
        && intent->anchor == control.frontier && intent->next_seal == session_->received_through(control.target)
        && recovery_now_ - intent->received_at < recovery_whole_limit_ms;
}
void receive_live_recovery(net::Received frame) {
    if (frame.frame.empty()) return;
    if (frame.from >= options_.seats.size() || frame.from == transport_.self()) { recovery_notice(RecoveryRefusal::seat_binding); return; }
    const auto kind = frame.frame.front();
    if (kind == net::gc_table_row_kind) { receive_seat_row(frame); return; }
    if (net::galactic_join_kind(kind)) { receive_seat_message(frame); net::erase_reconnect_secret(frame.frame); return; }
    if (frame.frame.size() > (kind == net::save_manifest_kind ? net::max_setup_bytes + 256 : net::save_chunk_bytes + 256)) {
        recovery_notice(RecoveryRefusal::limit); return;
    }
    if (kind == net::gc_recovery_request_kind) {
        auto request = net::decode_galactic_recovery_request(frame.frame);
        if (!request) { recovery_notice(RecoveryRefusal::malformed); return; }
        if (request.value().seat != options_.seats[frame.from].seat) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::seat_binding, frame.from); return;
        }
        if (recovery_incident_ && recovery_incident_->target == frame.from
            && recovery_incident_->source == transport_.self() && recovery_incident_->epoch == request.value().transfer_epoch
            && recovery_incident_->request.anchor == request.value().anchor) return;
        if (const auto refused = new_person_refusal(frame.from)) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, *refused, frame.from); return;
        }
        // Hot join PR S (G11): a deliberate leave stays final. The seat's departure was agreed as a quit on every peer.
        if (std::find(recovery_quit_seats_.begin(), recovery_quit_seats_.end(), request.value().seat) != recovery_quit_seats_.end()) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::seat_binding, frame.from); return;
        }
        auto& epochs = recovery_epochs_[frame.from];
        if (request.value().transfer_epoch <= epochs.requested) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::stale_barrier, frame.from); return;
        }
        if (rejoin_yields_to(frame.from)) stop_live_recovery(RecoveryRefusal::busy);
        if (recovery_incident_ || recovery_worker_.busy()) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::busy, frame.from); return;
        }
        if (!options_.recovery_offer || !options_.recovery_restore || failed_) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::unavailable, frame.from); return;
        }
        if (monitor_->frozen() && monitor_->active_peers() < 3) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::divergent_epoch, frame.from); return;
        }
        // Two players left: the guest that asks has frozen its match, also when nothing was noticed here. It departs first and is served a
        // fresh base when it asks again: it may have run past the tick this host waits at, and no game goes back.
        if (session_->depart_returning_guest(frame.from)) {
            recovery_trace("recovery-guest-departs-first", RecoveryRefusal::busy, frame.from, __builtin_LINE());
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::busy, frame.from); return;
        }
        auto incident = make_recovery_incident(transport_.self(), frame.from);
        incident->epoch = request.value().transfer_epoch;
        incident->started = incident->progress = recovery_now_; incident->request = request.value();
        // Hot join PR B: a returner is served a base taken when it asks, at one agreed tick on every survivor.
        bool announced = false;
        const auto planned = plan_recovery_rebase(*incident, announced);
        if (planned != RecoveryRefusal::none) { send_recovery_refusal(frame.from, incident->epoch, planned, frame.from); return; }
        if (announced) {
            epochs.requested = incident->epoch;
            recovery_trace("recovery-rebase-announced", RecoveryRefusal::none, frame.from, __builtin_LINE());
            recovery_incident_ = std::move(incident);
            return;
        }
        const auto served = serve_recovery_base(*incident);
        if (served != RecoveryRefusal::none) { send_recovery_refusal(frame.from, incident->epoch, served, frame.from); return; }
        epochs.requested = incident->epoch;
        recovery_incident_ = std::move(incident);
        return;
    }
    // Hot join C3: a new person is no part of the match yet; what it says about its own first base is for the entry alone.
    if (net::GalacticCheckpointTransfer::handles(frame.frame) && receive_first_base(frame)) return;
    const bool outsider = out_of_match(frame.from);
    if (outsider && (!recovery_incident_ || recovery_incident_->target != frame.from)) return;
    if (kind == net::gc_recovery_proof_kind) {
        auto decoded = net::decode_galactic_recovery_control(frame.frame);
        if (!decoded) { recovery_notice(RecoveryRefusal::malformed); return; }
        const auto& control = decoded.value();
        if (outsider && (control.stage == RecoveryStage::fence || control.stage == RecoveryStage::rebase)) return;
        if (control.source >= options_.seats.size() || control.target >= options_.seats.size()) {
            recovery_notice(RecoveryRefusal::seat_binding); return;
        }
        if (control.stage == RecoveryStage::staged && transport_.self() != control.source && frame.from == control.target) {
            recovery_intents_[frame.from] = RecoveryIntent{control.source, control.transfer_epoch,
                session_->received_through(frame.from), recovery_now_, control.frontier};
            return;
        }
        // Check before yielding another return, accepting a base or recording the source's announcement.
        if ((control.stage == RecoveryStage::rebase || (control.stage == RecoveryStage::fence && !recovery_incident_))
            && frame.from == control.source && transport_.self() != control.target && !recovery_requested(control)) {
            send_recovery_refusal(frame.from, control.transfer_epoch, RecoveryRefusal::stale_barrier, control.target); return;
        }
        // #11147: a removed or departed-for-good player is not prepared for any more, whenever the source's frame arrives.
        if (transport_.self() != control.target && std::find(recovery_quit_seats_.begin(), recovery_quit_seats_.end(),
                options_.seats[control.target].seat) != recovery_quit_seats_.end()) return;
        // Hot join C3: the seat is being given to somebody, or its new person is served by another player than the host.
        if ((control.stage == RecoveryStage::rebase || control.stage == RecoveryStage::fence) && new_person_blocks(control)) {
            send_recovery_refusal(frame.from, control.transfer_epoch, RecoveryRefusal::busy, control.target); return;
        }
        // Hot join PR B: the source names the tick of a fresh base. This survivor takes it when it gets there (the recovery gate holds
        // it at that tick); nothing else starts here, the returner's fence opens the incident later.
        if (control.stage == RecoveryStage::rebase) {
            if (frame.from == control.source && rejoin_yields_to(control.target)) stop_live_recovery(RecoveryRefusal::busy);
            if (frame.from != control.source || transport_.self() == control.target || transport_.self() == control.source || !recovery_log_
                || recovery_split_ || failed_ || recovery_incident_ || recovery_rebase_
                || control.frontier.lineage != recovery_log_->frontier().lineage || control.frontier.epoch > recovery_log_->frontier().epoch
                || adapter_->completed_tick() > control.barrier || control.barrier > adapter_->completed_tick() + 1024
                || control.barrier >= options_.final_tick_count) {
                send_recovery_refusal(frame.from, control.transfer_epoch, recovery_incident_ || recovery_rebase_ ? RecoveryRefusal::busy : RecoveryRefusal::stale_barrier, control.target); return;
            }
            if (!recovery_epochs_[control.target].accept(control)) {
                send_recovery_refusal(frame.from, control.transfer_epoch, RecoveryRefusal::stale_barrier, control.target); return;
            }
            recovery_rebase_ = RecoveryRebase{control.source, control.target, control.transfer_epoch, control.barrier};
            recovery_trace("recovery-rebase-accepted", RecoveryRefusal::none, frame.from, __builtin_LINE());
            return;
        }
        if (control.stage == RecoveryStage::fence && !recovery_incident_) {
            const bool rebased = recovery_rebased_ && recovery_rebased_->source == control.source
                && recovery_rebased_->target == control.target && recovery_rebased_->epoch == control.transfer_epoch;
            if (frame.from != control.source || transport_.self() == control.target || !recovery_log_
                || control.frontier.epoch != recovery_log_->frontier().epoch
                || control.frontier.lineage != recovery_log_->frontier().lineage || recovery_split_ || recovery_rebase_
                || adapter_->completed_tick() > control.barrier || control.barrier > adapter_->completed_tick() + 1024
                || control.barrier >= options_.final_tick_count) {
                send_recovery_refusal(frame.from, control.transfer_epoch, RecoveryRefusal::stale_barrier, control.target); return;
            }
            if (!recovery_epochs_[control.target].accept(control, rebased)) {
                send_recovery_refusal(frame.from, control.transfer_epoch, RecoveryRefusal::stale_barrier, control.target); return;
            }
            recovery_intents_[control.target].reset();
            recovery_rebased_.reset();
            auto incident = make_recovery_incident(control.source, control.target);
            incident->epoch = control.transfer_epoch;
            incident->started = incident->progress = recovery_now_;
            incident->request = {control.frontier, options_.seats[control.target].seat, control.transfer_epoch};
            incident->fresh_base = rebased;
            recovery_incident_ = std::move(incident);
        }
        // The returner's report may overtake the source's fence on the way to a third player: the next one is heard.
        if (control.stage == RecoveryStage::progress && !recovery_incident_) return;
        if (!recovery_incident_ || control.transfer_epoch != recovery_incident_->epoch
            || control.source != recovery_incident_->source || control.target != recovery_incident_->target) {
            recovery_notice(RecoveryRefusal::stale_barrier); return;
        }
        auto& incident = *recovery_incident_;
        // Hot join PR B (G2): the returner's replay position. Advisory: it moves the fence deadline of every participant forward and
        // can never start, change or end anything else.
        if (control.stage == RecoveryStage::progress && !control.barrier) {
            // #11316: the same report during a catch-up round before the fence, to the source only: it moves the 30 s progress deadline
            // and nothing else.
            if (frame.from != incident.target || transport_.self() != incident.source || incident.barrier || !incident.follow_ticks) return;
            if (control.frontier.completed_tick > incident.fence_progress) { incident.fence_progress = control.frontier.completed_tick; incident.progress = recovery_now_; }
            return;
        }
        if (control.stage == RecoveryStage::follow) {
            if (frame.from != incident.source || transport_.self() != incident.target || control.barrier || incident.final_log || incident.expected
                || !incident.initial_ready || incident.follow || !incident.package || !incident.candidate || !incident.candidate->owner
                || control.frontier.completed_tick < incident.package->frontier.completed_tick) { stop_live_recovery(RecoveryRefusal::malformed); return; }
            incident.follow = control; incident.stream.emplace(incident.epoch, options_.recovery_log_bytes); incident.progress = recovery_now_;
            return;
        }
        if (control.stage == RecoveryStage::progress) {
            if (frame.from != incident.target || transport_.self() == incident.target || !incident.barrier || control.barrier != *incident.barrier
                || control.frontier.completed_tick > control.barrier) return;
            if (control.frontier.completed_tick > incident.fence_progress) {
                incident.fence_progress = control.frontier.completed_tick; incident.fence_progress_at = recovery_now_; incident.progress = recovery_now_;
            }
            return;
        }
        if (control.stage == RecoveryStage::staged) {
            if (incident.barrier && (incident.staged_ready || incident.final_log) && frame.from == incident.target && transport_.self() == incident.source) return;
            if (frame.from != incident.target || transport_.self() != incident.source || !incident.package
                || control.frontier != incident.package->frontier || control.sealed_log != core::sha256(incident.sending)) {
                stop_live_recovery(RecoveryRefusal::state_hash); return;
            }
            if (incident.staged_ready) return; // identical staged proof is idempotent
            incident.staged_tick = incident.package->frontier.completed_tick; incident.staged_ready = true; incident.progress = recovery_now_;
            if (!incident.barrier) fence_or_follow(incident); // after the fence's announcement the recovery pass goes on
            return;
        }
        if (control.stage == RecoveryStage::fence) {
            if (frame.from != incident.source || adapter_->completed_tick() > control.barrier
                || (incident.barrier && *incident.barrier != control.barrier)) { stop_live_recovery(RecoveryRefusal::stale_barrier); return; }
            if (control.frontier != incident.request.anchor) { stop_live_recovery(RecoveryRefusal::anchor_hash); return; }
            if (incident.barrier) return;
            incident.barrier = control.barrier; incident.fence_started = recovery_now_;
            incident.final_log = false; incident.expected.reset(); incident.stream.emplace(incident.epoch, options_.recovery_log_bytes);
            return;
        }
        if (!incident.barrier || control.barrier != *incident.barrier
            || control.frontier.completed_tick != control.barrier) { stop_live_recovery(RecoveryRefusal::stale_barrier); return; }
        if (control.stage == RecoveryStage::vote) {
            const auto old = std::find_if(incident.proofs.begin(), incident.proofs.end(), [&](const auto& row) { return row.peer == frame.from; });
            if (old != incident.proofs.end()) {
                if (old->frontier != control.frontier || old->sealed_log != control.sealed_log) stop_live_recovery(RecoveryRefusal::state_hash);
                return;
            }
            incident.proofs.push_back({frame.from, control.frontier, control.sealed_log});
            if (frame.from == incident.source) incident.expected = control;
            incident.progress = recovery_now_; return;
        }
        if (control.stage == RecoveryStage::commit && frame.from == incident.source && incident.expected
            && control.frontier == incident.expected->frontier && control.sealed_log == incident.expected->sealed_log) {
            incident.commit_seen = true; return;
        }
        if ((control.stage == RecoveryStage::published || control.stage == RecoveryStage::release) && incident.expected
            && control.frontier == incident.expected->frontier && control.sealed_log == incident.expected->sealed_log) {
            if (control.stage == RecoveryStage::release && frame.from == incident.source && incident.local_published
                && !(control.removed & (1U << incident.source)) && !(control.removed & (1U << transport_.self()))
                && (static_cast<std::uint32_t>(control.removed) >> options_.seats.size()) == 0) {
                incident.removed = control.removed; incident.release_seen = true;
            }
            else if (control.stage == RecoveryStage::published) {
                if (incident.published.size() != options_.seats.size()) incident.published.resize(options_.seats.size());
                incident.published[frame.from] = true;
            } else { stop_live_recovery(RecoveryRefusal::malformed); return; }
            return;
        }
        stop_live_recovery(RecoveryRefusal::malformed); return;
    }
    // A refusal with no incident is the late copy of a decision already taken here (the source relays its abort to every voter).
    if (!recovery_incident_ && kind == net::gc_recovery_refusal_kind) return;
    if (!recovery_incident_) { recovery_notice(RecoveryRefusal::unavailable); return; }
    auto& incident = *recovery_incident_;
    if (kind == net::gc_recovery_refusal_kind) {
        // #12845: until the package tells the returner who still plays, only the chosen source can refuse its request.
        if (transport_.self() == incident.target && frame.from != incident.source
            && (!incident.package || !incident.package->session_frontier)) return;
        if (frame.frame.size() != 15 || frame.frame[14] > 2) { recovery_notice(RecoveryRefusal::malformed); return; }
        std::uint64_t epoch{};
        for (unsigned i = 0; i < 8; ++i) epoch |= static_cast<std::uint64_t>(frame.frame[1 + i]) << (8U * i);
        if (epoch != incident.epoch) { recovery_notice(RecoveryRefusal::stale_barrier); return; }
        std::uint32_t target{};
        for (unsigned i = 0; i < 4; ++i) target |= static_cast<std::uint32_t>(frame.frame[10 + i]) << (8U * i);
        if (target != incident.target) { recovery_notice(RecoveryRefusal::stale_barrier); return; }
        const auto reason = static_cast<RecoveryRefusal>(frame.frame[9]);
        recovery_trace("recovery-refusal-received", reason, frame.from, __builtin_LINE());
        if (reason == RecoveryRefusal::source_lost) {
            // Hot join PR S (G6): a participant's report that its link to the source is gone, and whether it saw the commit.
            // Evidence for settling together, never an abort by itself; only a non-source participant sends it.
            if (frame.from == incident.source || transport_.self() == incident.source) { recovery_notice(RecoveryRefusal::malformed); return; }
            if (incident.settle.size() != options_.seats.size()) incident.settle.resize(options_.seats.size());
            incident.settle[frame.from] = frame.frame[14] ? 2 : 1;
            return;
        }
        const auto named = net::galactic_recovery_decision(reason) ? reason : RecoveryRefusal::malformed;
        // #10108: handled by the next recovery pass, never here: the abort replaces the session that is delivering this frame.
        if (frame.frame[14] == 2) {
            if (frame.from != incident.source || transport_.self() == incident.source) { recovery_notice(RecoveryRefusal::malformed); return; }
            incident.abort = named; return;
        }
        // #10108: a survivor that cannot go on with a committed return before its release: abort it for everyone.
        if (transport_.self() == incident.source && incident.commit_sent && !incident.release_seen && frame.from != incident.target
            && incident.package && incident.package->session_frontier && frame.from < incident.package->session_frontier->peers.size()
            && !incident.package->session_frontier->peers[frame.from].departed) {
            incident.refused_by_message = true; incident.abort = named; return;
        }
        if (incident.commit_seen || incident.commit_sent || incident.local_published || (frame.frame[14] && frame.from == incident.source && incident.voted)) {
            incident.commit_seen = true;
            if (frame.from != incident.source) incident.removed = static_cast<std::uint8_t>(incident.removed | (1U << frame.from));
            recovery_notice(named); return;
        }
        // Hot join PR S (G1): the source's refusal with no commit behind it releases a peer that already voted.
        if (frame.from == incident.source && !frame.frame[14] && incident.voted && transport_.self() != incident.source) {
            release_uncommitted_recovery(named); return;
        }
        // #11427: a source that is busy with another player's return says nothing about this one: it costs no automatic attempt.
        if ((named == RecoveryRefusal::busy || named == RecoveryRefusal::battle_running) && frame.from == incident.source && transport_.self() == incident.target && recovery_auto_attempts_)
            --recovery_auto_attempts_;
        // The source decides: whichever participant refused, the source's abort goes to every participant, the refuser included (a
        // refuser that already voted holds its fence for exactly this answer). A refusal is one message per player, so one that was
        // sent to a player who stayed alone changes nothing there: that player would leave the fence the others stand at.
        if (frame.from != incident.source && transport_.self() != incident.source && transport_.self() != incident.target
            && transport_.link(incident.source) == net::LinkState::open) {
            recovery_notice(named); return;
        }
        incident.refused_by_message = true;
        stop_live_recovery(named, transport_.self() == incident.source); return;
    }
    if (kind == net::gc_recovery_log_kind) {
        if (transport_.self() != incident.target || frame.from != incident.source || !incident.stream) {
            recovery_notice(RecoveryRefusal::seat_binding); return;
        }
        const auto previous = incident.stream->progress();
        const auto refusal = incident.stream->receive(frame.frame);
        if (refusal != RecoveryRefusal::none) { stop_live_recovery(refusal); return; }
        if (incident.stream->progress() > previous) incident.progress = recovery_now_;
        return;
    }
    if (net::GalacticCheckpointTransfer::handles(frame.frame)) {
        if ((transport_.self() != incident.source && transport_.self() != incident.target)
            || frame.from != (transport_.self() == incident.source ? incident.target : incident.source)) {
            recovery_notice(RecoveryRefusal::seat_binding); return;
        }
        frame.from = transport_.self() == incident.source ? 1U : 0U;
        auto received = incident.transfer.receive_recovery(incident.pair, frame, [this](const net::SaveManifest& manifest,
            std::shared_ptr<const std::vector<std::uint8_t>> checkpoint) { return recovery_restore_poll(manifest, std::move(checkpoint)); }, recovery_now_);
        if (!received) { stop_live_recovery(RecoveryRefusal::restore); return; }
        incident.progress = recovery_now_; return;
    }
    recovery_notice(RecoveryRefusal::malformed);
}
core::Result<bool> recovery_restore_poll(const net::SaveManifest& manifest,
    std::shared_ptr<const std::vector<std::uint8_t>> checkpoint) {
    const auto failure = [](std::string reason) { return core::Result<bool>::failure(make_diagnostic(net::reconnect_errors::log, std::move(reason))); };
    if (!recovery_incident_ || !manifest.recovery || !options_.recovery_offer) return failure("checkpoint_unavailable");
    auto& incident = *recovery_incident_;
    const auto offer = net::encode_setup_offer(*options_.recovery_offer);
    if (!offer || manifest.recovery->proof[3] != core::sha256(offer.value())
        || manifest.recovery->source != options_.seats[incident.source].seat || manifest.recovery->target != local_seat()) return failure("seat_binding");
    incident.checkpoint = std::move(checkpoint);
    if (!incident.stream || !incident.stream->complete()) return core::Result<bool>::success(false);
    if (!incident.worker_started) {
        auto package = net::decode_galactic_recovery_log(incident.stream->bytes(), incident.checkpoint);
        if (!package || package.value().checkpoint.completed_tick != manifest.recovery->initial_tick
            || package.value().checkpoint.state != manifest.recovery->proof[1]
            || package.value().checkpoint_digest != manifest.recovery->proof[0]
            || core::sha256(incident.stream->bytes()) != manifest.recovery->proof[2]
            || package.value().checkpoint.epoch < incident.request.anchor.epoch
            || package.value().checkpoint.lineage != incident.request.anchor.lineage) return failure("anchor_hash");
        incident.package = std::move(package).value();
        recovery_worker_frontier_ = incident.package->frontier;
        const auto refusal = recovery_worker_.start(*incident.package, options_.recovery_restore);
        if (refusal != RecoveryRefusal::none) return failure(std::string(net::galactic_recovery_reason(refusal)));
        incident.worker_started = true;
    }
    auto candidate = recovery_worker_.take(recovery_worker_frontier_);
    if (!candidate) return core::Result<bool>::success(false);
    if (candidate->refusal != RecoveryRefusal::none) return failure(std::string(net::galactic_recovery_reason(candidate->refusal)));
    incident.candidate = std::move(candidate); incident.progress = recovery_now_;
    return core::Result<bool>::success(true);
}

// Hot join PR A: the Rejoin press of a player whose connection was lost. It re-arms the automatic attempts and waits (bounded) for
// the replacement links to the other players; the first open one is asked for the agreed base. A press while an attempt already
// runs is refused as busy: the progress screen shows that attempt.
// Online (hot join PR E): the player's own connection is gone but the match has not given the incident up yet (the room still holds
// the seat and the mesh keeps waiting for it). The Rejoin entry is offered here too: pressing it starts a repair attempt at once
// instead of at the next 30 s cycle, and the match resumes where it stopped when the links are back.
[[nodiscard]] bool online_return_open() const {
    // The host of two holds the game and decides; only the guest has something to return to.
    if (options_.seats.size() == 2 && !guest_of_two()) return false;
    if (!options_.restart_recovery_repair || failed_ || repair_seat_released_ || !session_ || !session_->mesh_running() || session_->host_of_two())
        return false;
    // Down to two: only the host's connection counts; a player who dropped out earlier may be connected and has no match to give.
    if (session_->guest_of_two()) return transport_.link(*session_->other_of_two()) != net::LinkState::open;
    for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
        if (peer != transport_.self() && transport_.link(peer) == net::LinkState::open) return false;
    return true;
}
// Whom this returner may ask. A new person asks the host alone: only the host knows that it was accepted.
[[nodiscard]] bool may_serve_me(const net::PeerIndex peer) const {
    return peer != transport_.self() && (!joining_ || peer == 0) && transport_.link(peer) == net::LinkState::open;
}
void service_rejoin(std::uint64_t now) {
    std::optional<std::promise<RecoveryRefusal>> pressed;
    { const std::lock_guard lock(mutex_); pressed.swap(rejoin_press_); }
    if (pressed && online_return_open()) {
        repair_attempt_pressed_ = true; // a new repair attempt of the links now (PR E); the incident resumes by itself when they open
        pressed->set_value(RecoveryRefusal::none);
        pressed.reset();
    }
    if (pressed) {
        const bool possible = failed_ && recovery_listening_ && !recovery_quarantined_ && !recovery_split_ && !repair_seat_released_ && options_.recovery_restore
            && options_.recovery_offer && recovery_log_ && recovery_log_->checkpoint_anchor().epoch;
        if (rejoin_waiting_ || recovery_incident_ || recovery_worker_.busy()) pressed->set_value(RecoveryRefusal::busy);
        else if (!possible) {
            recovery_notice(recovery_split_ ? RecoveryRefusal::divergent_epoch : RecoveryRefusal::unavailable);
            pressed->set_value(recovery_split_ ? RecoveryRefusal::divergent_epoch : RecoveryRefusal::unavailable);
        } else {
            recovery_auto_attempts_ = 0; recovery_retry_after_ = now;
            repair_attempt_pressed_ = true; // a new repair attempt of the links (PR E): fresh room reattachment, grace over again
            rejoin_waiting_ = std::move(pressed); rejoin_wait_started_ms_ = now; rejoin_started_ms_ = now; rejoin_wanted_ = true;
        }
    }
    if (!rejoin_waiting_) return;
    if (repair_seat_released_) { // the room no longer holds the seat: nothing to wait for (Rejoin screen says so)
        recovery_notice(RecoveryRefusal::unavailable);
        rejoin_waiting_->set_value(RecoveryRefusal::unavailable); rejoin_waiting_.reset(); rejoin_started_ms_ = 0; rejoin_wanted_ = false;
        return;
    }
    constexpr std::uint64_t wait_limit_ms = 60'000;
    for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
        if (!may_serve_me(peer)) continue;
        bool taken = false;
        { const std::lock_guard lock(mutex_);
          if (!recovery_begin_) { recovery_begin_ = RecoveryBegin{peer, std::move(*rejoin_waiting_)}; taken = true; } }
        if (taken) rejoin_waiting_.reset();
        else { rejoin_waiting_->set_value(RecoveryRefusal::busy); rejoin_waiting_.reset(); }
        return;
    }
    if (now < rejoin_wait_started_ms_ || now - rejoin_wait_started_ms_ >= wait_limit_ms) {
        recovery_notice(RecoveryRefusal::unavailable);
        rejoin_waiting_->set_value(RecoveryRefusal::unavailable); rejoin_waiting_.reset(); rejoin_started_ms_ = 0; rejoin_wanted_ = false;
    }
}
// A match of two, or a larger one that is down to two: the host keeps the campaign, so only the guest has anything to return to.
[[nodiscard]] bool guest_of_two() const {
    return options_.seats.size() == 2 ? transport_.self() != 0 : session_ && session_->guest_of_two();
}
// The guest of two online whose connection is gone while the host still holds the game (#11358).
[[nodiscard]] bool waits_for_host() const {
    return guest_of_two() && !failed_ && session_ && session_->mesh_holds_pair() && session_->mesh_running()
        && session_->guest_of_two() && transport_.link(*session_->other_of_two()) != net::LinkState::open;
}
// Not once this peer has voted on a return: the host may have committed it.
[[nodiscard]] bool can_continue_alone() const {
    return !joining_ && guest_of_two() && ((failed_ && recovery_listening_) || waits_for_host()) && !recovery_split_ && session_ && session_->can_continue_alone()
        && !(recovery_incident_ && (recovery_incident_->voted || recovery_incident_->commit_seen || recovery_incident_->local_published
            || recovery_incident_->publication));
}
void service_continue_alone() {
    if (!continue_alone_pressed_.exchange(false, std::memory_order_acq_rel) || !can_continue_alone()) return;
    if (recovery_incident_) stop_live_recovery(RecoveryRefusal::cancelled);
    recovery_worker_.cancel();
    {
        const std::lock_guard lock(mutex_);
        for (auto* press : {&rejoin_press_, &rejoin_waiting_}) if (*press) { (*press)->set_value(RecoveryRefusal::cancelled); press->reset(); }
        if (recovery_begin_) { recovery_begin_->result.set_value(RecoveryRefusal::cancelled); recovery_begin_.reset(); }
    }
    rejoin_wanted_ = false; rejoin_started_ms_ = 0;
    const auto host = session_->other_of_two().value_or(0);
    if (!session_->continue_alone()) return;
    recovery_trace("continue-alone", RecoveryRefusal::divergent_epoch, host, __builtin_LINE());
    recovery_split_ = true;
    if (recovery_log_) recovery_log_->invalidate();
    recovery_refusal_ = "divergent_epoch";
    failed_.reset(); recovery_listening_ = recovery_quarantined_ = false; wait_peers_.clear();
    // Two campaigns share no stream, with a player who dropped out earlier either: that one belongs to the host's.
    if (options_.quarantine_recovery_peer)
        for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) if (peer != transport_.self()) options_.quarantine_recovery_peer(peer);
    const std::lock_guard lock(mutex_);
    const PauseNoticePublication publish_pause(view_, pause_notice_revision_);
    view_.phase = GalacticLanPhase::running; view_.reason = GalacticLanReason::none; view_.diagnostic_code.clear(); view_.message.clear();
    view_.recovery_refusal = recovery_refusal_; view_.recovery_anchor.reset(); view_.recovery_ended = false;
    view_.rejoin = {}; view_.split = true; lost_connection_ = false;
}
// Hot join PR A: what the Rejoin screen reads. Runs once per owner pass; the view mirrors the recovery incident of this peer as
// the returning seat and nothing else.
void publish_rejoin_view(std::uint64_t now) {
    GalacticLanRejoin rejoin;
    rejoin.synced_count = rejoin_synced_count_; rejoin.synced_tick = rejoin_synced_tick_; rejoin.synced_elapsed_ms = rejoin_synced_ms_;
    const auto* incident = recovery_incident_ && recovery_incident_->target == transport_.self() && !recovery_incident_->local_published
        ? recovery_incident_.get() : nullptr;
    if (incident) {
        if (!rejoin_started_ms_) rejoin_started_ms_ = incident->started;
        rejoin.source = incident->source;
        const auto transfer = incident->transfer.view();
        rejoin.received_bytes = transfer.received; rejoin.total_bytes = transfer.total;
        if (!transfer.restoring.empty()) { rejoin.restore_step = transfer.restoring.front().step; rejoin.restore_steps = transfer.restoring.front().steps; }
        rejoin.base_tick = incident->package ? incident->package->checkpoint.completed_tick : 0;
        rejoin.fence_tick = incident->barrier.value_or(0);
        using Stage = GalacticLanRejoinStage;
        if (incident->voted) rejoin.stage = Stage::syncing;
        else if (incident->final_log || incident->barrier) rejoin.stage = Stage::catching_up;
        else if (transfer.restored || incident->initial_ready) rejoin.stage = Stage::catching_up;
        else if (transfer.total != 0 && transfer.received >= transfer.total) rejoin.stage = Stage::restoring;
        else if (transfer.total != 0) rejoin.stage = Stage::receiving;
        else rejoin.stage = Stage::requesting;
    } else if (rejoin_waiting_ || (rejoin_wanted_ && !recovery_quarantined_)) rejoin.stage = GalacticLanRejoinStage::waiting;
    if (rejoin.stage != GalacticLanRejoinStage::none && rejoin_started_ms_ && now >= rejoin_started_ms_) rejoin.elapsed_ms = now - rejoin_started_ms_;
    if (rejoin.stage == GalacticLanRejoinStage::none) rejoin_started_ms_ = 0; // an attempt that ended without a publication
    bool lost = false;
    { const std::lock_guard lock(mutex_); lost = lost_connection_; }
    if (rejoin.stage == GalacticLanRejoinStage::none && lost) {
        const bool capable = options_.recovery_restore && options_.recovery_offer && recovery_log_ && recovery_log_->checkpoint_anchor().epoch;
        if (options_.seats.size() < 3 && !guest_of_two()) rejoin.unavailable = "two_player";
        else if (recovery_quarantined_) rejoin.unavailable = "quarantined";
        else if (repair_seat_released_) rejoin.unavailable = "seat_released";
        else if (recovery_split_) rejoin.unavailable = "divergent";
        else if (!capable) rejoin.unavailable = "no_base";
        else rejoin.offered = failed_ && recovery_listening_;
    } else if (rejoin.stage == GalacticLanRejoinStage::none && online_return_open()) rejoin.offered = true;
    rejoin.retrying = rejoin.stage == GalacticLanRejoinStage::none && repair_network_failed_ && !repair_seat_released_;
    rejoin.can_continue_alone = can_continue_alone();
    if (session_) rejoin.holder = session_->other_of_two().value_or(0);
    if (waits_for_host())
        if (const auto wait = session_->mesh_wait_status()) rejoin.host_waits = wait->elapsed < galactic_lan_drop_wait;
    const std::lock_guard lock(mutex_);
    view_.rejoin = std::move(rejoin);
}

// Hot join PR S (G6): the source is lost while this peer waits for its decision. A commit may have reached somebody, so the
// participants ask each other: every one still reachable says whether it saw a commit. When all of them say no, nobody can have
// published and they all drop the attempt together; one yes, or one silent participant (its own link to the source may still be
// open), leaves the existing deadline in charge. Returns true when this call ended the incident.
bool service_source_lost() {
    auto& incident = *recovery_incident_;
    if (transport_.self() == incident.source || !incident.barrier || incident.local_published || incident.publication) return false;
    if (transport_.link(incident.source) == net::LinkState::open) { incident.source_closed_passes = 0; return false; }
    // A commit sent before the close is already in this peer's queue: read it through one more pass before saying "none seen".
    if (++incident.source_closed_passes < 2) return false;
    if (incident.settle.size() != options_.seats.size()) incident.settle.resize(options_.seats.size());
    std::vector<net::PeerIndex> asked;
    const auto frontier = transport_.self() == incident.target ? core::Result<net::RecoverySessionFrontier>::failure(
        make_diagnostic(net::reconnect_errors::unavailable, "returner")) : session_->recovery_frontier();
    for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
        if (peer == transport_.self() || peer == incident.source || transport_.link(peer) != net::LinkState::open) continue;
        // A seat that left the transaction earlier is no voter and does not answer.
        if (peer != incident.target && frontier && peer < frontier.value().peers.size() && frontier.value().peers[peer].departed) continue;
        asked.push_back(peer);
    }
    if (!incident.settle_sent) {
        incident.settle_sent = true;
        for (const auto peer : asked) send_recovery_refusal(peer, incident.epoch, RecoveryRefusal::source_lost);
    }
    if (incident.commit_seen || incident.commit_sent) return false;
    for (const auto peer : asked) if (incident.settle[peer] != 1) return false;
    release_uncommitted_recovery(RecoveryRefusal::source_lost);
    return true;
}

// Hot join PR B: takes the announced base at its tick. The recovery gate holds the simulation at that tick; the capture is the
// agreed-save capture of the live game (the same bytes a save barrier gives), kept in memory as the recovery base, and nothing is
// written. The live game's history is not moved: not every survivor may get here (a lost announcement, a refusal, two sources), and
// the history is part of what later saves and votes compare. Every survivor that takes it stands on the same completed tick, so
// the base anchors (tick, state) are equal and the votes of the later fence compare them.
void service_recovery_rebase(platform::LiveGameStepContext& context) {
    if (!recovery_rebase_) return;
    const auto rebase = *recovery_rebase_;
    const auto settle = [&](RecoveryRefusal reason) {
        recovery_rebase_.reset();
        recovery_trace("recovery-rebase-refused", reason, rebase.source, __builtin_LINE());
        if (transport_.self() != rebase.source) { send_recovery_refusal(rebase.source, rebase.epoch, reason, rebase.target); return; }
        if (recovery_incident_ && recovery_incident_->epoch == rebase.epoch && recovery_incident_->target == rebase.target) stop_live_recovery(reason);
    };
    if (failed_ || recovery_quarantined_ || recovery_split_ || !recovery_log_ || !adapter_) return settle(RecoveryRefusal::unavailable);
    const auto tick = adapter_->completed_tick();
    if (tick < rebase.tick) {
        // #10113: a diagnosed desync freezes every peer at one tick, so the announced one is not reached any more: the base is taken
        // where the match stands. The diverged peer takes none, its state is not the campaign's.
        if (!monitor_->ready_for_resync()) return;
        if (monitor_->checkpoint_recovery_source()) return settle(RecoveryRefusal::state_hash);
    }
    if (tick > rebase.tick || &adapter_->game() != &context.game) return settle(RecoveryRefusal::stale_barrier);
    // A battle came up since a new person's base was announced. Every player sees that at this same tick, so nobody takes the base and
    // nobody has to be told. The host lets the attempt go as soon as it sees the battle, which may be only here.
    if (new_person_returns(rebase.target) && battle_unsettled()) {
        recovery_rebase_.reset();
        recovery_trace("recovery-rebase-dropped", RecoveryRefusal::battle_running, rebase.source, __builtin_LINE());
        if (recovery_incident_ && recovery_incident_->epoch == rebase.epoch && recovery_incident_->target == rebase.target) stop_live_recovery(RecoveryRefusal::battle_running);
        return;
    }
    auto* game = &context.game;
    if (!game->retain_network_resume_state(adapter_->checkpoint_network_state())) return settle(RecoveryRefusal::restore);
    auto captured = checkpoint::capture_game_agreement(*game, checkpoint::game_identities(game->galaxy().setup()));
    if (!captured) return settle(RecoveryRefusal::restore);
    auto shared = std::make_shared<const std::vector<std::uint8_t>>(std::move(captured.value().bytes));
    retain_recovery_checkpoint(shared, BaseOrigin::rejoin);
    if (recovery_log_->checkpoint_anchor().completed_tick != tick || recovery_log_->frontier().completed_tick != tick) return settle(RecoveryRefusal::restore);
    recovery_rebase_.reset(); recovery_rebased_ = rebase;
    recovery_trace("recovery-rebase-taken", RecoveryRefusal::none, rebase.source, __builtin_LINE());
    if (transport_.self() == rebase.source && recovery_incident_ && recovery_incident_->epoch == rebase.epoch && recovery_incident_->base_wait) {
        const auto served = serve_recovery_base(*recovery_incident_);
        if (served != RecoveryRefusal::none) stop_live_recovery(served);
    }
}

void service_live_recovery(platform::LiveGameStepContext& context, std::uint64_t now) {
    recovery_now_ = now;
    service_rejoin(now);
    service_recovery_rebase(context);
    if (!recovery_incident_ && recovery_worker_.busy()) static_cast<void>(recovery_worker_.take(recovery_worker_frontier_));
    if (recovery_listening_ && options_.recovery_restore && !recovery_quarantined_ && !recovery_incident_ && !recovery_worker_.busy()) {
        for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
            if (!may_serve_me(peer)) continue;
            const auto edge = transport_.edge_identity(peer);
            if (recovery_seen_edges_.size() != options_.seats.size()) recovery_seen_edges_.resize(options_.seats.size());
            if (edge && edge != recovery_seen_edges_[peer]) recovery_auto_attempts_ = 0;
            if (edge && recovery_auto_attempts_ < 8 && now >= recovery_retry_after_) {
                recovery_seen_edges_[peer] = edge; ++recovery_auto_attempts_; recovery_retry_after_ = now + 3000;
                static_cast<void>(request_recovery(peer)); break;
            }
        }
    }
    // A pressed Rejoin asks again by itself when an attempt ends (a save after the final log, for one), also where the transport names
    // no connection edges; the automatic attempts above and this one share the same bounded count and pause.
    // A busy source costs none of that count.
    if (rejoin_wanted_ && !rejoin_waiting_ && !recovery_incident_ && !recovery_worker_.busy() && !recovery_quarantined_
        && !recovery_split_ && now >= recovery_retry_after_) {
        if (recovery_auto_attempts_ >= 8) rejoin_wanted_ = false;
        else for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
            if (!may_serve_me(peer)) continue;
            ++recovery_auto_attempts_; recovery_retry_after_ = now + 3000;
            static_cast<void>(request_recovery(peer)); break;
        }
    }
    // #11422: a survivor holding a fence cannot ask for its own repair. At a diagnosed freeze nobody can
    // reach a later fence to vote. Each survivor drops it here, and the source tells everyone (including
    // the returner, whose old game cannot diagnose this freeze) to retry.
    if (recovery_incident_ && transport_.self() != recovery_incident_->target && recovery_incident_->barrier
        && adapter_->completed_tick() < *recovery_incident_->barrier && !recovery_incident_->voted
        && recovery_incident_->proofs.empty() && monitor_ && monitor_->ready_for_resync())
        stop_live_recovery(RecoveryRefusal::busy, transport_.self() == recovery_incident_->source);
    // #11427: this source is the diverged player itself.
    if (recovery_incident_ && monitor_ && monitor_->checkpoint_recovery_source() && rejoin_yields_to(transport_.self()))
        stop_live_recovery(RecoveryRefusal::busy);
    if (options_.recovery_restore && !recovery_incident_ && !recovery_worker_.busy() && now >= recovery_retry_after_
        && recovery_auto_attempts_ < 8 && monitor_) {
        if (const auto source = monitor_->checkpoint_recovery_source()) {
            ++recovery_auto_attempts_; recovery_retry_after_ = now + 3000;
            static_cast<void>(request_recovery(*source));
        }
    }
    std::optional<RecoveryBegin> begin;
    { const std::lock_guard lock(mutex_); begin.swap(recovery_begin_); }
    if (begin) {
        const auto refuse = [&](RecoveryRefusal reason) { recovery_notice(reason); recovery_trace("recovery-begin-refused", reason, begin->source, __builtin_LINE()); begin->result.set_value(reason); };
        if (recovery_incident_ || recovery_worker_.busy()) refuse(RecoveryRefusal::busy);
        else if (!options_.recovery_offer || !options_.recovery_restore || !recovery_log_ || !recovery_log_->checkpoint_anchor().epoch)
            refuse(RecoveryRefusal::unavailable);
        else if (begin->source >= options_.seats.size() || begin->source == transport_.self()) refuse(RecoveryRefusal::seat_binding);
        else if (recovery_split_) refuse(RecoveryRefusal::divergent_epoch);
        else {
            auto incident = make_recovery_incident(begin->source, transport_.self());
            incident->epoch = ++recovery_request_epoch_;
            incident->started = incident->progress = now;
            incident->request = {recovery_log_->checkpoint_anchor(), local_seat(), incident->epoch};
            incident->stream.emplace(incident->epoch, options_.recovery_log_bytes);
            incident->result.emplace(std::move(begin->result));
            const auto encoded = net::encode_galactic_recovery_request(incident->request);
            recovery_trace("recovery-begin", RecoveryRefusal::none, begin->source, __builtin_LINE());
            recovery_retry_after_ = std::max(recovery_retry_after_, now + 3000);
            recovery_incident_ = std::move(incident);
            if (!encoded) stop_live_recovery(RecoveryRefusal::malformed);
        }
    }
    if (!recovery_incident_) return;
    if (recovery_incident_->abort != RecoveryRefusal::none) { finish_aborted_recovery(); return; }
    if (service_source_lost()) return;
    auto& incident = *recovery_incident_;
    // #11316: the returner's private restore is work, not silence. A big mod's campaign takes longer to rebuild than the 30 s progress
    // deadline, so the deadline runs from the end of the rebuild and then from the last replayed tick; a replay that stands still is
    // still cut after 30 s, and a rebuild that never ends after 10 minutes. The source needs nothing here: the transfer's restore
    // heartbeat (every 2 s) moves its progress.
    if (transport_.self() == incident.target && incident.worker_started && !incident.candidate && !incident.initial_ready) {
        if (!incident.restore_began) incident.restore_began = now;
        if (now - incident.restore_began >= recovery_restore_limit_ms) { stop_live_recovery(RecoveryRefusal::stale_barrier); return; }
        const auto replayed = recovery_worker_.progress();
        if (recovery_worker_.restoring() || replayed > incident.restore_progress) incident.progress = now;
        incident.restore_progress = replayed;
    }
    // Hot join PR S (G1): a voted survivor leaves the decision to the source while it can still reach it; with equal deadlines a slow
    // returner would make every voted survivor quarantine just before the answer that releases it. It applies only while the source
    // link is open (a lost source is the settling case) and not after a commit; the returner has nothing to lose.
    const bool awaits_source = incident.voted && transport_.self() != incident.source && transport_.self() != incident.target
        && !incident.commit_seen && !incident.local_published && transport_.link(incident.source) == net::LinkState::open;
    const std::uint64_t fence_grace = awaits_source ? options_.completeness_timeout_ms / 2 : 0;
    // Hot join PR B (G2): the fence deadline runs from the returner's last replay progress (every holder hears it), not from the fence
    // alone, so a long catch-up that keeps moving is not cut at a fixed 30 s; four times the timeout from the fence is the cap.
    // A voted survivor that waits for the source may not hear the returner at all, so it waits for that cap (plus its share of the
    // timeout): the source, whose fence started earlier, has decided by then.
    const auto fence_clock = std::max(incident.fence_started, incident.fence_progress_at);
    const bool capped = incident.barrier && now - incident.fence_started >= 4 * options_.completeness_timeout_ms + fence_grace;
    // After the commit everybody only has to take the new core. Reports of progress count no more, whoever returns: one timeout from the
    // commit is all the match still waits. The source decides; everybody else waits half a timeout longer for its release or its abort.
    if (!incident.committed_at && (incident.commit_seen || incident.commit_sent || incident.local_published)) incident.committed_at = now;
    const std::uint64_t last_step_ms = options_.completeness_timeout_ms + (transport_.self() == incident.source ? 0 : options_.completeness_timeout_ms / 2);
    const bool expired = incident.committed_at ? now - std::min(now, *incident.committed_at) >= last_step_ms
        : now < incident.progress || now - incident.started >= recovery_whole_limit_ms
        || (awaits_source ? capped : now - incident.progress >= 30'000
            || (incident.barrier && (now - fence_clock >= options_.completeness_timeout_ms || capped)));
    if (incident.publication_failed) { // the source's abort ends this; without one, keep the core that runs
        if (expired) release_uncommitted_recovery(RecoveryRefusal::stale_barrier);
        return;
    }
    // #10108: only the returner may lose by a return that is not finished. A player who stayed and is still connected may lack a vote that
    // reached the source alone, so it is not left out: the source ends the attempt, and everybody goes back to the game they ran.
    if (expired && incident.committed_at && transport_.self() == incident.source && !incident.publication && survivor_not_published(incident)) {
        incident.abort = RecoveryRefusal::stale_barrier; finish_aborted_recovery(); return;
    }
    if (expired && !incident.local_published && !incident.publication) {
        if (incident.voted && transport_.self() != incident.source) quarantine_live_recovery(RecoveryRefusal::stale_barrier);
        else stop_live_recovery(RecoveryRefusal::stale_barrier);
        return;
    }
    if (recovery_split_) { stop_live_recovery(RecoveryRefusal::divergent_epoch); return; }
    if (battle_stops_new_person(incident) || hold_stops_new_person(incident)) return;
    if (incident.base_wait) return; // the fresh base is taken at its tick, then served
    if (drop_stops_new_person(incident)) return;
    if (transport_.self() == incident.target && !incident.request_sent && transport_.link(incident.source) == net::LinkState::open) {
        const auto encoded = net::encode_galactic_recovery_request(incident.request);
        announce_recovery_intent(incident);
        if (!encoded || !transport_.send(incident.source, encoded.value())) { stop_live_recovery(RecoveryRefusal::unavailable); return; }
        incident.request_sent = true;
    }
    if (incident.publication) {
        if (incident.publication->wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        const auto refusal = incident.publication->get();
        if (refusal != RecoveryRefusal::none) {
            // #10108: only the returner may end because a return cannot be published.
            if (transport_.self() == incident.target) { quarantine_live_recovery(refusal); return; }
            incident.publication.reset();
            if (transport_.self() == incident.source) { incident.abort = refusal; finish_aborted_recovery(); return; }
            incident.publication_failed = true;
            recovery_notice(refusal);
            recovery_trace("recovery-publication-failed", refusal, incident.source, __builtin_LINE());
            send_recovery_refusal(incident.source, incident.epoch, refusal);
            return;
        }
        incident.publication.reset(); incident.local_published = true;
        incident.published.resize(options_.seats.size()); incident.published[transport_.self()] = true;
        auto published = *incident.expected; published.stage = RecoveryStage::published;
        if (!recovery_send_control(published, true)) { stop_live_recovery(RecoveryRefusal::unavailable); return; }
    }
    if (incident.local_published) {
        if (transport_.self() == incident.source) {
            for (std::size_t peer = 0; peer < options_.seats.size(); ++peer) {
                if (peer == incident.source) continue;
                // #11472: a player who departed earlier takes no part in this return and may still come back. Online a closed pair
                // never opens again, so it must not be closed here.
                if (peer != incident.target && incident.package->session_frontier->peers[peer].departed) continue;
                if (transport_.link(static_cast<net::PeerIndex>(peer)) == net::LinkState::closed
                    || ((expired || (peer == incident.target && new_person_gone(incident))) && (incident.published.size() <= peer || !incident.published[peer])))
                    incident.removed = static_cast<std::uint8_t>(incident.removed | (1U << peer));
            }
        } else if (expired && !incident.release_seen) { quarantine_live_recovery(RecoveryRefusal::stale_barrier); return; }
        bool all = true;
        for (std::size_t peer = 0; peer < options_.seats.size(); ++peer)
            if (!(incident.removed & (1U << peer)) && (peer == incident.target || !incident.package->session_frontier->peers[peer].departed)
                && (incident.published.size() <= peer || !incident.published[peer])) all = false;
        if (all && transport_.self() == incident.source && !incident.release_seen && (expired || !release_waits_for_a_link(incident)))
            release_recovery(incident);
        if (incident.release_seen) {
            for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
                if ((incident.removed & (1U << peer)) && options_.quarantine_recovery_peer) options_.quarantine_recovery_peer(peer);
            if (incident.result) incident.result->set_value(RecoveryRefusal::none);
            const auto returned = incident.target;
            newcomer_lost_after_commit(incident);
            // For a player who was away, and a new person others came in before: which seats nobody plays, as the return agreed it.
            std::vector<bool> departed;
            if (returned == transport_.self())
                for (const auto& peer : incident.package->session_frontier->peers) departed.push_back(peer.departed);
            recovery_incident_.reset();
            recovery_rollback_.reset(); // released: the core before the return is no longer needed
            seat_plays_again(returned);
            for (net::PeerIndex peer = 0; peer < departed.size(); ++peer) settle_missed_person(peer, departed[peer]);
        }
        return;
    }
    if (transport_.self() == incident.source || transport_.self() == incident.target) {
        if (!incident.transfer.pump(incident.pair, now)) { stop_live_recovery(RecoveryRefusal::restore); return; }
    }
    if (transport_.self() == incident.target && incident.transfer.view().restored && !incident.initial_ready) {
        if (waits_for_new_links(incident, now)) return;
        if (!incident.package || !incident.candidate) { stop_live_recovery(RecoveryRefusal::restore); return; }
        const auto encoded = net::encode_galactic_recovery_log(*incident.package);
        if (!encoded) { stop_live_recovery(RecoveryRefusal::malformed); return; }
        net::GalacticRecoveryControl staged{incident.epoch, 0, incident.source, incident.target,
            RecoveryStage::staged, incident.package->frontier, core::sha256(encoded.value())};
        if (!recovery_send_control(staged, false)) { stop_live_recovery(RecoveryRefusal::unavailable); return; }
        incident.initial_ready = true;
    }
    if (transport_.self() == incident.source && incident.staged_ready && !incident.barrier) { fence_or_follow(incident); if (!recovery_incident_) return; }
    if (transport_.self() == incident.target && !service_follow_round(incident, now)) return;
    // The match plays the margin up to the fence: the returner goes on replaying what is played meanwhile, so that little is left there.
    if (transport_.self() == incident.source && incident.staged_ready && incident.barrier && adapter_->completed_tick() < *incident.barrier
        && (adapter_->completed_tick() >= *incident.staged_tick + net::GalacticCatchUpJudge::smallest_round_ticks || !incident.bases.empty())) {
        send_follow_round(incident);
        if (!recovery_incident_) return;
    }
    // The final log is made at the barrier; the source makes it when the returner has finished the round it was in.
    if (incident.barrier && transport_.self() != incident.target && !incident.final_log
        && adapter_->completed_tick() == *incident.barrier && (transport_.self() != incident.source || incident.staged_ready)) {
        const auto refusal = recovery_snapshot(incident, true);
        if (refusal != RecoveryRefusal::none && refusal != RecoveryRefusal::busy) { stop_live_recovery(refusal); return; }
        if (refusal == RecoveryRefusal::none) {
            incident.final_log = true;
            if (transport_.self() == incident.source) {
                // Hot join PR B (G7): only the ticks after the returner's staged frontier travel, on the base it restored.
                if (const auto prepared = prepare_recovery_delta(incident); prepared != RecoveryRefusal::none) { stop_live_recovery(prepared); return; }
                incident.expected = net::GalacticRecoveryControl{incident.epoch, *incident.barrier, incident.source, incident.target,
                    RecoveryStage::vote, incident.package->frontier, core::sha256(incident.sending)};
            }
        }
    }
    if (transport_.self() == incident.source && !incident.sending.empty() && (!incident.barrier || incident.final_log || !incident.staged_ready)) {
        // Only four bounded log chunks enter transport queues per owner call.
        const auto& stream = incident.wire.empty() ? incident.sending : incident.wire;
        for (unsigned count = 0; count < 4 && incident.sent < stream.size(); ++count) {
            auto chunk = net::GalacticRecoveryStream::chunk(incident.epoch, stream, incident.sent);
            if (!chunk || !transport_.send(incident.target, chunk.value())) { stop_live_recovery(RecoveryRefusal::unavailable); return; }
            incident.sent += std::min(net::save_chunk_bytes, stream.size() - incident.sent);
        }
    }
    if (transport_.self() == incident.target && incident.barrier && incident.expected && !incident.final_log && !incident.follow
        && incident.stream && incident.stream->complete()) {
        if (!start_catch_up(incident, incident.expected->frontier, incident.expected->sealed_log)) return;
        incident.final_log = true;
    }
    if (transport_.self() == incident.target && incident.final_log && !incident.candidate && incident.barrier && incident.expected) {
        // Hot join PR B (G2): the replay position keeps this peer's own deadline and every survivor's fence deadline moving.
        const auto replayed = recovery_worker_.progress();
        if (replayed > incident.fence_progress) { incident.fence_progress = replayed; incident.fence_progress_at = now; incident.progress = now; }
        if (replayed > incident.progress_sent && (!incident.progress_sent_at || now - incident.progress_sent_at >= 250)) {
            incident.progress_sent = replayed; incident.progress_sent_at = now;
            auto report = net::GalacticRecoveryControl{incident.epoch, *incident.barrier, incident.source, incident.target,
                RecoveryStage::progress, incident.expected->frontier, {}};
            report.frontier.completed_tick = std::min(replayed, *incident.barrier);
            static_cast<void>(recovery_send_control(report, true));
        }
    }
    if (transport_.self() == incident.target && incident.final_log && !incident.candidate) {
        auto candidate = recovery_worker_.take(recovery_worker_frontier_);
        if (candidate && !accept_catch_up(incident, std::move(*candidate))) return;
    }
    const bool can_vote = incident.final_log && incident.expected && incident.package
        && (transport_.self() != incident.target || (incident.candidate && incident.candidate->owner));
    if (can_vote && !incident.voted) {
        if (transport_.self() == incident.target && !return_table_agreed(incident)) { stop_live_recovery(RecoveryRefusal::busy); return; }
        const auto encoded = net::encode_galactic_recovery_log(*incident.package);
        if (!encoded || core::sha256(encoded.value()) != incident.expected->sealed_log
            || incident.package->frontier != incident.expected->frontier) { stop_live_recovery(RecoveryRefusal::state_hash); return; }
        // WGS-P12: nobody is admitted while a battle is chosen, fought or returned. Every game here is the same, so the source answers for
        // all of them, before it votes: after the commit there would be no way back.
        if (transport_.self() == incident.source && !knows_seat(context.game, incident.target) && !seat_admission(context.game, incident.target)) {
            stop_live_recovery(battle_unsettled() ? RecoveryRefusal::battle_running : RecoveryRefusal::busy); return;
        }
        auto vote = *incident.expected; vote.stage = RecoveryStage::vote;
        incident.proofs.push_back({transport_.self(), vote.frontier, vote.sealed_log});
        // The first successful pair send can authorize a source commit even if
        // a later send fails. Latch uncertainty before attempting any send.
        incident.voted = true;
        if (!recovery_send_control(vote, true)) { stop_live_recovery(RecoveryRefusal::unavailable); return; }
        incident.progress = now;
    }
    if (!can_vote || !incident.voted || !incident.package->session_frontier) return;
    std::vector<bool> proved(options_.seats.size());
    for (const auto& proof : incident.proofs) {
        if (proof.peer >= proved.size() || proved[proof.peer] || proof.frontier != incident.expected->frontier
            || proof.sealed_log != incident.expected->sealed_log) { stop_live_recovery(RecoveryRefusal::state_hash); return; }
        proved[proof.peer] = true;
    }
    for (std::size_t peer = 0; peer < proved.size(); ++peer) {
        const bool active = peer == incident.target || !incident.package->session_frontier->peers[peer].departed;
        if (proved[peer] && !active) { stop_live_recovery(RecoveryRefusal::seat_binding); return; }
        if (active && !proved[peer]) return;
    }
    if (transport_.self() == incident.source && !incident.commit_sent) {
        auto commit = *incident.expected; commit.stage = RecoveryStage::commit;
        incident.commit_sent = incident.commit_seen = true;
        if (!recovery_send_control(commit, true)) recovery_notice(RecoveryRefusal::unavailable);
    }
    if (!incident.commit_seen) return;
    if (transport_.self() == incident.target && !take_return_rows(incident)) { quarantine_live_recovery(RecoveryRefusal::restore); return; }
    std::optional<net::SeatInput> rejoin;
    const auto& target = incident.package->session_frontier->peers[incident.target];
    const bool preserve = transport_.self() != incident.target;
    const auto& frontier_game = preserve ? static_cast<const campaign::GameSession&>(context.game)
        : static_cast<const net::GalacticSessionAdapter&>(*incident.candidate->owner).game();
    if (!knows_seat(frontier_game, incident.target)) {
        auto admission = seat_admission(frontier_game, incident.target);
        if (!admission) { stop_live_recovery(RecoveryRefusal::seat_binding); return; }
        rejoin = std::move(admission).value();
    } else if (target.departed) {
        if (target.producer_sequence && *target.producer_sequence == std::numeric_limits<std::uint64_t>::max()) {
            stop_live_recovery(RecoveryRefusal::limit); return;
        }
        sim::SeatCommandKey key{*incident.barrier, options_.seats[incident.target].seat,
            target.producer_sequence ? *target.producer_sequence + 1 : 0};
        auto bytes = net::encode_galactic_input(key, galactic::SeatRejoin{});
        if (!bytes) { stop_live_recovery(RecoveryRefusal::malformed); return; }
        rejoin = net::SeatInput{key, std::move(bytes).value()};
    }
    net::GalacticRecoveryWorker::Result candidate;
    if (preserve) {
        candidate.frontier = incident.package->frontier;
        candidate.owner = std::make_unique<net::GalacticSessionAdapter>(context.game, context.executor,
            net::GalacticAdapterOptions{options_.clock_policy, true, net::GalacticDeparturePolicy::configured_fallback,
                options_.seats.front().seat});
        auto* adapter = static_cast<net::GalacticSessionAdapter*>(candidate.owner.get());
        if (!adapter->restore_network_state(adapter_->checkpoint_network_state())) { stop_live_recovery(RecoveryRefusal::restore); return; }
    } else candidate = std::move(*incident.candidate);
    RecoveryPublication publication{*incident.package, std::move(candidate), incident.proofs, std::move(rejoin), {}, preserve};
    auto result = publication.result.get_future();
    bool busy = false;
    {
        const std::lock_guard lock(mutex_);
        if (recovery_publication_) busy = true;
        else recovery_publication_ = std::move(publication);
    }
    if (busy) { stop_live_recovery(RecoveryRefusal::busy); return; }
    incident.publication = std::move(result);
}
