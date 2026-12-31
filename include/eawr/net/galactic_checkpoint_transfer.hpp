#pragma once

#include "eawr/core/checkpoint_limits.hpp"
#include "eawr/net/galactic_setup.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace eawr::net {

// Coordinator-reserved pre-setup messages. These never enter the setup or input tail queues.
inline constexpr std::uint8_t save_manifest_kind = 90, save_chunk_kind = 91,
    save_progress_kind = 92, save_restore_kind = 93, save_cancel_kind = 94;
inline constexpr std::size_t save_chunk_bytes = 64U * 1024U;
// Unacknowledged chunks per peer. The host also tops the window up as soon as an
// acknowledgement arrives, so a small save needs a couple of frames, not one per window.
inline constexpr std::size_t save_window_bytes = 2U * 1024U * 1024U;
inline constexpr std::size_t save_window_chunks = save_window_bytes / save_chunk_bytes;
// A transfer into a running match: the online library drops what goes over 1 MiB unread at a busy returner and sends it again.
inline constexpr std::size_t match_window_bytes = 14U * save_chunk_bytes;
// WAN and unknown paths start at 2.1 Mbit to protect the other players before the first measurement.
inline constexpr std::uint32_t match_send_rate_start = 256U * 1024U;
// Send-rate floors (bytes/s). The provider seeds a WAN link's rate once and 64 KiB/s then pinned an 86 MB save at
// ~62 KB/s (23 min). A transfer lifts each receiving link's floor for its own duration: 512 KiB/s TOTAL, split over
// the receivers still downloading (never below the base), so the host's uplink need is about 4.2 Mbit whatever the
// room size. The base floor goes back on a link when its transfer ends or is abandoned.
inline constexpr std::uint32_t save_send_rate_base = 64U * 1024U;
// The transport's own maximum, put back on a link when its transfer ends.
inline constexpr std::uint32_t save_send_rate_release_max = 64U * 1024U * 1024U;
inline constexpr std::uint32_t save_send_rate_total = 512U * 1024U;
[[nodiscard]] constexpr std::uint32_t save_receiver_rate_floor(std::uint32_t receivers) noexcept {
    const auto share = receivers ? save_send_rate_total / receivers : save_send_rate_total;
    return share > save_send_rate_base ? share : save_send_rate_base;
}
inline constexpr std::size_t save_description_limit = 160, save_date_limit = 80;
// The text of a refusal (cancel frame) as it goes on the wire, both ways between host and guests. A saved-seat refusal names the seat, its
// faction and every binding, seat and observer row it checked: a 6-seat room needs well under this; a longer text is cut at a character
// boundary, never mid-sequence.
inline constexpr std::size_t save_refusal_limit = 2048;
// Manifest extension 2 carries display-only text; an absent extension is the legacy lobby form.
inline constexpr std::uint8_t save_display_metadata_version = 2;
// Bound the stored bytes in flight, including legacy raw saves. The checkpoint decoder independently caps expansion.
inline constexpr std::size_t save_transfer_limit = core::checkpoint_byte_limit;

// Present only on an explicitly recovery-only transfer. The agreed offer remains
// byte-exact; a loading-barrier tick-zero base is never a selectable lobby save.
struct RecoveryTransferIdentity {
    std::uint64_t initial_tick{};
    sim::SeatId source{}, target{};
    std::array<std::array<std::uint8_t, 32>, 4> proof{}; // file, state, frontier, offer
};
struct SaveManifest {
    std::uint64_t epoch{}, byte_length{};
    std::vector<PeerIndex> peers; // staging stream indices, in dense offer-seat order; host first
    // Includes build/content identities, N, frontier, mapping/terms and saved logical seats.
    SetupOffer offer;
    std::optional<RecoveryTransferIdentity> recovery{};
    std::string description, date; // Untrusted display text, excluded from the offer and restore proof.
};
struct SaveTransferView {
    std::uint64_t epoch{}, received{}, total{};
    // Receiver: memory taken for the file so far. It follows what arrived (at most twice that, from save_window_bytes on), never the size
    // a sender only declares.
    std::uint64_t reserved{};
    bool restored{}, agreed{};
    // #8912: how far each peer's restore has come ("Restoring: step X of N"), from the heartbeat a restoring guest sends every
    // couple of seconds. Host: one row per guest that reported; guest: its own (restore_step of restore_steps). Zero: not reported.
    struct RestoreStep { PeerIndex peer{}; std::uint32_t step{}, steps{}; };
    std::vector<RestoreStep> restoring;
    // #6130 timing, in the caller's millisecond clock. Host: first chunk sent .. last chunk acknowledged
    // (every guest), then .. every guest restored. Guest: first chunk received .. last chunk received,
    // then .. restore finished. `pumps` counts pump calls from selection (host) or manifest (guest) to done.
    std::uint64_t chunks{}, first_chunk_ms{}, last_chunk_ms{}, restored_ms{}, pumps{};
    // Guest only: how long the restore really took, on a steady clock (the caller's `now` is one value per lobby frame, so a
    // restore that blocks the frame does not show in restored_ms - last_chunk_ms). Zero until it has finished.
    std::uint64_t restore_wall_ms{};
    bool timed_chunks{};
    // Host: the guests that have not yet reported their own restore of the selected save (empty when nothing is selected or the
    // transfer was refused). The lobby names them in its waiting line.
    std::vector<PeerIndex> unrestored;
    std::optional<core::Diagnostic> refusal;
};

// Caller-driven on the staging transport owner. One buffer per receiver that grows with the bytes received,
// one immutable host buffer shared by all sends, at most save_window_chunks unacknowledged chunks
// per peer. Call receive only for kinds 90..94 and pump even while UI is unready.
class GalacticCheckpointTransfer final {
public:
    using Restore = std::function<core::Result<void>(const SaveManifest&, std::span<const std::uint8_t>)>;
    // False keeps the lobby manifest contract strict, including N > 0.
    explicit GalacticCheckpointTransfer(bool recovery_only = false);
    using AsyncRestore = std::function<core::Result<bool>(const SaveManifest&,
        std::shared_ptr<const std::vector<std::uint8_t>>)>;
    // Recovery only: the seats of the running match's agreed table. A seat added after Start is in no setup offer; the offer itself stays
    // the original one, byte for byte. Both ends set it before the first frame; without it only the offer's seats are served.
    void allow_seats(std::vector<sim::SeatId>);
    ~GalacticCheckpointTransfer();
    GalacticCheckpointTransfer(GalacticCheckpointTransfer&&) noexcept;
    GalacticCheckpointTransfer& operator=(GalacticCheckpointTransfer&&) noexcept;
    // `host_pending` (#8912): the host sends the save to every guest NOW and restores it itself meanwhile (every peer restores at
    // the same time). `Restore` is then not called; the host reports its own restore with host_restored(), and the room is agreed
    // only when the host and every guest have restored.
    [[nodiscard]] core::Result<void> select(MessageTransport&, SaveManifest,
        std::shared_ptr<const std::vector<std::uint8_t>>, Restore, std::uint64_t now, bool host_pending = false);
    void host_restored(std::uint64_t now);
    // Hot join C3, a new person's first base. The receiver looks at a manifest whose size and form are valid before any memory is taken
    // for the file. A failure refuses the transfer; success is sent to the sender as a progress of 0.
    using AcceptManifest = std::function<core::Result<void>(const SaveManifest&)>;
    using AcceptOffer = std::function<core::Result<void>(const SetupOffer&)>; // GalacticFirstBase: the new person's look at the offer
    void set_accept_manifest(AcceptManifest accept) { accept_manifest_ = std::move(accept); }
    // Its sender: no chunk leaves before that yes. Only for a recovery transfer; call before select. Without it nothing changes on the wire.
    void require_acceptance() { acceptance_required_ = true; }
    // Guest: where the running restore is (step of steps); read from the pump, so it must be cheap and thread-safe.
    using RestoreProgress = std::function<std::pair<std::uint32_t, std::uint32_t>()>;
    void set_restore_progress(RestoreProgress);
    [[nodiscard]] core::Result<void> receive(MessageTransport&, const Received&, Restore, std::uint64_t now);
    // Polls the callback from pump after the final chunk; false means the private
    // worker is still restoring. No ACK is sent before it returns true.
    [[nodiscard]] core::Result<void> receive_recovery(MessageTransport&, const Received&, AsyncRestore, std::uint64_t now);
    // The same private-worker restore for a lobby receiver (#6130): the final chunk is acknowledged at once, the callback is
    // polled from pump until it answers true, and the restore ACK waits for it. The verified file stays retained
    // (`restored_bytes`) afterwards. The callback runs on the caller's thread and must not block.
    [[nodiscard]] core::Result<void> receive_async(MessageTransport&, const Received&, AsyncRestore, std::uint64_t now);
    [[nodiscard]] core::Result<void> pump(MessageTransport&, std::uint64_t now);
    // #6178 follow-up: a progress observer for the lobby log. Called with a short event name (selected, manifest-sent, manifest,
    // first-chunk, chunk, chunk-ack, restore-start, restore-end, peer-restored, agreed, refused) and a "key=value" detail
    // string that carries the caller's millisecond clock as now=. It never carries payload bytes, addresses or hashes.
    using Trace = std::function<void(std::string_view event, const std::string& detail)>;
    void set_trace(Trace);
    // The transport is about to go away: puts its links' rate bounds back and forgets it. The transfer itself goes on; a later
    // pump pins the links of the transport it is given. Must be called before a pumped transport dies (#11139).
    void detach(MessageTransport&);
    void cancel(MessageTransport&, std::string reason);
    // Explicit New Campaign only; stale epoch high-water mark survives. A link still pinned to a transfer rate is put back
    // to the transport's own bounds first (the transport that pinned it must still be alive; every in-tree owner resets
    // while it holds the transport).
    void reset();
    // #9795: a different room starts its own selection epochs from the beginning, so the high-water mark of the room just left
    // must not judge the new room's first manifest. Everything reset() does, plus the mark itself. Only the owner that learns of
    // a room change calls it (the lobby backend, when the room identifier changes); inside one room the mark still applies.
    void new_room();
    [[nodiscard]] SaveTransferView view() const;
    [[nodiscard]] const SaveManifest* manifest() const;
    // The verified lobby receiver buffer, retained without a second file copy.
    [[nodiscard]] std::shared_ptr<const std::vector<std::uint8_t>> restored_bytes() const noexcept;
    [[nodiscard]] static bool handles(std::span<const std::uint8_t> frame) noexcept {
        return !frame.empty() && frame.front() >= save_manifest_kind && frame.front() <= save_cancel_kind;
    }
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
    std::shared_ptr<Trace> trace_; // shared with every Impl this object creates, so a reset keeps the observer
    std::shared_ptr<RestoreProgress> restore_progress_; // same for the guest's restore progress source
    AcceptManifest accept_manifest_;
    bool acceptance_required_{};
};
} // namespace eawr::net
