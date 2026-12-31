#pragma once

#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/platform/live_game_session.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// GCMP-03 (#4359): the lockstep seam of the live parent session, modelled on the tactical LiveStepDriver. With a
// driver installed (LiveGameSession::Options::step_driver) the session never stamps commands locally and never decides
// a tick on its own clock: local orders reach the driver as untimed seat inputs, and a tick runs only when the driver
// returns the one the agreed frontier released. Engine-side only; presentation never includes this header.
namespace eawr::platform {

struct RecoveredGameOwner {
    std::shared_ptr<campaign::GameSession> session;
    std::shared_ptr<const CampaignServiceConfiguration> services;
    std::uint64_t completed_tick{};
};

// The references live for one call and belong to the simulation thread.
struct LiveGameStepContext {
    campaign::GameSession& game;
    const sim::PartitionExecutor& executor;
    // False: service the transport but run no tick (the cadence is not due yet).
    bool advance_allowed{true};
    // Engine-side commands (GC AI, scripts) for the tick about to execute. The driver calls it after installing the
    // agreed input and before stepping, on every peer, so the commands never travel.
    std::function<std::vector<sim::galactic::GameCommand>(std::uint64_t)> command_source;
    // A refused local order, reported to rejected_orders().
    std::function<void(core::Diagnostic)> reject;
    // The same refusal with the order it concerns, so the session can settle a save request that never reached the
    // sealed input (otherwise its outcome stays requested and blocks every later save). Set by the live session.
    std::function<void(const LiveGameOrder&, core::Diagnostic)> reject_order{};
    // A refusal of one order: reported to rejected_orders() and, for a save request, settled as rejected.
    void refuse(const LiveGameOrder& order, core::Diagnostic error) const {
        if (reject_order) reject_order(order, error);
        reject(std::move(error));
    }
    // Engine-only, after independent all-peer barrier proof. The driver prepares
    // every fallible frontier object first, calls once, and returns no tick from
    // this step: the next context borrows the new owner. No player-load prologue.
    std::function<core::Result<void>(RecoveredGameOwner)> adopt_recovered_owner{};
    // Local diagnostics only. A manual slot name never travels with its request token.
    std::function<std::string(const sim::galactic::GalacticEvent&, bool copy)> save_filename{};
};

// Filled by the writer's session after the barrier (#8828): the sim-thread publish and the disk thread's write. Shared with the
// match that owns the per-save log line, which prints the two numbers once `done` is set. Observer only.
struct SaveWriteTimes {
    std::atomic<std::uint64_t> publish_us{}, disk_us{};
    // Why no file was written: set before `done` (the release store publishes it), empty for a written file.
    std::string failure{};
    std::atomic<bool> done{};
};

struct AgreedGameSave {
    sim::galactic::GalacticEvent event;
    std::uint64_t completed_tick{};
    std::vector<std::uint8_t> bytes;
    std::optional<core::Diagnostic> failure;
    // The failure is transient (a timing or roster transition overlapped the capture): nothing was saved and the
    // request should simply be issued again, not reported.
    bool retry{};
    // The agreed container the bytes were written from (#8828). When set, the writer edits its sections for the file and
    // writes it once, instead of parsing `bytes` again; the bytes stay the agreed ones. Empty for a failure or a fake driver.
    std::shared_ptr<checkpoint::Checkpoint> container{};
    std::shared_ptr<SaveWriteTimes> write_times{};
    // #8806: set on a peer that did not request the save: its own copy of the agreed prebattle autosave, for this local seat.
    // `container` is always set then and `bytes` is empty.
    std::optional<sim::SeatId> copy_for{};
};

class LiveGameStepDriver {
public:
    virtual ~LiveGameStepDriver() = default;
    [[nodiscard]] virtual bool may_save(sim::SeatId) const noexcept { return false; }
    [[nodiscard]] virtual std::optional<AgreedGameSave> take_agreed_save() { return {}; }
    // The completed tick of the last agreed save this peer COMMITTED (every voter proved it and the leader released it), on every
    // peer alike; nothing while none was. A refused or failed barrier never reports one, and a local disk-write result never
    // does. The pre-battle autosave window (#8828 D) restarts on this and on nothing else.
    [[nodiscard]] virtual std::optional<std::uint64_t> last_agreed_save_tick() const noexcept { return {}; }
    // One save-log line from the session (the skipped pre-battle autosave, #8828 D). Observer only; the driver owns the sink.
    virtual void save_log_line(std::string_view) {}
    // #8807: the match is over and can no longer run a save barrier. The live session settles every save still waiting
    // for one, instead of leaving the player's click pending for ever.
    [[nodiscard]] virtual bool saves_closed() const noexcept { return false; }
    // #8954: a save barrier is open: the players are capturing or comparing the save. The match bounds that wait itself, so a
    // save waiting for it is making progress. Read from any thread, also while the simulation thread is inside its capture.
    [[nodiscard]] virtual bool save_barrier_open() const noexcept { return false; }
    // #8807: the match ended for a lost connection, so the other players cannot agree on a save, but this peer still
    // holds the state it stopped at. The live session may then write a local, non-agreed save of that state. It is the last
    // agreed state, or, after a link went silent, up to the input delay and one tick past it (#8954): this peer runs out the
    // input it already had from the others, together with its own that they never got.
    [[nodiscard]] virtual bool local_save_open() const noexcept { return false; }
    // #8889: the local seat's SeatLeave has gone out to every other seat (its batch is sealed and sent), or the match no
    // longer sends anything (it ended). The viewer submits that SeatLeave, then waits for this, for a short bound, before it
    // tears the session down so a deliberate leave reaches the others at once instead of looking like a lost connection.
    // Only meaningful after the leave was submitted: a lockstep driver answers false until the batch is sealed. A driver
    // with no lockstep has nothing to send and answers true.
    [[nodiscard]] virtual bool leave_settled() const noexcept { return true; }
    // Hot join C3: the names of the people who took a seat after the start. They replace LiveSaveOptions::seating in every save
    // from then on. Any thread; the live session may hold its own locks (as for may_save).
    [[nodiscard]] virtual std::vector<LiveSaveSeating> seating_changes() const { return {}; }
    // #9636: the live session ends on a fault the driver did not see itself (a child battle refusal, a script fault). A
    // networked driver tells the other peers and ends its own match with that code, so no peer meets a lost link first.
    virtual void announce_failure(const core::Diagnostic&) noexcept {}
    // Called once on the simulation thread when the live loop exits, including on failure.
    // No further step calls belong to this live session; release borrowed session references.
    virtual void session_ended() noexcept {}
    // The seats whose pause the executing tick refused, borrowed until the next step (simulation-thread only).
    // The live owner releases local pending pause hints; this never decides simulation state.
    [[nodiscard]] virtual std::span<const sim::SeatId> pause_refusals() const noexcept { return {}; }
    // The completed parent tick, or nothing while the frontier holds it. A failure ends the live session.
    virtual core::Result<std::optional<campaign::GameTick>> step(
        LiveGameStepContext& context, std::span<const LiveGameOrder> orders, std::uint64_t now_ms) = 0;
};

} // namespace eawr::platform
