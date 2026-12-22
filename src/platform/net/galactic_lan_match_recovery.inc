// Included inside GalacticLanMatch::State; all methods run on the live I/O owner.
using RecoveryRefusal = net::GalacticRecoveryRefusal;
using RecoveryStage = net::GalacticRecoveryStage;
struct RecoveryBegin {
    net::PeerIndex source{};
    std::promise<RecoveryRefusal> result;
};
class RecoveryPair final : public net::MessageTransport {
public:
    RecoveryPair(net::MessageTransport& raw, net::PeerIndex source, net::PeerIndex target)
        : raw_(raw), source_(source), target_(target) {}
    core::Result<void> send(net::PeerIndex to, std::span<const std::uint8_t> bytes) override {
        return raw_.send(to == 0 ? source_ : target_, bytes);
    }
    std::optional<net::Received> poll() override { return {}; }
    net::LinkState link(net::PeerIndex peer) const override { return raw_.link(peer == 0 ? source_ : target_); }
    net::PeerIndex self() const override { return raw_.self() == source_ ? 0U : 1U; }
    std::uint32_t peer_count() const override { return 2; }
private:
    net::MessageTransport& raw_;
    net::PeerIndex source_{}, target_{};
};
struct RecoveryIncident {
    net::PeerIndex source{}, target{};
    std::uint64_t epoch{}, started{}, progress{}, fence_started{};
    net::GalacticRecoveryRequest request;
    std::optional<std::uint64_t> barrier;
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
    net::GalacticRecoveryAnchor served_base;
    std::optional<std::uint64_t> staged_tick;
    std::vector<std::uint8_t> wire;
    std::uint64_t fence_progress{}, fence_progress_at{}, progress_sent{}, progress_sent_at{};
    // #10108: why the committed return is being aborted, and that this survivor could not publish and waits for that abort.
    RecoveryRefusal abort{RecoveryRefusal::none};
    bool publication_failed{};
};
// Hot join PR B: a fresh recovery base announced for one agreed tick. Every survivor (the source included) takes it at that tick, held
// there by the recovery gate; it is a recovery control, never a command, so no save file, command table or replay changes.
struct RecoveryRebase { net::PeerIndex source{}, target{}; std::uint64_t epoch{}, tick{}; };
std::optional<RecoveryRebase> recovery_rebase_;
// The attempt (epoch, returner) whose base this survivor took; its fence may open the incident without a newer epoch.
std::optional<std::pair<std::uint64_t, net::PeerIndex>> recovery_rebased_;
std::optional<RecoveryBegin> recovery_begin_;
std::unique_ptr<RecoveryIncident> recovery_incident_;
net::GalacticRecoveryWorker recovery_worker_;
net::GalacticRecoveryAnchor recovery_worker_frontier_;
std::vector<std::uint64_t> recovery_high_epochs_, recovery_seen_edges_;
std::uint64_t recovery_request_epoch_{}, recovery_now_{}, recovery_retry_after_{};
    unsigned recovery_auto_attempts_{};

void attach_recovery_receiver() {
    session_->set_galactic_recovery_handler([this](net::Received frame) { receive_live_recovery(std::move(frame)); });
    session_->set_galactic_recovery_gate([this] {
        return !recovery_quarantined_ && (!recovery_incident_ || !recovery_incident_->barrier
            || adapter_->completed_tick() < *recovery_incident_->barrier)
            && (!recovery_rebase_ || adapter_->completed_tick() < recovery_rebase_->tick);
    });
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
    if (incident->result) incident->result->set_value(reason);
}
// Hot join PR S (G1): the source's abort before any commit is the decision for everyone. A peer that already voted drops its
// candidate and fence at once; nothing was committed, so nobody leaves the match.
void release_uncommitted_recovery(RecoveryRefusal reason, unsigned site = __builtin_LINE()) {
    recovery_notice(reason);
    recovery_trace("recovery-release", reason, transport_.self(), site);
    recovery_worker_.cancel();
    auto incident = std::move(recovery_incident_);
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
        const auto seat = view_.removed_by_host[retired_++];
        recovery_quit_seats_.push_back(seat);
        const auto peer = peer_of(seat);
        if (!peer || *peer == transport_.self()) continue;
        if (recovery_rebase_ && recovery_rebase_->target == *peer) recovery_rebase_.reset();
        if (recovery_incident_ && recovery_incident_->target == *peer && !recovery_incident_->commit_seen
            && !recovery_incident_->commit_sent && !recovery_incident_->local_published) {
            if (transport_.self() == recovery_incident_->source)
                send_recovery_refusal(*peer, recovery_incident_->epoch, RecoveryRefusal::seat_binding);
            release_uncommitted_recovery(RecoveryRefusal::seat_binding);
        }
        if (options_.quarantine_recovery_peer) options_.quarantine_recovery_peer(*peer);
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
    restore_recovery_rollback();
    release_uncommitted_recovery(reason, site);
}
bool recovery_send_control(const net::GalacticRecoveryControl& control, bool all) {
    const auto bytes = net::encode_galactic_recovery_control(control);
    if (!bytes) return false;
    bool success = true;
    for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
        if (peer == transport_.self() || (!all && peer != control.source)
            || (control.stage == RecoveryStage::release && (control.removed & (1U << peer)))) continue;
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
RecoveryRefusal recovery_snapshot(RecoveryIncident& incident) {
    if (recovery_split_ || !recovery_log_) return recovery_split_ ? RecoveryRefusal::divergent_epoch : RecoveryRefusal::unavailable;
    net::GalacticRecoveryPackage package;
    auto refusal = recovery_log_->package(incident.target, incident.request, package);
    if (refusal != RecoveryRefusal::none) return refusal;
    auto frontier = session_->recovery_frontier();
    if (!frontier) return RecoveryRefusal::busy;
    if (frontier.value().split) return RecoveryRefusal::divergent_epoch;
    package.session_frontier = std::move(frontier).value();
    if (incident.barrier) {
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
// Hot join PR B: serves the base the log holds now: the package, the checkpoint transfer and the manifest the returner restores from.
RecoveryRefusal serve_recovery_base(RecoveryIncident& incident) {
    const auto refusal = recovery_snapshot(incident);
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
    RecoveryPair pair(transport_, incident.source, incident.target);
    const auto selected = incident.transfer.select(pair, std::move(manifest), incident.package->bytes,
        [](const auto&, auto) { return core::Result<void>::success(); }, recovery_now_);
    if (!selected) return RecoveryRefusal::restore;
    incident.served_base = incident.package->checkpoint; incident.base_wait = false; incident.progress = recovery_now_;
    recovery_trace("recovery-serve", RecoveryRefusal::none, incident.target, __builtin_LINE());
    return RecoveryRefusal::none;
}
// Hot join PR B: a returner whose seat departed while the match plays on is served a fresh base. The source names one tick ahead of
// every survivor (the fence's own margin), tells the other survivors, and takes the base itself at that tick; the serving starts
// then. No fresh base is taken for a stalled or diagnosed returner (the match is not advancing to the tick), near the end of the
// campaign, or while another base is announced. `announced` is set when this call started one.
RecoveryRefusal plan_recovery_rebase(RecoveryIncident& incident, bool& announced) {
    announced = false;
    if (recovery_split_ || !recovery_log_) return recovery_split_ ? RecoveryRefusal::divergent_epoch : RecoveryRefusal::unavailable;
    auto frontier = session_->recovery_frontier();
    if (!frontier) return RecoveryRefusal::busy;
    if (frontier.value().split) return RecoveryRefusal::divergent_epoch;
    const auto& peers = frontier.value().peers;
    if (incident.target >= peers.size() || !peers[incident.target].departed || monitor_->frozen()) return RecoveryRefusal::none;
    const auto tick = adapter_->completed_tick() + 64 + frontier.value().input_delay;
    if (tick >= options_.final_tick_count) return RecoveryRefusal::none;
    if (recovery_rebase_) return RecoveryRefusal::busy;
    // The request itself must be one this source can serve (seat binding, lineage, anchor); an expired log is what a fresh base cures.
    net::GalacticRecoveryPackage trial;
    const auto checked = recovery_log_->package(incident.target, incident.request, trial);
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
    incident.rebase_tick = tick; incident.base_wait = true; announced = true;
    return RecoveryRefusal::none;
}
void receive_live_recovery(net::Received frame) {
    if (frame.frame.empty()) return;
    if (frame.from >= options_.seats.size() || frame.from == transport_.self()) { recovery_notice(RecoveryRefusal::seat_binding); return; }
    const auto kind = frame.frame.front();
    if (frame.frame.size() > (kind == net::save_manifest_kind ? net::max_setup_bytes + 256 : net::save_chunk_bytes + 256)) {
        recovery_notice(RecoveryRefusal::limit); return;
    }
    if (kind == net::gc_recovery_request_kind) {
        auto request = net::decode_galactic_recovery_request(frame.frame);
        if (!request) { recovery_notice(RecoveryRefusal::malformed); return; }
        if (request.value().seat != options_.seats[frame.from].seat) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::seat_binding); return;
        }
        if (recovery_incident_ && recovery_incident_->target == frame.from
            && recovery_incident_->source == transport_.self() && recovery_incident_->epoch == request.value().transfer_epoch
            && recovery_incident_->request.anchor == request.value().anchor) return;
        // Hot join PR S (G11): a deliberate leave stays final. The seat's departure was agreed as a quit on every peer.
        if (std::find(recovery_quit_seats_.begin(), recovery_quit_seats_.end(), request.value().seat) != recovery_quit_seats_.end()) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::seat_binding); return;
        }
        if (recovery_high_epochs_.size() != options_.seats.size()) recovery_high_epochs_.resize(options_.seats.size());
        if (request.value().transfer_epoch <= recovery_high_epochs_[frame.from]) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::stale_barrier); return;
        }
        if (recovery_incident_ || recovery_worker_.busy()) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::busy); return;
        }
        if (!options_.recovery_offer || !options_.recovery_restore || failed_) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::unavailable); return;
        }
        if (monitor_->frozen() && options_.seats.size() == 2) {
            send_recovery_refusal(frame.from, request.value().transfer_epoch, RecoveryRefusal::divergent_epoch); return;
        }
        auto incident = std::make_unique<RecoveryIncident>();
        incident->source = transport_.self(); incident->target = frame.from; incident->epoch = request.value().transfer_epoch;
        incident->started = incident->progress = recovery_now_; incident->request = request.value();
        // Hot join PR B: a returner is served a base taken when it asks, at one agreed tick on every survivor.
        bool announced = false;
        const auto planned = plan_recovery_rebase(*incident, announced);
        if (planned != RecoveryRefusal::none) { send_recovery_refusal(frame.from, incident->epoch, planned); return; }
        if (announced) {
            recovery_high_epochs_[frame.from] = incident->epoch;
            recovery_trace("recovery-rebase-announced", RecoveryRefusal::none, frame.from, __builtin_LINE());
            recovery_incident_ = std::move(incident);
            return;
        }
        const auto served = serve_recovery_base(*incident);
        if (served != RecoveryRefusal::none) { send_recovery_refusal(frame.from, incident->epoch, served); return; }
        recovery_high_epochs_[frame.from] = incident->epoch;
        recovery_incident_ = std::move(incident);
        return;
    }
    if (kind == net::gc_recovery_proof_kind) {
        auto decoded = net::decode_galactic_recovery_control(frame.frame);
        if (!decoded) { recovery_notice(RecoveryRefusal::malformed); return; }
        const auto& control = decoded.value();
        if (control.source >= options_.seats.size() || control.target >= options_.seats.size()) {
            recovery_notice(RecoveryRefusal::seat_binding); return;
        }
        // #11147: a removed or departed-for-good player is not prepared for any more, whenever the source's frame arrives.
        if (transport_.self() != control.target && std::find(recovery_quit_seats_.begin(), recovery_quit_seats_.end(),
                options_.seats[control.target].seat) != recovery_quit_seats_.end()) return;
        // Hot join PR B: the source names the tick of a fresh base. This survivor takes it when it gets there (the recovery gate holds
        // it at that tick); nothing else starts here, the returner's fence opens the incident later.
        if (control.stage == RecoveryStage::rebase) {
            if (frame.from != control.source || transport_.self() == control.target || transport_.self() == control.source || !recovery_log_
                || recovery_split_ || failed_ || recovery_incident_ || recovery_rebase_
                || control.frontier.lineage != recovery_log_->frontier().lineage || control.frontier.epoch > recovery_log_->frontier().epoch
                || adapter_->completed_tick() > control.barrier || control.barrier > adapter_->completed_tick() + 1024
                || control.barrier >= options_.final_tick_count) {
                send_recovery_refusal(frame.from, control.transfer_epoch, recovery_incident_ || recovery_rebase_ ? RecoveryRefusal::busy : RecoveryRefusal::stale_barrier, control.target); return;
            }
            if (recovery_high_epochs_.size() != options_.seats.size()) recovery_high_epochs_.resize(options_.seats.size());
            if (control.transfer_epoch <= recovery_high_epochs_[control.target]) {
                send_recovery_refusal(frame.from, control.transfer_epoch, RecoveryRefusal::stale_barrier, control.target); return;
            }
            recovery_high_epochs_[control.target] = control.transfer_epoch;
            recovery_rebase_ = RecoveryRebase{control.source, control.target, control.transfer_epoch, control.barrier};
            recovery_trace("recovery-rebase-accepted", RecoveryRefusal::none, frame.from, __builtin_LINE());
            return;
        }
        if (control.stage == RecoveryStage::fence && !recovery_incident_) {
            const bool rebased = recovery_rebased_ && recovery_rebased_->first == control.transfer_epoch && recovery_rebased_->second == control.target;
            if (frame.from != control.source || transport_.self() == control.target || !recovery_log_
                || control.frontier.epoch != recovery_log_->frontier().epoch
                || control.frontier.lineage != recovery_log_->frontier().lineage || recovery_split_ || recovery_rebase_
                || adapter_->completed_tick() > control.barrier || control.barrier >= options_.final_tick_count) {
                send_recovery_refusal(frame.from, control.transfer_epoch, RecoveryRefusal::stale_barrier, control.target); return;
            }
            if (recovery_high_epochs_.size() != options_.seats.size()) recovery_high_epochs_.resize(options_.seats.size());
            if (control.transfer_epoch < recovery_high_epochs_[control.target] || (control.transfer_epoch == recovery_high_epochs_[control.target] && !rebased)) {
                send_recovery_refusal(frame.from, control.transfer_epoch, RecoveryRefusal::stale_barrier, control.target); return;
            }
            recovery_rebased_.reset();
            recovery_high_epochs_[control.target] = control.transfer_epoch;
            auto incident = std::make_unique<RecoveryIncident>();
            incident->source = control.source; incident->target = control.target; incident->epoch = control.transfer_epoch;
            incident->started = incident->progress = recovery_now_;
            incident->request = {control.frontier, options_.seats[control.target].seat, control.transfer_epoch};
            recovery_incident_ = std::move(incident);
        }
        if (!recovery_incident_ || control.transfer_epoch != recovery_incident_->epoch
            || control.source != recovery_incident_->source || control.target != recovery_incident_->target) {
            recovery_notice(RecoveryRefusal::stale_barrier); return;
        }
        auto& incident = *recovery_incident_;
        // Hot join PR B (G2): the returner's replay position. Advisory: it moves the fence deadline of every participant forward and
        // can never start, change or end anything else.
        if (control.stage == RecoveryStage::progress) {
            if (frame.from != incident.target || transport_.self() == incident.target || !incident.barrier || control.barrier != *incident.barrier
                || control.frontier.completed_tick > control.barrier) return;
            if (control.frontier.completed_tick > incident.fence_progress) {
                incident.fence_progress = control.frontier.completed_tick; incident.fence_progress_at = recovery_now_; incident.progress = recovery_now_;
            }
            return;
        }
        if (control.stage == RecoveryStage::staged) {
            if (incident.barrier && frame.from == incident.target && transport_.self() == incident.source) return;
            if (frame.from != incident.target || transport_.self() != incident.source || !incident.package
                || control.frontier != incident.package->frontier || control.sealed_log != core::sha256(incident.sending)) {
                stop_live_recovery(RecoveryRefusal::state_hash); return;
            }
            if (incident.barrier) return; // identical staged proof is idempotent
            const auto tick = adapter_->completed_tick();
            const bool target_active = !incident.package->session_frontier->peers[incident.target].departed;
            const auto barrier = monitor_->frozen() || target_active ? tick : tick + 64 + session_->input_delay();
            if (barrier >= options_.final_tick_count) { stop_live_recovery(RecoveryRefusal::stale_barrier); return; }
            incident.barrier = barrier; incident.fence_started = recovery_now_; incident.initial_ready = true;
            incident.staged_tick = incident.package->frontier.completed_tick;
            net::GalacticRecoveryControl fence{incident.epoch, barrier, incident.source, incident.target,
                RecoveryStage::fence, incident.request.anchor, {}};
            if (!recovery_send_control(fence, true)) stop_live_recovery(RecoveryRefusal::unavailable);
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
        const auto named = reason > RecoveryRefusal::cancelled || reason == RecoveryRefusal::none ? RecoveryRefusal::malformed : reason;
        // #10108: handled by the next recovery pass, never here: the abort replaces the session that is delivering this frame.
        if (frame.frame[14] == 2) {
            if (frame.from != incident.source || transport_.self() == incident.source) { recovery_notice(RecoveryRefusal::malformed); return; }
            incident.abort = named; return;
        }
        // #10108: a survivor that cannot go on with a committed return before its release: abort it for everyone.
        if (transport_.self() == incident.source && incident.commit_sent && !incident.release_seen && frame.from != incident.target
            && incident.package && incident.package->session_frontier && frame.from < incident.package->session_frontier->peers.size()
            && !incident.package->session_frontier->peers[frame.from].departed) {
            incident.abort = named; return;
        }
        if (incident.commit_seen || incident.commit_sent || incident.local_published || (frame.frame[14] && frame.from == incident.source && incident.voted)) {
            incident.commit_seen = true;
            if (frame.from != incident.source) incident.removed = static_cast<std::uint8_t>(incident.removed | (1U << frame.from));
            recovery_notice(reason > RecoveryRefusal::cancelled ? RecoveryRefusal::malformed : reason); return;
        }
        // Hot join PR S (G1): the source's refusal with no commit behind it releases a peer that already voted.
        if (frame.from == incident.source && !frame.frame[14] && incident.voted && transport_.self() != incident.source) {
            release_uncommitted_recovery(named); return;
        }
        // The source decides: whichever participant refused, the source's abort goes to every participant, the refuser included (a
        // refuser that already voted holds its fence for exactly this answer).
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
        RecoveryPair pair(transport_, incident.source, incident.target);
        frame.from = transport_.self() == incident.source ? 1U : 0U;
        auto received = incident.transfer.receive_recovery(pair, frame, [this](const net::SaveManifest& manifest,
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
    if (!options_.restart_recovery_repair || options_.seats.size() < 3 || failed_ || repair_seat_released_ || !session_ || !session_->mesh_running())
        return false;
    for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
        if (peer != transport_.self() && transport_.link(peer) == net::LinkState::open) return false;
    return true;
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
        if (peer == transport_.self() || transport_.link(peer) != net::LinkState::open) continue;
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
        if (options_.seats.size() < 3) rejoin.unavailable = "two_player";
        else if (recovery_quarantined_) rejoin.unavailable = "quarantined";
        else if (repair_seat_released_) rejoin.unavailable = "seat_released";
        else if (recovery_split_) rejoin.unavailable = "divergent";
        else if (!capable) rejoin.unavailable = "no_base";
        else rejoin.offered = failed_ && recovery_listening_;
    } else if (rejoin.stage == GalacticLanRejoinStage::none && online_return_open()) rejoin.offered = true;
    rejoin.retrying = rejoin.stage == GalacticLanRejoinStage::none && repair_network_failed_ && !repair_seat_released_;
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
        if (recovery_incident_ && recovery_incident_->epoch == rebase.epoch) stop_live_recovery(reason);
    };
    if (failed_ || recovery_quarantined_ || recovery_split_ || !recovery_log_ || !adapter_) return settle(RecoveryRefusal::unavailable);
    const auto tick = adapter_->completed_tick();
    if (tick < rebase.tick) return;
    if (tick > rebase.tick || &adapter_->game() != &context.game) return settle(RecoveryRefusal::stale_barrier);
    auto* game = &context.game;
    if (!game->retain_network_resume_state(adapter_->checkpoint_network_state())) return settle(RecoveryRefusal::restore);
    auto captured = checkpoint::capture_game_agreement(*game, checkpoint::game_identities(game->galaxy().setup()));
    if (!captured) return settle(RecoveryRefusal::restore);
    auto shared = std::make_shared<const std::vector<std::uint8_t>>(std::move(captured.value().bytes));
    retain_recovery_checkpoint(shared, false);
    if (recovery_log_->checkpoint_anchor().completed_tick != tick || recovery_log_->frontier().completed_tick != tick) return settle(RecoveryRefusal::restore);
    recovery_rebase_.reset(); recovery_rebased_ = std::pair{rebase.epoch, rebase.target};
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
    if (recovery_listening_ && !recovery_quarantined_ && !recovery_incident_ && !recovery_worker_.busy()) {
        for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
            if (peer == transport_.self() || transport_.link(peer) != net::LinkState::open) continue;
            const auto edge = transport_.edge_identity(peer);
            if (recovery_seen_edges_.size() != options_.seats.size()) recovery_seen_edges_.resize(options_.seats.size());
            if (edge && edge != recovery_seen_edges_[peer]) recovery_auto_attempts_ = 0;
            if (edge && recovery_auto_attempts_ < 8 && now >= recovery_retry_after_) {
                recovery_seen_edges_[peer] = edge; ++recovery_auto_attempts_; recovery_retry_after_ = now + 3000;
                static_cast<void>(request_recovery(peer)); break;
            }
        }
    }
    // A pressed Rejoin asks again by itself when an attempt ends (a refreshed base, a busy source), also where the transport names
    // no connection edges; the automatic attempts above and this one share the same bounded count and pause.
    if (rejoin_wanted_ && !rejoin_waiting_ && !recovery_incident_ && !recovery_worker_.busy() && !recovery_quarantined_
        && !recovery_split_ && now >= recovery_retry_after_) {
        if (recovery_auto_attempts_ >= 8) rejoin_wanted_ = false;
        else for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
            if (peer == transport_.self() || transport_.link(peer) != net::LinkState::open) continue;
            ++recovery_auto_attempts_; recovery_retry_after_ = now + 3000;
            static_cast<void>(request_recovery(peer)); break;
        }
    }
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
            auto incident = std::make_unique<RecoveryIncident>();
            incident->source = begin->source; incident->target = transport_.self(); incident->epoch = ++recovery_request_epoch_;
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
    const bool expired = now < incident.progress || now - incident.started >= 600'000
        || (awaits_source ? capped : now - incident.progress >= 30'000
            || (incident.barrier && (now - fence_clock >= options_.completeness_timeout_ms || capped)));
    if (incident.publication_failed) { // the source's abort ends this; without one, keep the core that runs
        if (expired) release_uncommitted_recovery(RecoveryRefusal::stale_barrier);
        return;
    }
    if (expired && !incident.local_published && !incident.publication) {
        if (incident.voted && transport_.self() != incident.source) quarantine_live_recovery(RecoveryRefusal::stale_barrier);
        else stop_live_recovery(RecoveryRefusal::stale_barrier);
        return;
    }
    if (recovery_split_) { stop_live_recovery(RecoveryRefusal::divergent_epoch); return; }
    if (incident.base_wait) return; // the fresh base is taken at its tick, then served
    if (transport_.self() == incident.target && !incident.request_sent && transport_.link(incident.source) == net::LinkState::open) {
        const auto encoded = net::encode_galactic_recovery_request(incident.request);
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
                if (transport_.link(static_cast<net::PeerIndex>(peer)) == net::LinkState::closed
                    || (expired && (incident.published.size() <= peer || !incident.published[peer])))
                    incident.removed = static_cast<std::uint8_t>(incident.removed | (1U << peer));
            }
        } else if (expired && !incident.release_seen) { quarantine_live_recovery(RecoveryRefusal::stale_barrier); return; }
        bool all = true;
        for (std::size_t peer = 0; peer < options_.seats.size(); ++peer)
            if (!(incident.removed & (1U << peer)) && (peer == incident.target || !incident.package->session_frontier->peers[peer].departed)
                && (incident.published.size() <= peer || !incident.published[peer])) all = false;
        if (all && transport_.self() == incident.source && !incident.release_seen) {
            auto release = *incident.expected; release.stage = RecoveryStage::release; release.removed = incident.removed;
            if (!recovery_send_control(release, true)) { stop_live_recovery(RecoveryRefusal::unavailable); return; }
            incident.release_seen = true;
        }
        if (incident.release_seen) {
            for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
                if ((incident.removed & (1U << peer)) && options_.quarantine_recovery_peer) options_.quarantine_recovery_peer(peer);
            if (incident.result) incident.result->set_value(RecoveryRefusal::none);
            recovery_incident_.reset();
            recovery_rollback_.reset(); // released: the core before the return is no longer needed
        }
        return;
    }
    if (transport_.self() == incident.source || transport_.self() == incident.target) {
        RecoveryPair pair(transport_, incident.source, incident.target);
        if (!incident.transfer.pump(pair, now)) { stop_live_recovery(RecoveryRefusal::restore); return; }
    }
    if (transport_.self() == incident.target && incident.transfer.view().restored && !incident.initial_ready) {
        if (!incident.package || !incident.candidate) { stop_live_recovery(RecoveryRefusal::restore); return; }
        const auto encoded = net::encode_galactic_recovery_log(*incident.package);
        if (!encoded) { stop_live_recovery(RecoveryRefusal::malformed); return; }
        net::GalacticRecoveryControl staged{incident.epoch, 0, incident.source, incident.target,
            RecoveryStage::staged, incident.package->frontier, core::sha256(encoded.value())};
        if (!recovery_send_control(staged, false)) { stop_live_recovery(RecoveryRefusal::unavailable); return; }
        incident.initial_ready = true;
    }
    if (incident.barrier && transport_.self() != incident.target && !incident.final_log
        && adapter_->completed_tick() == *incident.barrier) {
        const auto refusal = recovery_snapshot(incident);
        if (refusal != RecoveryRefusal::none && refusal != RecoveryRefusal::busy) { stop_live_recovery(refusal); return; }
        if (refusal == RecoveryRefusal::none) {
            incident.final_log = true;
            if (transport_.self() == incident.source) {
                // Hot join PR B (G7): only the ticks after the returner's staged frontier travel, on the base it restored.
                if (!incident.staged_tick || incident.package->checkpoint != incident.served_base) { stop_live_recovery(RecoveryRefusal::stale_barrier); return; }
                auto delta = net::encode_galactic_recovery_delta(*incident.package, *incident.staged_tick);
                if (!delta) { stop_live_recovery(RecoveryRefusal::malformed); return; }
                incident.wire = std::move(delta).value(); incident.sent = 0;
                incident.expected = net::GalacticRecoveryControl{incident.epoch, *incident.barrier, incident.source, incident.target,
                    RecoveryStage::vote, incident.package->frontier, core::sha256(incident.sending)};
            }
        }
    }
    if (transport_.self() == incident.source && !incident.sending.empty() && (!incident.barrier || incident.final_log)) {
        // Only four bounded log chunks enter transport queues per owner call.
        const auto& stream = incident.wire.empty() ? incident.sending : incident.wire;
        for (unsigned count = 0; count < 4 && incident.sent < stream.size(); ++count) {
            auto chunk = net::GalacticRecoveryStream::chunk(incident.epoch, stream, incident.sent);
            if (!chunk || !transport_.send(incident.target, chunk.value())) { stop_live_recovery(RecoveryRefusal::unavailable); return; }
            incident.sent += std::min(net::save_chunk_bytes, stream.size() - incident.sent);
        }
    }
    if (transport_.self() == incident.target && incident.barrier && incident.expected && !incident.final_log
        && incident.stream && incident.stream->complete()) {
        if (!incident.checkpoint || !incident.candidate || !incident.candidate->owner) { stop_live_recovery(RecoveryRefusal::restore); return; }
        // Hot join PR B (G7): the delta joined to the staged package is the package the survivors voted on, digest included.
        auto package = net::decode_galactic_recovery_delta(incident.stream->bytes(), *incident.package);
        const auto whole = package ? net::encode_galactic_recovery_log(package.value()) : core::Result<std::vector<std::uint8_t>>::failure(package.error());
        if (!package || !whole || package.value().frontier != incident.expected->frontier
            || core::sha256(whole.value()) != incident.expected->sealed_log
            || package.value().checkpoint != incident.package->checkpoint) { stop_live_recovery(RecoveryRefusal::state_hash); return; }
        if (!incident.worker_started) { stop_live_recovery(RecoveryRefusal::restore); return; }
        net::GalacticRecoveryPackage delta = package.value();
        const auto from = incident.candidate->frontier;
        if (from.completed_tick < delta.checkpoint.completed_tick || from.completed_tick > delta.frontier.completed_tick) {
            stop_live_recovery(RecoveryRefusal::stale_barrier); return;
        }
        delta.ticks.erase(delta.ticks.begin(), delta.ticks.begin() + static_cast<std::ptrdiff_t>(from.completed_tick - delta.checkpoint.completed_tick));
        delta.checkpoint = from;
        auto owner = std::make_shared<std::unique_ptr<net::SessionAdapter>>(std::move(incident.candidate->owner));
        recovery_worker_frontier_ = delta.frontier;
        const auto refusal = recovery_worker_.start(std::move(delta), [owner](const auto&) mutable {
            return core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::move(*owner));
        });
        if (refusal != RecoveryRefusal::none) { stop_live_recovery(refusal); return; }
        incident.candidate.reset(); incident.package = std::move(package).value(); incident.final_log = true;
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
        if (candidate) {
            if (candidate->refusal != RecoveryRefusal::none) { stop_live_recovery(candidate->refusal); return; }
            incident.candidate = std::move(candidate); incident.progress = now;
        }
    }
    const bool can_vote = incident.final_log && incident.expected && incident.package
        && (transport_.self() != incident.target || (incident.candidate && incident.candidate->owner));
    if (can_vote && !incident.voted) {
        const auto encoded = net::encode_galactic_recovery_log(*incident.package);
        if (!encoded || core::sha256(encoded.value()) != incident.expected->sealed_log
            || incident.package->frontier != incident.expected->frontier) { stop_live_recovery(RecoveryRefusal::state_hash); return; }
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
    std::optional<net::SeatInput> rejoin;
    const auto& target = incident.package->session_frontier->peers[incident.target];
    if (target.departed) {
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
    const bool preserve = transport_.self() != incident.target;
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
