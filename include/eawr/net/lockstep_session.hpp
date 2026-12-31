#pragma once

#include "eawr/net/batch_digests.hpp"
#include "eawr/net/session_monitor.hpp"
#include "eawr/net/mesh_incident.hpp"
#include "eawr/net/reconnect.hpp"
#include "eawr/sim/seat.hpp"

#include <array>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>

namespace eawr::net {

// Coordinator-reserved LAN-1 message kind, in the 16..31 range.
inline constexpr std::uint8_t sealed_batch_kind = 16;
// #9636: a session-ending failure that is not a lost link, told to every other peer before this one tears down:
// kind:u8, tick:u64, code length:u8, code, message length:u16, message. The receiver ends with the same code.
inline constexpr std::uint8_t session_abort_kind = 17;
inline constexpr std::size_t max_abort_message = 480;
// #10791: "still inside my step", sent while a peer's simulation step runs long: kind:u8, tick:u64. It carries no input
// and no state; it only restarts the receiver's wait for that peer. Every peer runs the same build (the transport
// handshake refuses another build identity), so no older build ever receives it.
inline constexpr std::uint8_t busy_notice_kind = 18;
namespace lockstep_detail { class BusyNotifier; }
inline constexpr std::size_t max_batch_bytes = 1024U * 1024U;
inline constexpr std::size_t max_batch_commands = 1024;
inline constexpr std::uint64_t max_session_ticks = 1'000'000;
inline constexpr std::uint64_t max_input_delay = 4096;
// Bounded retained departure controls cover the sealed horizon from every remote.
inline constexpr std::uint64_t departure_frame_limit(std::uint64_t horizon, std::size_t remote_peers) noexcept {
    const auto retained = (2 * horizon + 4) * remote_peers;
    return retained < 1024 ? 1024 : retained;
}

inline constexpr std::uint8_t timing_proposal_kind = 56;
inline constexpr std::uint8_t timing_ready_kind = 57;
namespace timing_errors {
inline constexpr std::string_view options = "EAWR-NET-0900";
inline constexpr std::string_view malformed = "EAWR-NET-0901";
inline constexpr std::string_view agreement = "EAWR-NET-0902";
inline constexpr std::string_view timeout = "EAWR-NET-0903";
}
// MP-05: logical 30 Hz, factor 2, latency floor 4/6 and lead cap 64.
[[nodiscard]] std::uint64_t adaptive_input_delay(std::uint64_t worst_rtt_ms, bool broadband = true) noexcept;
struct AdaptiveTiming {
    PeerIndex host{};
    bool broadband{true};
    // Override for qualification. Empty uses MessageTransport::link_stats smoothed RTT.
    // Missing samples defer the policy. Only the host reads this non-authoritative input.
    std::function<std::optional<std::uint64_t>(PeerIndex)> rtt_ms;
    // A vote that stays incomplete past completeness_timeout_ms keeps waiting (and counts a deferral)
    // while every voter stream is open, instead of failing the session at the first deadline. The wait is
    // bounded: after max_deferrals deferrals of one agreement it fails closed like an expired vote always did,
    // because dropping an agreement on one peer alone could split the delay. A voter stream that is not open
    // (closed or still connecting) or a pending departure fails closed at once.
    bool hold_on_expiry{};
    std::uint32_t max_deferrals{4};
    // Online campaign policy: inspect rises every 8 ticks; require four stable slow
    // policy samples before lowering. Only the host samples; ordinary timing controls
    // still agree, retain and activate the resulting change at one shared boundary.
    bool responsive{};
};

namespace session_errors {
inline constexpr std::string_view options = "EAWR-NET-0100";
inline constexpr std::string_view malformed = "EAWR-NET-0101";
inline constexpr std::string_view admission = "EAWR-NET-0102";
inline constexpr std::string_view stream_gap = "EAWR-NET-0103";
inline constexpr std::string_view conflicting_duplicate = "EAWR-NET-0104";
inline constexpr std::string_view link_closed = "EAWR-NET-0105";
inline constexpr std::string_view stalled = "EAWR-NET-0106";
inline constexpr std::string_view clock = "EAWR-NET-0107";
inline constexpr std::string_view resource_limit = "EAWR-NET-0108";
inline constexpr std::string_view simulation = "EAWR-NET-0109";
// A save barrier was refused because a roster or timing transition overlapped it. Nothing was saved and nothing failed:
// the request is still wanted, and the caller retries it once the transition has settled.
inline constexpr std::string_view capture_busy = "EAWR-NET-0110";
}

struct SeatInput {
    sim::SeatCommandKey key{};
    std::vector<std::uint8_t> bytes; // Already encoded by the mode's adapter, immutable after entry.
    friend bool operator==(const SeatInput&, const SeatInput&) = default;
};

// Both histories encode seat, sequence and length before the payload. Reserve half
// for tick boundaries, controls and transfer overhead. A quit must still get through.
struct SeatHistoryBudget {
    std::size_t used{};
    bool extra_quit{};
    template<class IsQuit>
    bool admit(const SeatInput& input, std::size_t limit, std::size_t seats, IsQuit is_quit) {
        const auto size = 16 + input.bytes.size();
        if (used + size <= sim::seat_order_share(limit, seats)) {
            used += size;
            return true;
        }
        if (extra_quit || !is_quit()) return false;
        extra_quit = true;
        return true;
    }
};

struct PeerSeat {
    sim::SeatId seat{};
    bool may_submit{true}; // Observers still seal empty batches and participate in completeness.
};

struct SealedBatch {
    PeerIndex sender{};
    std::uint64_t tick{};
    std::uint64_t sequence{}; // Consecutive per sender, starting at zero, including empty batches.
    std::vector<SeatInput> commands;
};

// kind:u8, sender:u32, tick:u64, batch sequence:u64, count:u32; then for each command
// seat:u32, seat sequence:u64, byte length:u32, opaque bytes. All integers are little-endian.
[[nodiscard]] core::Result<std::vector<std::uint8_t>> encode_batch(const SealedBatch& batch);
[[nodiscard]] core::Result<SealedBatch> decode_batch(std::span<const std::uint8_t> frame);

// Coordinator-reserved LAN-6 kinds, 48..55. Reliable full-mesh streams authenticate voters.
inline constexpr std::uint8_t departure_proposal_kind = 48;
inline constexpr std::uint8_t departure_recovery_kind = 49;
inline constexpr std::uint8_t departure_ready_kind = 50;
inline constexpr std::uint8_t departure_ack_kind = 51;
namespace departure_errors {
inline constexpr std::string_view malformed = "EAWR-NET-0500";
inline constexpr std::string_view agreement = "EAWR-NET-0501";
inline constexpr std::string_view timeout = "EAWR-NET-0502";
inline constexpr std::string_view reconnect_hold = "EAWR-NET-0503";
}
// pair_loss: an N-peer room mesh removed the seat because a pair could not be restored (docs/net-online-npeer.md, section 3).
// Only a confirmed MeshIncident decision may propose it; every survivor must vote it.
enum class DepartureReason : std::uint8_t { quit, disconnect, timeout, pair_loss };
struct DepartureEvent {
    sim::SeatCommandKey key{};
    DepartureReason reason{DepartureReason::quit};
    friend bool operator==(const DepartureEvent&, const DepartureEvent&) = default;
};

// Agreed save controls are separate from opaque gameplay and use authenticated streams.
inline constexpr std::uint8_t checkpoint_drain_kind = 86, checkpoint_cutoff_kind = 87,
    checkpoint_proof_kind = 88, checkpoint_release_kind = 89;
using CheckpointProof = std::array<std::array<std::uint8_t, 32>, 3>;
// The barrier is led by the lowest-numbered peer that still votes when it begins (the host while it is present), so a
// save keeps working after the host departs.
// What one save barrier cost on this peer, by phase (#8828). Wall-clock microseconds read once per phase boundary of a
// barrier (never per tick); the numbers go to a log line and nowhere else, never into state, a hash or a frame.
struct CheckpointPeerReport {
    PeerIndex peer{};
    // Microseconds from this peer's begin to the arrival of the peer's drain and proof frames (0 when none arrived).
    std::uint64_t drain_us{}, proof_us{};
    // Control frames received from the peer in this barrier (a drain, a cutoff, a proof and a release at most).
    std::uint32_t frames_in{};
};
struct CheckpointReport {
    std::uint64_t epoch{}, cutoff_tick{};
    // 1 for the first barrier since the last agreed one on this session; counts refused barriers (retries) up to this one.
    std::uint32_t attempt{};
    PeerIndex self{}, leader{};
    bool agreed{};
    std::string refusal;
    std::uint32_t voters{};
    // begin -> cutoff known -> own tick reached the cutoff -> own capture -> every proof in -> release -> commit done.
    std::uint64_t begin_to_cutoff_us{}, cutoff_to_limit_us{}, capture_us{}, proof_wait_us{}, release_wait_us{}, commit_us{}, total_us{};
    // The peer whose proof arrived last (own peer when the own capture ended last); valid when has_slowest.
    bool has_slowest{};
    PeerIndex slowest{};
    std::uint64_t slowest_proof_us{};
    // Control frames this peer sent to each other voter, and received in all.
    std::uint32_t frames_out_per_peer{}, frames_in{};
    std::vector<CheckpointPeerReport> peers;
};
struct CheckpointCallbacks {
    std::function<core::Result<CheckpointProof>(const std::map<sim::SeatId, std::uint64_t>&)> capture;
    std::function<core::Result<void>()> commit;
    std::function<void(core::Diagnostic)> refused;
    // Observer only, optional: called once when a barrier ends, after commit (agreed) or after the refusal.
    std::function<void(const CheckpointReport&)> report;
};

struct CompletedTick {
    std::uint64_t completed_tick{};
    std::string state_sha256;
    // The adapter skipped its expensive (script) part. The session asks state_hash() for the full
    // value on exchange ticks and the end tick; DesyncMonitor::finish() replaces the last row with
    // the full value. Other rows stay world-only and still enter their window digest.
    bool world_only{};
};

// Mode providers implement admission, canonical routing, stepping and hashing.
// No tactical command type or world enters the core's sealed-input protocol.
class SessionAdapter {
public:
    virtual ~SessionAdapter() = default;
    // Mode limit is enforced at session admission; wire codecs accept the largest supported mode.
    virtual std::uint64_t tick_limit() const { return max_session_ticks; }
    virtual std::uint64_t completed_tick() const = 0;
    virtual std::string state_hash() const = 0;
    virtual std::vector<std::uint8_t> canonical_state() const = 0;
    virtual core::Result<void> validate(const SeatInput& input) const = 0;
    // Trusted checkpoint/log replay only. Normal wire admission always calls
    // validate(), so a recorded membership transition cannot become human input.
    virtual core::Result<void> validate_recovery_input(const SeatInput& input) { return validate(input); }
    // Hot join: the base a returner restored from was installed without a history rebase on the running games.
    virtual void drop_scheduled_history_rebase() {}
    virtual core::Result<void> install(std::span<const SeatInput> canonical) = 0;
    // Replay encoding of the most recently completed tick, including engine-side inputs.
    virtual core::Result<std::vector<std::uint8_t>> canonical_input() const = 0;
    virtual core::Result<CompletedTick> step() = 0;
    virtual bool is_departure(const SeatInput& input) const = 0;
    virtual bool is_rejoin(const SeatInput&) const { return false; }
    // The first input of a seat the simulation does not know yet (WGS-P12): it seats a new person.
    virtual bool is_admission(const SeatInput&) const { return false; }
    // True only after an accepted SaveRequest executed at the last tick.
    virtual bool checkpoint_requested() const { return false; }
};

struct RecoveryPeerFrontier {
    std::uint64_t next_seal{};
    std::optional<std::uint64_t> producer_sequence;
    bool departed{};
};
struct RecoverySessionFrontier {
    std::uint64_t completed_tick{}, input_delay{};
    std::vector<RecoveryPeerFrontier> peers;
    std::vector<SealedBatch> future;
    bool split{};
    std::uint64_t mesh_incident{};
};

// MP-6 is an intentional remake extension (walk MP-24), agreed before play.
// Factories rebuild from verified local content without presentation side effects.
struct ResyncOptions {
    std::function<core::Result<std::unique_ptr<SessionAdapter>>(std::span<const std::uint8_t>)> rebuild;
    // Custom controls must target staging, never the live adapter/session.
    std::function<core::Result<void>(SessionAdapter&, std::span<const std::uint8_t>)> replay_control;
    std::uint64_t timeout_ms{30'000};
};
inline constexpr std::uint8_t resync_vote_kind = 58, resync_offer_kind = 59,
    resync_chunk_kind = 60, resync_proof_kind = 61, resync_ready_kind = 62, resync_abort_kind = 63;
namespace resync_errors {
inline constexpr std::string_view options = "EAWR-NET-1200", malformed = "EAWR-NET-1201",
    agreement = "EAWR-NET-1202", replay = "EAWR-NET-1203", hash = "EAWR-NET-1204",
    timeout = "EAWR-NET-1205", overlap = "EAWR-NET-1206", unavailable = "EAWR-NET-1207";
}

// What a lost peer means when no other survivor can vote on it. connection_loss ends the session. continue_alone plays on and
// records a split. host_continues is the campaign policy: in a match of two the host (peer zero) plays on without a split, so the
// other player can come back, and the other player's session ends as a connection loss until continue_alone() makes it a campaign
// of its own. A match that began with more seats does the same once two are left; the lowest seat left stands in for a host that is gone.
enum class UnconfirmedDeparture : std::uint8_t { connection_loss, continue_alone, host_continues };

struct SessionOptions {
    // Agreed completed checkpoint boundary; zero retains ordinary new-game startup.
    std::uint64_t initial_tick{};
    // Inclusive accepted/attempted producer maxima; an absent seat has never issued a key.
    std::map<sim::SeatId, std::uint64_t> producer_sequences;
    // Fixed LAN MVP policy: MP-03 retail lead/rounding gives initial targets 4/6/15,
    // not simply D. D=3 is the qualified loopback default, not a retail latency claim.
    std::uint64_t input_delay{3};
    std::uint64_t final_tick_count{max_session_ticks};
    // Caller-time expiry fails a silent stream instead of inventing an empty batch.
    // This configurable guard is not a claim about MP-34's retail timeout policy.
    std::uint64_t completeness_timeout_ms{30'000};
    // #10791: a step that runs this long (and every further such span) tells the other peers this one is busy, from a
    // helper thread that holds the transport while the owner is inside the step. Zero sends none.
    std::uint64_t busy_notice_ms{1'000};
    // The longest one wait lasts however many notices arrive. A silent peer still times out after completeness_timeout_ms.
    std::uint64_t busy_wait_cap_ms{300'000};
    // #4263: a gap this long between two pumps is this peer's own standstill (a suspended process, a laptop asleep). Nobody was
    // listening meanwhile, so open waits count from the first pump after it, once per tick. Zero turns this off.
    std::uint64_t own_stall_ms{3'000};
    std::size_t max_frames_per_pump{256};
    // Optional transport-specific classification (e.g. keepalive expiry). Empty
    // means disconnect. Voters agree the reason along with the receive frontier.
    std::function<DepartureReason(PeerIndex)> closed_link_reason;
    // Live LAN intents can arrive again while the same frame is held. Keep C+D
    // open for that admission boundary; only ticks below it may be sealed.
    bool keep_admission_tick_open{};
    // A LAN producer may still be decoding or handing off an earlier input.
    // Observation is thread-safe and must not call back into this session.
    std::function<std::optional<std::uint64_t>()> pending_input_epoch;
    std::optional<AdaptiveTiming> adaptive_timing;
    // MP-05/MP-U1: host selects Internet/platform play explicitly; LAN stays fixed.
    bool non_lan{};
    // Reconnect owner retains the immutable agreed control, before its tick executes.
    std::function<core::Result<void>(std::uint64_t, std::span<const std::uint8_t>)> retain_timing_event;
    std::optional<ReconnectOptions> reconnect;
    std::optional<ResyncOptions> resync;
    // N-peer room mesh (slice N4). Requires enable_departures. The host is seat 0. Pair losses between three or more
    // seats go through the single-decider agreement instead of the closed-link scan, and the host's adaptive timing reads
    // the per-pair minimum of the seats' reports.
    std::optional<MeshIncidentOptions> mesh;
    // GCMP-09 / D5 opts into the agreed cutoff when no other survivor can vote. Multiple survivors still
    // require the existing agreement. A split continues as separate campaigns, each with the other's configured AI
    // fallback, and can never be reconciled. Tactical sessions keep the default.
    UnconfirmedDeparture unconfirmed_departure{UnconfirmedDeparture::connection_loss};
};

struct WaitingFor {
    std::uint64_t tick{};
    std::vector<PeerIndex> peers;
    std::uint64_t since_ms{}; // Start of this tick's completeness wait (MP-33).
};

struct PumpResult {
    std::optional<CompletedTick> completed;
    std::vector<DepartureEvent> departure_events;
    std::vector<sim::SeatCommandKey> departures; // MP-36 frame-tail notifications; policy is external.
};

enum class SessionWaitKind : std::uint8_t { batch, queued, hash, timing, other, none };
struct InputReceiptStats {
    std::uint64_t samples{}, total_us{}, max_us{};
    std::optional<std::chrono::steady_clock::time_point> window_at{};
};

// Caller-driven and single-threaded (#10791's busy notices apart, which use the transport only while pump is inside the
// step); adapter, transport, monitor outlive this session.
// An agreed setup/tick-zero barrier precedes play. The adapter is exclusively driven here.
class LockstepSession final {
public:
    LockstepSession(LockstepSession&&) noexcept = default;
    LockstepSession& operator=(LockstepSession&&) noexcept = default;
    LockstepSession(const LockstepSession&) = delete;
    LockstepSession& operator=(const LockstepSession&) = delete;
    [[nodiscard]] static core::Result<LockstepSession> create(SessionAdapter& adapter,
        MessageTransport& transport, std::vector<PeerSeat> seats,
        SessionOptions options = {}, SessionMonitor* monitor = nullptr);
    // The core stamps once at entry, then asks the mode to encode that stamped intent.
    using EncodeIntent = std::function<core::Result<std::vector<std::uint8_t>>(sim::SeatCommandKey)>;
    // LAN may retain the producer's completed-frame epoch when draining later.
    // Requires keep_admission_tick_open; an immutable sealed slot is never reopened.
    [[nodiscard]] core::Result<sim::SeatCommandKey> submit(const EncodeIntent& encode,
        std::optional<std::uint64_t> input_epoch = std::nullopt);
    // Optional observation only; never changes admission or the sealed frontier.
    [[nodiscard]] std::uint64_t next_seal() const noexcept { return next_seal_; }
    void enable_checkpoint_barrier(CheckpointCallbacks callbacks) { checkpoint_callbacks_ = std::move(callbacks); }
    [[nodiscard]] bool checkpoint_pending() const noexcept { return checkpoint_.has_value(); }
    // Hot join PR S: a recorded seat rejoin that the core has not applied yet; the session takes no local input until it has.
    [[nodiscard]] bool recovery_rejoin_pending() const noexcept { return recovery_rejoin_.has_value(); }
    // Diagnostic frontiers: first unaccepted remote tick and latest locally
    // sealed batch accepted by send(). A successful send is not a peer ACK.
    [[nodiscard]] std::uint64_t received_through(PeerIndex peer) const { return received_through_.at(peer); }
    [[nodiscard]] std::optional<std::uint64_t> last_sent_batch(PeerIndex peer) const { return last_sent_batch_.at(peer); }
    // Accepted batches of a sender whose digest is still held to verify a repeat.
    [[nodiscard]] std::size_t retained_batch_digests(PeerIndex peer) const { return accepted_.at(peer).size(); }
    [[nodiscard]] std::uint64_t input_delay() const noexcept { return options_.input_delay; }
    [[nodiscard]] SessionWaitKind wait_kind(bool due, bool stepped) const;
    [[nodiscard]] const InputReceiptStats& input_receipts(PeerIndex peer) const { return input_receipts_.at(peer); }
    [[nodiscard]] double max_poll_gap_ms() const noexcept { return max_poll_gap_ms_; }
    // Times an adaptive timing vote outlived completeness_timeout_ms and kept waiting (AdaptiveTiming::hold_on_expiry).
    [[nodiscard]] std::uint64_t timing_deferrals() const noexcept { return timing_deferrals_; }
    // A timing proposal, a roster/departure agreement or a held seat is in flight: a save barrier begun now is refused as busy.
    [[nodiscard]] bool transition_pending() const noexcept { return timing_.has_value() || agreement_.has_value() || held_.has_value() || resync_.has_value(); }
    // Whether the host proposes input-delay changes in this session (AdaptiveTiming set), for logs and tests.
    [[nodiscard]] bool adaptive_timing_enabled() const noexcept { return options_.adaptive_timing.has_value(); }
    [[nodiscard]] std::uint64_t input_horizon() const noexcept;
    // Trusted verified catch-up log only: apply before the adapter steps the encoded tick.
    // No wire votes or gameplay commands are injected during replay.
    [[nodiscard]] core::Result<void> replay_timing_control(std::span<const std::uint8_t> bytes);
    using StageObserver = std::function<void(std::string_view, const SeatInput&, std::uint64_t)>;
    void set_stage_observer(StageObserver observer) { stage_observer_ = std::move(observer); }
    // Completed sealed human/session input, before engine input regeneration.
    // Runs only on the simulation owner; recovery keeps its own bounded copy.
    using CommitObserver = std::function<void(std::uint64_t, std::span<const SeatInput>, const CompletedTick&)>;
    void set_commit_observer(CommitObserver observer) { commit_observer_ = std::move(observer); }
    [[nodiscard]] core::Result<RecoverySessionFrontier> recovery_frontier(bool obsolete_owner = false) const;
    // This seat is out of the running session: it departed, its departure is agreed, or its stream was closed for a damaged message.
    [[nodiscard]] bool out_of_session(PeerIndex peer) const {
        return departed_.at(peer) || agreed_departures_.contains(peer) || rejected_[peer].has_value();
    }
    // Private restored owner at the agreed completed barrier, fresh transport
    // epoch and independently proved state are prerequisites. Rejoin is one
    // exact recorded transition; no ordinary wire command can create it.
    [[nodiscard]] core::Result<void> restore_recovery_frontier(const RecoverySessionFrontier&,
        std::optional<SeatInput> rejoin = {});
    // Services transport and steps at most one tick; callers may loop while a tick completes.
    [[nodiscard]] core::Result<PumpResult> pump(std::uint64_t now_ms);
    [[nodiscard]] const std::optional<WaitingFor>& waiting_for() const noexcept { return waiting_; }
    [[nodiscard]] const std::optional<core::Diagnostic>& failure() const noexcept { return failure_; }
    // host_continues while two seats are left (a match of two, or a larger one that is down to two): the other seat, and which of the two
    // this one is. The lowest seat left holds the campaign: the host while it is there. Neither while three or more are left.
    [[nodiscard]] std::optional<PeerIndex> other_of_two() const noexcept { return pair().other; }
    [[nodiscard]] bool guest_of_two() const noexcept { const auto two = pair(); return two.other && *two.other < self_; }
    [[nodiscard]] bool host_of_two() const noexcept { const auto two = pair(); return two.other && self_ < *two.other; }
    // The pair of two broke and nothing holds the match for it: its departure comes before a new connection.
    [[nodiscard]] bool lost_pair_departs() const noexcept;
    // UnconfirmedDeparture::host_continues, the guest of a match of two whose session ended for the loss of the host: go on as a
    // separate campaign. The session runs again from the tick it stopped at, departs the host and is split for good. A session
    // that has not failed accepts it too (the replacement core of a return the host took back), so the owner decides when to offer it.
    [[nodiscard]] bool can_continue_alone() const noexcept;
    [[nodiscard]] core::Result<void> continue_alone();
    // host_continues, the host of a match of two: the guest asks to come back, so its own session is over, whatever its link says
    // here. The guest departs as after a closed link. True while it has not departed yet: its return has to wait for that. False for
    // any other seat.
    [[nodiscard]] bool depart_returning_guest(PeerIndex peer) noexcept;
    // Hot join (#11147): one more row in the seat table of this running match, for a player who comes later. The transport already has the
    // peer (its count is one higher than the table). Until a recorded return brings somebody in, the row is what a seat that departed at
    // tick `since` and never sent anything looks like: it votes on nothing and nobody waits for it. Its content depends on `seat` and
    // `since` alone, so two peers that add it at different moments still hold the same table. Works beside every running agreement;
    // refused, with nothing changed, for a full table, a seat that is in it, or a session with reconnect or resync.
    [[nodiscard]] core::Result<void> add_vacant_seat(PeerSeat seat, std::uint64_t since);
    // The same refusals, asked before the transport shows the new peer.
    [[nodiscard]] bool may_add_vacant_seat(PeerSeat seat) const;
    [[nodiscard]] std::size_t seat_count() const noexcept { return seats_.size(); }
    // This session went on without a peer that may have gone on too: the two histories can never be joined again.
    [[nodiscard]] bool split() const noexcept { return recovery_split_; }
    // #9636: tell every other peer that this seat ends the session with `error`, best effort and at most once. A failure
    // that comes out of `pump` announces itself; a fault the owner finds outside the pump (a child battle refusal, a
    // script fault) calls this before it stops. A peer that was told ends with the same code instead of a connection loss.
    void announce_abort(const core::Diagnostic& error);
    // The peer whose abort ended this session, when the failure came from the wire and not from this peer's own step.
    [[nodiscard]] std::optional<PeerIndex> abort_from() const noexcept { return abort_from_; }
    [[nodiscard]] const SessionAdapter& active_adapter() const noexcept { return *adapter_; }
    [[nodiscard]] bool resyncing() const noexcept { return resync_.has_value(); }
    [[nodiscard]] ReconnectStatus reconnect_status() const noexcept;
    // Presentation reads existing incident clocks; no additional recovery timer.
    [[nodiscard]] std::optional<std::uint64_t> reconnect_grace_remaining_ms() const noexcept;
    [[nodiscard]] bool reconnect_available() const noexcept { return options_.reconnect && options_.reconnect->allow_rejoin && reconnect_available_; }
    // Terminal session owner only; no new stream may use this match's secrets.
    void erase_reconnect_credentials() noexcept {
        if (options_.reconnect) options_.reconnect->seat_tokens.clear();
        reconnect_available_ = false;
    }
    [[nodiscard]] std::optional<PeerIndex> connection_lost_peer() const noexcept { return connection_lost_peer_; }
    [[nodiscard]] const std::optional<core::Diagnostic>& reconnect_notice() const noexcept { return reconnect_notice_; }
    // Pair-loss incidents of the room mesh, oldest first and bounded: restored, departure and leave results. A departure
    // names the removed seats and, for each, the seats it could not reach; a leave carries the typed EAWR-NET-1778..1782.
    [[nodiscard]] const std::vector<MeshIncidentResult>& mesh_results() const noexcept { return mesh_results_; }
    [[nodiscard]] bool mesh_running() const noexcept { return mesh_ && mesh_->running(); }
    [[nodiscard]] std::uint64_t mesh_incident_id() const noexcept { return mesh_ ? mesh_->incident() : 0; }
    // The disconnect dialog (#11147): what the running incident still waits for, at the last pump's time, and the players'
    // choice to play on without seats (MeshIncident::release). Without a mesh both do nothing.
    [[nodiscard]] std::optional<MeshWaitStatus> mesh_wait_status() const {
        if (!mesh_ || !last_now_) return std::nullopt;
        return mesh_->wait_status(std::chrono::milliseconds(static_cast<std::int64_t>(*last_now_)));
    }
    void release_mesh_seats(const MeshSeats seats) { if (mesh_) mesh_->release(seats); }
    // The host's Kick of a seated player (MeshIncident::eject / can_eject / ejected).
    void eject_mesh_seats(const MeshSeats seats) { if (mesh_) mesh_->eject(seats); }
    [[nodiscard]] bool mesh_can_eject(const PeerIndex peer) const { return mesh_ && mesh_->can_eject(peer); }
    [[nodiscard]] MeshSeats mesh_ejected() const { return mesh_ ? mesh_->ejected() : MeshSeats{}; }
    // Whether the room mesh gives a missing seat up after a time (MeshIncidentOptions::drop_after).
    // The pair-loss agreement holds a match of two for its missing player: a lost link may be repaired before anybody departs.
    [[nodiscard]] bool mesh_holds_pair() const noexcept { return holds_pair(); }
    [[nodiscard]] bool mesh_gives_seats_up() const noexcept { return mesh_ && options_.mesh && options_.mesh->drop_after.has_value(); }
    // The pump time the latest frame of `peer` was read; 0 before the first one. Diagnostics only.
    [[nodiscard]] std::uint64_t last_heard_ms(const PeerIndex peer) const noexcept { return peer < heard_ms_.size() ? heard_ms_[peer] : 0; }
    // Adaptive timing proposals pause while the host is gone or a pair-loss incident is running. Changes already agreed for
    // future ticks still apply; a returning host resumes the policy (EAWR-NET-1786 is the notice code).
    [[nodiscard]] bool timing_frozen() const noexcept;
    // Record agreed session-control bytes BEFORE stepping tick. Admission-policy
    // owners retain the original immutable event, including its activation tick.
    [[nodiscard]] core::Result<void> retain_reconnect_control(std::uint64_t tick,
        std::span<const std::uint8_t> bytes);
    void set_message_handler(std::function<core::Result<void>(Received)> handler) { handler_ = std::move(handler); }
    // The transport this session sends and receives on (its peer indices are the session's seats).
    [[nodiscard]] MessageTransport& transport() const noexcept { return *transport_; }
    // Puts `handler` in FRONT of the installed message handler for the kinds `accepts` names; every other kind still goes
    // to the handler that was there (the setup runtime's, say), which is never replaced. Chat (kinds 104..106) is the
    // first user: an out-of-sim kind the sealed-batch path never sees.
    void chain_message_handler(std::function<bool(std::uint8_t)> accepts, std::function<core::Result<void>(Received)> handler) {
        handler_ = [accepts = std::move(accepts), handler = std::move(handler), previous = std::move(handler_)](Received received) {
            if (!received.frame.empty() && accepts(received.frame.front())) return handler(std::move(received));
            if (previous) return previous(std::move(received));
            core::Diagnostic error;
            error.code = std::string(session_errors::malformed);
            error.message = "unhandled session message kind";
            return core::Result<void>::failure(std::move(error));
        };
    }
    // GC checkpoint recovery has independent allocation limits and named candidate
    // refusals. Dispatch its reserved kinds (galactic_recovery_kind: 90..98, 111..115) before the gameplay frame cap.
    void set_galactic_recovery_handler(std::function<void(Received)> handler) { galactic_recovery_handler_ = std::move(handler); }
    // An obsolete owner discards ordinary traffic. A published owner awaiting
    // release retains it in a bounded queue for normal receive after release. The
    // bound counts per sender, and the connection of a sender that exceeds it is
    // closed. It fails only when that sender is `needed`: a returner's source.
    [[nodiscard]] core::Result<void> pump_galactic_recovery(bool obsolete_owner = false, bool published_owner = false,
        std::optional<PeerIndex> needed = {});
    [[nodiscard]] SessionOptions recovery_options() const { return options_; }
    void set_galactic_recovery_gate(std::function<bool()> gate) { galactic_recovery_gate_ = std::move(gate); }
    // The agreed tick at which that gate holds everybody for a player's return, while one is named. A save whose own tick lies after it
    // could never be captured, so its leader refuses it as busy and the requester asks again after the return (#11426).
    void set_galactic_recovery_fence(std::function<std::optional<std::uint64_t>()> fence) { galactic_recovery_fence_ = std::move(fence); }
    // #10108: a survivor that goes back to this core after an aborted return keeps the frames its replacement received.
    void adopt_galactic_recovery_input(LockstepSession& replaced);
    // A player who was removed while it was cut off is told so when its links are back. That stays owed when this session replaces
    // `replaced` for another player's return. Call after restore_recovery_frontier().
    void keep_removals(const LockstepSession& replaced) { if (mesh_ && replaced.mesh_) mesh_->keep_removals(*replaced.mesh_); }
    // Hot join C3: the seat belongs to a new person; what this peer still owed its former player must not reach them, and what that
    // player's stream was closed for is not held against them.
    void forget_removal(PeerIndex peer) { if (mesh_) mesh_->forget_removal(peer); if (peer < rejected_.size()) rejected_[peer].reset(); }
    // Hot join C3, a new person's own first session, before its first pump: it never plays. It only listens for the recovery that
    // replaces it, as the session of a player whose connection was lost does.
    void await_recovery(core::Diagnostic reason) { if (!recorded_zero_ && !failure_) failure_ = std::move(reason); }
    // Opt-in for modes supporting replayable synthetic departure inputs. Without it,
    // closed/silent streams retain the fail-closed LAN-1 behavior.
    using EncodeDeparture = std::function<core::Result<std::vector<std::uint8_t>>(sim::SeatCommandKey)>;
    void enable_departures(EncodeDeparture encode) { encode_departure_ = std::move(encode); }
    // Protocol (little-endian): proposal 48,target:u32,reason:u8,frontier:u64;
    // recovery 49,target:u32,sealed batch; ready 50,target:u32; ack 51,target:u32,cutoff:u64.
    // One seat's proposal is only its word: this peer joins the vote once it has a sign of its own that the target is gone
    // (departure_sign, gone_silent) or two seats vote for it (seconded). Until then the vote waits in its sender's queue and play goes
    // on (#12403); a voter that plays on as well has taken its vote back (drop_overtaken_vote).
    // Suspicion freezes stepping and snapshots this peer's consecutive receive frontier.
    // Each survivor sends its retained batches before ready. After every ready, all
    // choose the maximum proposed frontier: the first tick missing from the union.
    // If recovery contains an ordinary quit, its original stamp is the agreed cutoff
    // instead; a survivor that already executed it still votes and relays that batch.
    // Otherwise this preserves inputs already executed by a faster survivor (a minimum without
    // rollback would not). All acknowledge that cutoff; only then may stepping resume.
    // Recovery validates the original seat/sequence and conflicts; it never restamps.
    // The synthetic quit executes at cutoff, with no missing batch treated as empty
    // before agreement. Further batches for that seat are excluded. Retained recovery
    // history and cutoff lead are bounded by sealed_input_horizon(D) = 2*D+2. An overlapping departure or
    // failed survivor stream fails closed rather than guessing a new voting roster.
    // A real desync freeze never starts application-liveness expiry. A drained
    // closed voter at the completed final-tick hash barrier gives link_closed in
    // both modes; a silent voter expires with stalled instead. Replay cannot
    // admit a new quit beyond its agreed final tick.
    // Called after frame service and monitor recording. LAN-6/GC own departure policy;
    // a policy requiring exchange agreement uses the monitor gate before applying it.
    void set_departure_handler(std::function<core::Result<void>(std::span<const sim::SeatCommandKey>)> handler) {
        departure_handler_ = std::move(handler);
    }

private:
    LockstepSession(SessionAdapter& adapter, MessageTransport& transport, std::vector<PeerSeat> seats,
        SessionOptions options, SessionMonitor* monitor);
    std::shared_ptr<lockstep_detail::BusyNotifier> busy_;
    std::vector<std::uint64_t> busy_heard_; // per peer: the pump time its latest busy notice was read
    std::vector<std::uint64_t> heard_ms_;   // per peer: the pump time its latest frame of any kind was read
    [[nodiscard]] bool plays_held_input() const;
    [[nodiscard]] core::Result<void> receive(Received received);
    [[nodiscard]] core::Result<void> receive_batch(const Received& received, bool recovery);
    [[nodiscard]] core::Result<void> receive_monitor(const Received& received);
    [[nodiscard]] core::Result<void> reject_frame(PeerIndex from, core::Diagnostic error);
    [[nodiscard]] core::Result<void> reject_frame(PeerIndex from, std::string_view code, std::string message);
    [[nodiscard]] core::Result<void> seal();
    [[nodiscard]] core::Result<void> receive_timing(const Received& received);
    [[nodiscard]] core::Result<void> advance_timing();
    // Drops an unagreed delay proposal that only departed voters still hold up, when nobody else remains to agree it.
    void drop_orphaned_timing(bool receive_drained);
    [[nodiscard]] core::Result<void> broadcast_timing(const std::vector<std::uint8_t>& frame);
    [[nodiscard]] core::Result<void> notify_timing();
    [[nodiscard]] core::Result<void> acknowledge_timing();
    [[nodiscard]] bool timing_voter(PeerIndex peer) const noexcept;
    // Where a wait for `voters` counts from: its start (or the end of this peer's own later standstill), or the oldest of
    // their latest busy notices if every one is newer.
    [[nodiscard]] std::uint64_t wait_start(std::uint64_t since_ms, std::span<const PeerIndex> voters) const noexcept;
    // The voter heard from least recently: the one a timed-out wait names.
    [[nodiscard]] PeerIndex quietest(std::span<const PeerIndex> voters) const noexcept;
    // Tells the other peers this one is busy for as long as the returned handle lives past busy_notice_ms. The caller
    // uses no transport while it holds the handle.
    [[nodiscard]] std::shared_ptr<void> busy_span(std::uint64_t tick);
    [[nodiscard]] bool can_replay_control(std::span<const std::uint8_t> bytes) const noexcept;
    [[nodiscard]] core::Result<void> apply_reconnect_control(std::span<const std::uint8_t> bytes);
    [[nodiscard]] core::Result<void> restore_future_timing(std::span<const std::uint8_t> bytes);
    struct TimingEvent {
        std::uint64_t tick{}, delay{};
        friend bool operator==(const TimingEvent&, const TimingEvent&) = default;
    };
    struct TimingAgreement {
        TimingEvent event;
        std::vector<bool> ready;
        bool proposed{};
        std::uint64_t since_ms{};
        bool retained{};
        std::uint32_t deferrals{}; // expired deadlines of this agreement that were held (AdaptiveTiming::hold_on_expiry)
    };
    [[nodiscard]] core::Result<void> begin_departure(PeerIndex target, DepartureReason reason, bool expired = false);
    [[nodiscard]] core::Result<void> send_departure_vote(PeerIndex target, DepartureReason reason,
        std::optional<PeerIndex> recipient = {});
    // host_continues while at most one other seat stays in the match. `applies`: the rules of two hold; `other`: that seat (none: this one
    // is the last). A seat whose leave is sealed here does not stay. A seat whose departure is still being agreed counts as gone only
    // once the other survivor voted for it (or the room's agreement removed it): before that this seat alone may have lost everybody,
    // and the others play on without it.
    struct Pair { bool applies{}; std::optional<PeerIndex> other; };
    [[nodiscard]] Pair pair() const noexcept;
    // The host of two (the last seat too), and the guest that has not chosen to go on alone.
    [[nodiscard]] bool keeps_campaign() const noexcept { const auto two = pair(); return two.applies && (!two.other || self_ < *two.other); }
    [[nodiscard]] bool awaits_host() const noexcept { return guest_of_two() && !alone_; }
    // Nobody else takes part in a departure agreement any more: the other seat of two is lost, or gone.
    [[nodiscard]] bool settles_alone() const;
    // A peer whose stream is open but that stayed silent past a deadline: the host of two departs it, every other session ends.
    [[nodiscard]] core::Result<void> lose_peer(PeerIndex peer, std::string_view cause);
    // The pair-loss agreement holds a match of two for its missing player (MeshIncidentOptions::host_decides_pair). It then owns a lost
    // pair: a replaced connection gets the lost frames again, and the host departs the guest only when the agreement gives it up.
    [[nodiscard]] bool holds_pair() const noexcept { return mesh_ && options_.mesh && options_.mesh->host_decides_pair && pair().applies; }
    // The host of two without that hold: a transport may put a new connection in place of one that never read closed here. What was in flight is lost
    // all the same, so the guest's stream counts as closed once it is no longer the one this session began with.
    // The guest without that hold only learns of its loss by a refused frame (send_lost); here its hash monitor is told to leave such a frame to it.
    void observe_pair_stream();
    [[nodiscard]] bool stream_closed(PeerIndex peer) const { return rejected_[peer] || transport_->link(peer) == LinkState::closed || lost_peer_ == peer; }
    // After a refused send: is the stream gone? The connection can be replaced between two pumps or within one, and a transport
    // refuses frames while the new one is still opening. That loss is settled by the departure rules, never by the send.
    // A refusal by the same, still open stream is none.
    [[nodiscard]] bool send_lost(PeerIndex peer);
    void abandon_timing();
    [[nodiscard]] core::Result<void> receive_departure(const Received& received, bool deferred = false);
    [[nodiscard]] core::Result<void> check_departure_prefix(PeerIndex sender);
    // What this peer knows by itself about a seat that another one votes out: its stream is closed here, its quit arrived, it is
    // already held for its return, or it stopped for a desync recovery.
    [[nodiscard]] bool departure_sign(PeerIndex target) const;
    [[nodiscard]] core::Result<void> advance_departure();
    [[nodiscard]] core::Result<void> service_departures(bool receive_drained);
    [[nodiscard]] core::Result<void> broadcast_departure(const std::vector<std::uint8_t>& frame);
    [[nodiscard]] core::Result<void> receive_reconnect(const Received& received);
    [[nodiscard]] core::Result<void> offer_reconnect(PeerIndex peer, std::uint64_t epoch);
    [[nodiscard]] core::Result<bool> service_reconnect();
    [[nodiscard]] core::Result<std::vector<std::uint8_t>> reconnect_package() const;
    [[nodiscard]] core::Result<void> install_reconnect_package();
    [[nodiscard]] core::Result<void> check_held_survivors() const;
    [[nodiscard]] core::Result<void> reconnect_broadcast(std::span<const std::uint8_t> frame);
    [[nodiscard]] core::Result<void> finish_reconnect();
    void disable_reconnect(std::string message);
    void reconnect_notice(std::string_view code, std::string message);
    [[nodiscard]] core::Result<void> report_replay_progress(std::uint64_t tick);
    [[nodiscard]] core::Result<void> service_mesh(std::uint64_t now_ms, bool receive_drained);
    [[nodiscard]] core::Result<void> send_mesh_control(PeerIndex peer, const std::vector<std::uint8_t>& frame);
    [[nodiscard]] core::Result<void> restore_mesh_controls(PeerIndex peer);
    [[nodiscard]] core::Result<void> queue_mesh_departure(const Received& received, bool& queued);
    [[nodiscard]] MeshSeats mesh_voters() const noexcept;
    // The agreed active set of the pair-loss incident: the voters minus every seat that is leaving by an ordinary departure
    // (its quit batch arrived, or a timeout/disconnect agreement names it). Every seat has received a quitter's batch before
    // it can see the quitter's link close, so all seats leave it out at the same point of their own streams.
    [[nodiscard]] MeshSeats mesh_active() const noexcept;
    [[nodiscard]] bool mesh_excluded(PeerIndex peer) const noexcept { return (mesh_removed_ & mesh_seat(peer)) != 0; }
    [[nodiscard]] core::Result<void> receive_resync(const Received& received);
    [[nodiscard]] core::Result<bool> service_resync();
    [[nodiscard]] core::Result<void> service_deferred_resync();
    [[nodiscard]] core::Result<void> start_resync(std::uint64_t epoch, std::uint64_t tick);
    [[nodiscard]] core::Result<void> resync_broadcast(std::span<const std::uint8_t> frame);
    [[nodiscard]] core::Result<void> receive_abort(const Received& received);
    [[nodiscard]] std::string resync_log_hash() const;
    [[nodiscard]] core::Result<void> stage_resync();
    struct ResyncVote { std::string state, log; friend bool operator==(const ResyncVote&, const ResyncVote&) = default; };
    // Queue limits are charged to the stream that can be rejected for exceeding them.
    struct FrameBudget {
        std::size_t frames{}, bytes{};
        bool reserve(std::size_t size, std::uint64_t frame_limit, std::size_t byte_limit) {
            if (frames >= frame_limit || bytes > byte_limit || size > byte_limit - bytes) return false;
            ++frames; bytes += size;
            return true;
        }
    };
    using StreamBudgets = std::array<FrameBudget, max_match_seats>;
    struct ResyncIncident {
        std::uint64_t epoch{}, tick{}, since_ms{};
        std::map<PeerIndex, ResyncVote> votes;
        std::vector<bool> proofs, ready;
        std::optional<PeerIndex> source;
        std::string hash;
        bool sent_vote{}, offered{}, sent_proof{}, sent_ready{}, receiving{};
        std::size_t size{}, sent_bytes{};
        std::array<std::uint8_t, 32> digest{};
        std::vector<std::uint8_t> package;
        std::unique_ptr<SessionAdapter> adapter;
        std::vector<Received> monitor_frames;
        std::vector<Received> deferred;
        StreamBudgets deferred_usage{};
        std::array<std::size_t, max_match_seats> monitor_counts{};
    };
    struct HeldSeat {
        PeerIndex target{};
        std::uint64_t cutoff{}, since_ms{}, epoch{};
        std::vector<bool> proofs, ready, expired;
        bool offered{}, sent_proof{}, sent_ready{}, expiry_sent{}, resuming{};
        std::vector<std::uint8_t> outgoing;
        std::size_t sent_bytes{};
        DepartureReason reason{DepartureReason::disconnect};
        std::uint64_t progress_since_ms{}, progress_bytes{}, progress_tick{};
        std::optional<PeerIndex> source{};
        bool progress_started{}, replay_started{}, unavailable{};
    };
    struct Agreement {
        PeerIndex target{};
        std::vector<std::optional<std::uint64_t>> frontiers;
        std::vector<DepartureReason> reasons;
        std::vector<bool> ready;
        std::vector<std::optional<std::uint64_t>> acknowledgements;
        std::optional<std::uint64_t> cutoff;
        std::uint64_t since_ms{};
        bool reconnect_expired{};
        bool pair_loss{};
        std::uint64_t reconnect_epoch{};
    };
    [[nodiscard]] core::Diagnostic connection_loss(PeerIndex peer, std::string_view cause);
    [[nodiscard]] core::Result<PumpResult> fail(core::Diagnostic diagnostic, bool announce = true);
    struct CheckpointBarrier {
        std::uint64_t epoch{}, since_ms{};
        PeerIndex leader{};
        std::vector<std::optional<std::uint64_t>> drains;
        std::vector<bool> voters;
        std::map<PeerIndex, CheckpointProof> proofs;
        std::optional<std::uint64_t> cutoff, decision_since_ms;
        // The first pump that knows the cutoff, and the first one after this peer's own capture. The waits for the others start
        // again at both: a long step before the trigger or a long capture is not counted against the next answer (#8954).
        std::optional<std::uint64_t> cutoff_since_ms, captured_since_ms;
        std::uint64_t own_tick{}, own_tick_ms{}; // the same, for a peer that waits on the leader, at each tick it still runs
        std::size_t answers{};       // the drains and proofs known here
        std::uint64_t answered_ms{}; // and when the last of them came
        bool captured{}, release{}, proofs_matched{}, refusal_requested{};
        std::optional<std::pair<PeerIndex, std::uint64_t>> pair_edge; // holds_pair: the other seat and the connection this barrier began on; its controls are not sent again on another one
        // Observer-only phase marks for the save report; nothing here is read by a decision.
        using Mark = std::chrono::steady_clock::time_point;
        struct Marks {
            Mark begin{}, cutoff{}, limit{}, capture_start{}, capture_end{}, proofs{}, release{};
            bool has_cutoff{}, has_limit{}, has_proofs{}, has_release{};
        } marks;
        std::vector<std::optional<Mark>> drain_at, proof_at;
        std::vector<std::uint32_t> frames_in;
        std::uint32_t frames_out{};
    };
    void report_checkpoint(const CheckpointBarrier&, bool agreed, std::string refusal, std::uint64_t commit_us);
    [[nodiscard]] core::Result<void> begin_checkpoint();
    [[nodiscard]] core::Result<void> receive_checkpoint(const Received&);
    [[nodiscard]] core::Result<bool> service_checkpoint();
    [[nodiscard]] core::Result<void> broadcast_checkpoint(const std::vector<std::uint8_t>&);
    [[nodiscard]] core::Result<void> abort_checkpoint(std::string message, bool broadcast = true, bool busy = false);
    [[nodiscard]] std::vector<Received> take_early_checkpoint(std::uint64_t epoch);
    std::optional<CheckpointCallbacks> checkpoint_callbacks_;
    std::optional<CheckpointBarrier> checkpoint_;
    std::deque<Received> early_checkpoint_;
    std::uint64_t completed_checkpoint_{};
    std::uint64_t refused_checkpoint_{}; // the latest barrier this leader refused
    std::uint32_t checkpoint_attempts_{};
    SessionAdapter* adapter_{};
    std::unique_ptr<SessionAdapter> owned_adapter_;
    MessageTransport* transport_{};
    std::vector<PeerSeat> seats_;
    SessionOptions options_;
    PeerIndex self_{};
    std::vector<std::optional<std::uint64_t>> last_sent_batch_;
    std::uint64_t initial_tick_{}, next_seal_{}, next_sequence_{};
    StageObserver stage_observer_;
    CommitObserver commit_observer_;
    std::vector<std::uint64_t> received_through_;
    std::size_t mesh_tail_bytes_{};
    bool mesh_tail_unavailable_{};
    std::uint64_t mesh_monitor_retry_ms_{};
    std::map<PeerIndex, std::uint64_t> mesh_monitor_generation_;
    struct MeshReplay {
        MeshReplay(std::uint64_t edge, std::uint64_t tick) : initial_generation(edge), generation(edge), cursor(tick) {}
        std::uint64_t initial_generation{}, generation{}, cursor{};
        std::deque<std::vector<std::uint8_t>> controls;
        std::size_t bytes{};
    };
    std::map<PeerIndex, MeshReplay> mesh_replay_;
    std::optional<std::pair<PeerIndex, std::uint64_t>> mesh_departure_ack_;
    struct SettledMeshVotes {
        std::vector<std::optional<std::uint64_t>> frontiers;
        std::vector<DepartureReason> reasons;
    };
    std::map<PeerIndex, SettledMeshVotes> mesh_settled_votes_; // At most the roster's departed seats.
    // Last stream answered for each (quitter, voter) pair, bounded by the roster.
    std::map<std::pair<PeerIndex, PeerIndex>, std::uint64_t> quit_reply_edges_;
    std::vector<std::optional<std::uint64_t>> command_cursors_;
    std::map<std::uint64_t, std::vector<SeatInput>> pending_;
    std::map<std::uint64_t, std::map<PeerIndex, SealedBatch>> ready_;
    std::vector<BatchDigests> accepted_; // by sender
    std::optional<WaitingFor> waiting_;
    std::optional<WaitingFor> monitor_wait_;
    std::optional<std::uint64_t> last_now_;
    // The first pump after this peer's own latest standstill, and the tick it was granted at (SessionOptions::own_stall_ms).
    std::uint64_t resumed_ms_{};
    std::optional<std::uint64_t> resumed_tick_;
    std::optional<core::Diagnostic> failure_;
    bool abort_announced_{};
    std::optional<PeerIndex> abort_from_;
    std::optional<PeerIndex> connection_lost_peer_;
    std::function<core::Result<void>(Received)> handler_;
    std::function<void(Received)> galactic_recovery_handler_;
    std::function<bool()> galactic_recovery_gate_;
    std::function<std::optional<std::uint64_t>()> galactic_recovery_fence_;
    std::deque<Received> galactic_recovery_input_;
    StreamBudgets galactic_recovery_usage_{};
    std::function<core::Result<void>(std::span<const sim::SeatCommandKey>)> departure_handler_;
    SessionMonitor* monitor_{};
    bool recorded_zero_{};
    // Even buffered frames from a rejected stream must not enter the session.
    std::array<std::optional<std::uint64_t>, max_match_seats> rejected_{};
    EncodeDeparture encode_departure_;
    std::optional<Agreement> agreement_;
    struct PendingFrontier {
        std::uint64_t claimed, through, since_ms;
        std::size_t checked{1}; // The proposal itself is first in its stream.
    };
    struct DeferredDeparture {
        Received message;
        PeerIndex target;
        std::optional<PendingFrontier> pending;
        std::optional<std::uint64_t> link_samples{}; // gone_silent: the target's link measurements, and since when they stand still
        std::uint64_t samples_since_ms{};
    };
    // The target of a waiting vote has not been heard for half the completeness time. The voter gives its vote up after all of that
    // time, so a peer whose link never reads closed still answers it before.
    [[nodiscard]] bool gone_silent(DeferredDeparture& vote);
    // The vote at the head of its sender's queue would start a departure that this peer has no sign for yet.
    [[nodiscard]] bool awaits_sign(DeferredDeparture& vote);
    // Two seats that still vote have a checked vote about `target` waiting here. An honest seat starts one only with its own sign, and
    // one seat cannot make two, so together they are a sign.
    [[nodiscard]] bool seconded(PeerIndex target) const noexcept;
    // A voter seals no input while its vote runs. Input of `sender` that it can only have sealed after its waiting vote takes that vote
    // back: its waiting frames go, with their budget.
    [[nodiscard]] bool vote_overtaken(PeerIndex sender) const;
    void drop_overtaken_vote(PeerIndex sender);
    // A waiting vote about `target` that this pump joins if the target's stream is closed here. That close then belongs to the
    // ordinary departure and must not start a pair-loss incident first.
    [[nodiscard]] bool vote_joins_now(PeerIndex target) const noexcept;
    // Keep each proposal's input frontier as it was when that vote arrived.
    std::map<PeerIndex, std::deque<DeferredDeparture>> deferred_departures_;
    StreamBudgets deferred_departure_usage_{};
    std::vector<bool> departed_;
    std::vector<bool> quit_in_batch_;
    std::vector<bool> quit_seen_; // a received batch of this seat carries a departure command
    std::vector<std::map<std::uint64_t, SealedBatch>> recovery_;
    std::map<PeerIndex, DepartureEvent> agreed_departures_;
    std::vector<PeerIndex> lost_voters_; // while plays_held_input(): the seats whose hash votes are not waited for
    std::optional<TimingAgreement> timing_;
    std::optional<TimingEvent> last_timing_;
    std::uint64_t next_policy_tick_{}, retained_delay_{}, retain_until_{};
    std::uint64_t lower_delay_candidate_{};
    unsigned lower_delay_samples_{};
    std::vector<InputReceiptStats> input_receipts_;
    std::optional<std::chrono::steady_clock::time_point> last_pump_at_;
    std::optional<std::chrono::steady_clock::time_point> poll_window_at_;
    double max_poll_gap_ms_{};
    std::uint64_t timing_deferrals_{};
    std::optional<HeldSeat> held_;
    std::uint64_t reconnect_epoch_{};
    std::uint64_t completed_reconnect_epoch_{}, last_hello_ms_{};
    std::size_t hello_attempts_{};
    bool reconnect_available_{true}, replay_in_progress_{};
    std::optional<core::Diagnostic> reconnect_notice_;
    bool rejoin_hello_sent_{}, rejoin_offer_received_{}, rejoin_restored_{};
    std::string last_reconnect_hash_;
    std::optional<Received> pending_rejoin_;
    struct RejoinChallenge {
        std::uint64_t epoch{};
        RejoinNonce nonce{};
        bool consumed{}, transfer{};
    };
    std::map<std::pair<PeerIndex, bool>, RejoinChallenge> issued_challenges_;
    std::map<PeerIndex, RejoinNonce> returning_nonces_;
    std::uint64_t link_hello_ms_{};
    std::size_t link_hello_attempts_{};
    std::map<PeerIndex, std::string> pending_rejoin_proofs_;
    std::map<PeerIndex, std::string> pending_expiry_proofs_;
    std::optional<std::uint64_t> expired_reconnect_epoch_;
    std::vector<std::uint64_t> recovered_control_ticks_;
    bool admit_history_order(PeerIndex peer, const SeatInput& input);
    std::array<SeatHistoryBudget, max_match_seats> history_budgets_{};
    std::size_t reconnect_bytes_{}, incoming_size_{};
    std::array<std::uint8_t, 32> incoming_digest_{};
    std::vector<std::uint8_t> incoming_package_;
    std::vector<std::vector<std::uint8_t>> reconnect_log_;
    std::map<std::uint64_t, std::vector<std::vector<std::uint8_t>>> reconnect_controls_;
    std::optional<ResyncIncident> resync_;
    std::unique_ptr<MeshIncident> mesh_;
    MeshSeats mesh_removed_{};
    std::deque<PeerIndex> mesh_pending_;
    std::deque<Received> mesh_early_;
    std::map<PeerIndex, std::uint64_t> mesh_early_since_ms_;
    StreamBudgets mesh_early_usage_{};
    std::vector<MeshIncidentResult> mesh_results_;
    std::uint64_t resync_epoch_{}, initial_input_delay_{};
    std::optional<std::uint64_t> refused_resync_epoch_;
    struct DeferredVote { Received message; std::uint64_t tick, since_ms; bool ahead; };
    std::map<PeerIndex, DeferredVote> deferred_resync_votes_; // at most one fixed-size vote per active peer
    bool resync_staging_{};
    bool recovery_split_{};
    bool alone_{}; // host_continues: this guest chose to go on without the host
    // host_continues: the other seat of two whose stream this one watches, and the one it knows to be lost.
    std::optional<PeerIndex> watched_peer_, lost_peer_;
    bool guest_seen_open_{};
    std::uint64_t guest_edge_{};
    std::optional<SeatInput> recovery_rejoin_;
};

} // namespace eawr::net
