#pragma once

#include "lan_match.hpp"
#include "lan_diagnostics.hpp"
#include "online_match.hpp"
#include "match_transport.hpp"
#include "skirmish_prepare.hpp"
#include "eawr/net/desync_monitor.hpp"
#include "eawr/net/match_chat_hub.hpp"
#include "eawr/net/match_pause.hpp"
#include "eawr/net/match_pause_replay.hpp"
#include "eawr/net/setup.hpp"
#include <span>
#include "eawr/net/lan_credentials.hpp"
#include "eawr/net/tactical_input.hpp"
#include "eawr/net/tcp_transport.hpp"
#include "eawr/presentation/ui/time_controls.hpp"

#include <algorithm>
#include <filesystem> // include-guard: keep
#include <atomic>
#include <chrono>
#include <deque>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <thread>
#include <set>
#include <utility>
#include "eawr/core/stop_thread.hpp"

namespace eawr::presentation::godot_backend::lan_detail {

namespace tactical = sim::tactical;
using Bytes = std::vector<std::uint8_t>;
using DriverResult = core::Result<bool>;
std::string_view command_kind(const tactical::CommandPayload& payload);
struct InputTime { std::uint64_t tick{}, frame{}; std::int64_t epoch{}, steady{}; std::uint64_t ui_epoch{}; };
InputTime input_time(std::uint64_t tick, std::uint64_t frame = 0);
class LanTrace {
public:
    explicit LanTrace(const std::filesystem::path& path) {
        if (path.empty()) return;
        output_.open(path);
        if (!output_) { failed_ = true; return; }
        output_ << "event,seat,sequence,kind,tick,frame,epoch_us,steady_us,ui_epoch,target_tick,seal_frontier\n";
        output_.flush();
        if (!output_) failed_ = true;
    }
    bool failed() const { return failed_.load(); }
    void note(std::uint64_t tick, std::uint64_t frame, std::uint64_t ui_epoch) {
        if (!output_.is_open()) return;
        const std::lock_guard lock(mutex_); marker_ = input_time(tick, frame); marker_->ui_epoch = ui_epoch; native_entry_.reset();
    }
    void native_input(std::uint64_t tick, std::uint64_t epoch) {
        if (!output_.is_open()) return;
        const std::lock_guard lock(mutex_);
        native_entry_ = input_time(tick); native_entry_->ui_epoch = epoch;
    }
    void issue(std::uint64_t sequence, std::uint64_t epoch) {
        if (!output_.is_open()) return;
        const std::lock_guard lock(mutex_);
        if (marker_) { auto time = input_time(marker_->tick, marker_->frame); time.ui_epoch = epoch;
            issued_.emplace(sequence, Issued{*marker_, time, native_entry_}); marker_.reset(); }
    }
    void submitted(sim::SeatCommandKey key, std::string_view kind, std::uint64_t tick, std::uint64_t frontier,
        std::uint64_t sequence, std::uint64_t epoch) {
        if (!output_.is_open()) return;
        const std::lock_guard lock(mutex_);
        if (const auto found = issued_.find(sequence); found != issued_.end()) {
            write("input", key, kind, found->second.input);
            write("issue", key, kind, found->second.issue);
            if (found->second.native_entry) write("native_entry", key, kind, *found->second.native_entry);
            issued_.erase(found);
        }
        auto time = input_time(tick); time.ui_epoch = epoch;
        write("submit", key, kind, time, frontier);
    }
    void stage(std::string_view event, sim::SeatCommandKey key, std::string_view kind, std::uint64_t tick) {
        if (!output_.is_open()) return;
        const std::lock_guard lock(mutex_); write(event, key, kind, input_time(tick));
    }
    void executed(sim::SeatCommandKey key, std::string_view kind, std::uint64_t tick) {
        if (!output_.is_open()) return;
        const std::lock_guard lock(mutex_); write("execute", key, kind, input_time(tick));
    }
private:
    void write(std::string_view event, sim::SeatCommandKey key, std::string_view kind, InputTime time, std::uint64_t frontier = 0) {
        if (!output_.is_open()) return;
        output_ << event << ',' << key.seat.value << ',' << key.sequence << ',' << kind << ',' << time.tick << ','
            << time.frame << ',' << time.epoch << ',' << time.steady << ',' << time.ui_epoch << ',' << key.tick << ',' << frontier << '\n';
        output_.flush();
        if (!output_) failed_ = true;
    }
    std::atomic<bool> failed_{false};
    std::mutex mutex_;
    std::ofstream output_;
    std::optional<InputTime> marker_;
    struct Issued { InputTime input, issue; std::optional<InputTime> native_entry; };
    std::optional<InputTime> native_entry_;
    std::map<std::uint64_t, Issued> issued_;
};
core::Diagnostic diagnostic(std::string code, std::string message);
template<class T> core::Result<T> fail(std::string message) {
    return core::Result<T>::failure(diagnostic("EAWR-NET-0600", std::move(message)));
}
template<class T> core::Result<T> lobby_fail(net::LobbyReason reason, std::string message) {
    return core::Result<T>::failure(net::lobby_diagnostic(reason, std::move(message)));
}
core::Result<skirmish::FixtureOptions> fixture_options(const net::SetupOffer& offer, std::span<const std::string> factions);
// Chat wiring (the match chat window): the peer-by-peer alliance of the agreed offer and the session's player relation, a pure
// function so a test can drive it with permuted, unknown, shared and neutral players.
[[nodiscard]] net::ChatAllianceTable skirmish_chat_alliance(const net::SetupOffer& offer, std::span<const tactical::SnapshotPlayer> players);
[[nodiscard]] net::ChatAllianceTable skirmish_chat_alliance(const net::SetupOffer& offer, const std::shared_ptr<const tactical::TacticalSnapshot>& snapshot);
// Owns ordered frames read by the setup screen. After handover it is exclusively
// polled by the simulation thread, including during loading, stalls and results.
class BufferedTransport final : public net::MessageTransport {
public:
    std::shared_ptr<MatchTransport> tcp; // the running host's door holds it weakly
    std::deque<net::Received> pending;
    std::size_t pending_bytes{};
    std::uint64_t sent{}, received{}, batches_sent{}, batches_received{};
    bool count_progress{};
    std::shared_ptr<net::LanReconnectCredentials> credentials;
    std::function<bool(const net::Received&)> credential_filter;
    // A refusal of this setup, set only by the host's own delivery and only before the match runs.
    std::optional<core::Diagnostic> credential_error;
    bool match_running{};
    std::shared_ptr<LanDiagnostics> diagnostics;
    void observe_links() {
        if (diagnostics && tcp) diagnostics->links(*tcp, [this](net::PeerIndex peer) {
            const auto pair = tcp->mesh() ? tcp->pair(peer) : net::GnsPairDiagnostic{};
            if (pair.code) return "EAWR-NET-" + std::to_string(pair.code);
            return tcp->diagnostic() ? tcp->diagnostic()->code : std::string("none");
        });
    }
    void observe_departure(std::string_view event, net::PeerIndex peer, std::span<const std::uint8_t> bytes) {
        if (!diagnostics || bytes.size() < 6 || bytes.front() != net::departure_proposal_kind) return;
        const auto reason = bytes[5] == 1 ? "disconnect" : bytes[5] == 2 ? "timeout" : bytes[5] == 3 ? "pair-loss" : "invalid";
        diagnostics->emit(event, reason, peer);
    }
    core::Result<void> send(net::PeerIndex peer, std::span<const std::uint8_t> bytes) override {
        auto result = tcp->send(peer, bytes);
        observe_links();
        if (result) observe_departure("departure-sent", peer, bytes);
        if (result && count_progress) { ++sent; if (!bytes.empty() && bytes.front() == net::sealed_batch_kind) ++batches_sent; }
        return result;
    }
    // Past the counters and diagnostics, which belong to the owner's thread.
    core::Result<void> send_busy(net::PeerIndex peer, std::span<const std::uint8_t> bytes) override { return tcp->send_busy(peer, bytes); }
    std::optional<net::Received> poll() override {
        return poll_impl(true);
    }
    std::optional<net::Received> poll_socket() { return poll_impl(false); }
    // Credentials are delivered and acknowledged before the first tick. From here on every credential message is a stray one
    // and is dropped, and a refusal left over from the lobby does not reach the match.
    void start_match() { match_running = true; credential_error.reset(); }
    // Takes one credential message out of the stream. False: the host's delivery cannot be used, so this setup is refused.
    // Only the host (peer 0) delivers and only a guest acknowledges, to the host. Any other message is dropped, and so is an
    // unusable acknowledgement: that seat then stays unacknowledged, and nobody else's match depends on what it sent.
    bool take_credentials(net::Received& received) {
        const bool host = self() == 0;
        const bool delivery = received.frame.front() == net::lan_credentials_kind;
        if (match_running || delivery == host || (received.from == 0) == host || (credential_filter && !credential_filter(received))) {
            net::erase_reconnect_secret(received.frame);
            return true;
        }
        if (!credentials) {
            net::erase_reconnect_secret(received.frame);
            if (delivery) credential_error = diagnostic("EAWR-NET-1025", "Reconnect credential provider is unavailable.");
            return !delivery;
        }
        const auto consumed = credentials->receive(received, *this);
        if (!consumed && delivery) credential_error = consumed.error();
        return consumed || !delivery;
    }
    std::optional<net::Received> poll_impl(bool queued) {
        for (unsigned attempt = 0; attempt < 256; ++attempt) {
            std::optional<net::Received> next;
            if (!queued || pending.empty()) next = tcp->poll();
            else { next = std::move(pending.front()); pending.pop_front(); pending_bytes -= std::min(pending_bytes, next->frame.size()); }
            observe_links();
            if (next) observe_departure("departure-received", next->from, next->frame);
            if (next && !next->frame.empty() && (next->frame[0] == net::lan_credentials_kind || next->frame[0] == net::lan_credentials_ack_kind)) {
                if (!take_credentials(*next)) return {};
                continue;
            }
            if (queued && next && count_progress) { ++received; if (!next->frame.empty() && next->frame.front() == net::sealed_batch_kind) ++batches_received; }
            return next;
        }
        return {}; // A long run of credential messages ends this poll, not the match. The next poll goes on behind it.
    }
    net::LinkState link(net::PeerIndex peer) const override {
        const auto state = tcp->link(peer);
        // Let the protocol consume already-received notices before observing
        // the subsequent close on that same ordered stream.
        if (state == net::LinkState::closed
            && std::any_of(pending.begin(), pending.end(), [peer](const auto& frame) { return frame.from == peer; }))
            return net::LinkState::open;
        return state;
    }
    net::PeerIndex self() const override { return tcp->self(); }
    std::uint32_t peer_count() const override { return tcp->peer_count(); }
    std::optional<net::LinkStats> link_stats(net::PeerIndex peer) const override { return tcp->link_stats(peer); }
    net::SendRateReport set_send_rate_limits(net::PeerIndex peer, std::uint32_t min_bps, std::uint32_t max_bps) override {
        return tcp ? tcp->set_send_rate_limits(peer, min_bps, max_bps) : net::SendRateReport{};
    }
    std::size_t queued_received(net::PeerIndex peer) const override {
        return tcp->queued_received(peer) + static_cast<std::size_t>(std::count_if(pending.begin(), pending.end(),
            [peer](const auto& frame) { return frame.from == peer; }));
    }
    std::uint64_t edge_identity(net::PeerIndex peer) const override { return tcp ? tcp->edge_identity(peer) : 0; }
    void fail_repair(net::PeerIndex peer, unsigned code) override { if (tcp) tcp->fail_repair(peer, code); }
};

// Sole transport owner between the setup UI and the live driver. Application
// frames stay in their original order for the next owner; no protocol is run here.
class LoadTransportPump final {
public:
    explicit LoadTransportPump(BufferedTransport& transport) : transport_(transport) {
        if (transport_.tcp) transport_.tcp->stop_checkpoint();
        worker_ = core::jthread([this](core::stop_token stop) {
        // Split 64 MiB across all possible remote seats. At one mesh report per
        // second, 30 minutes costs about 118 KiB of payload per seat, leaving
        // room for bursts, setup traffic and per-frame allocation overhead.
        constexpr std::size_t peer_limit = 64U * 1024U * 1024U / (net::max_match_seats - 1);
        std::map<net::PeerIndex, std::size_t> used;
        const auto reject = [&](net::PeerIndex peer) {
            transport_.fail_repair(peer, 205); // EAWR-NET-0205, receive queue capacity exceeded
            // BufferedTransport masks a close while this sender has pending frames.
            std::erase_if(transport_.pending, [&](const net::Received& queued) {
                if (queued.from != peer) return false;
                transport_.pending_bytes -= queued.frame.size();
                return true;
            });
        };
        // Early setup frames can arrive without a pending_bytes charge.
        transport_.pending_bytes = 0;
        for (const auto& queued : transport_.pending) {
            transport_.pending_bytes += queued.frame.size();
            used[queued.from] += sizeof(net::Received) + queued.frame.capacity();
        }
        for (const auto& [peer, bytes] : used)
            if (bytes > peer_limit) reject(peer);
        while (!stop.stop_requested()) {
            auto frame = transport_.tcp->poll();
            if (frame) {
                auto& bytes = used[frame->from];
                if (bytes > peer_limit) continue; // Already rejected, including any late queued frames.
                bytes += sizeof(net::Received) + frame->frame.capacity();
                if (bytes > peer_limit) {
                    reject(frame->from);
                    continue;
                }
                transport_.pending_bytes += frame->frame.size();
                transport_.pending.push_back(std::move(*frame));
                continue;
            }
            // A closed edge belongs to the next protocol owner: galactic
            // sessions can continue after a departure. Keep the other edges
            // serviced, and retain ordered notices for that owner.
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        });
    }
    ~LoadTransportPump() { stop(); }
    void stop() { if (worker_.joinable()) { worker_.request_stop(); worker_.join(); } }
    const std::optional<core::Diagnostic>& failure() const { return failure_; }
private:
    BufferedTransport& transport_;
    std::optional<core::Diagnostic> failure_;
    core::jthread worker_;
};
// Runs one blocking local derivation (a campaign session build) with the stream serviced, so the peers' keepalives
// and acks keep flowing for as long as the build takes. The caller's thread must not touch the transport meanwhile;
// the pump is joined before this returns. Frames that arrive stay queued, in order, for the lobby and setup owner.
// A build failure wins over a pump failure; the pump's failure otherwise replaces a good result.
template<class T, class Load> core::Result<T> while_pumping(BufferedTransport& transport, Load&& load) {
    if (!transport.tcp) return load();
    LoadTransportPump pump(transport);
    auto result = load();
    pump.stop();
    if (result && pump.failure()) return core::Result<T>::failure(*pump.failure());
    return result;
}
// This stable owner keeps the monitor's transport reference valid when a stopped
// match hands its remaining I/O to a drain thread. No live-world callbacks escape.
struct TerminalIo {
    BufferedTransport transport;
    std::shared_ptr<void> room_lifetime;
    net::MessageTransport* application_stream{};
    std::unique_ptr<net::DesyncMonitor> monitor;
    std::optional<std::chrono::steady_clock::time_point> deadline;
    bool closing{};
    core::Result<void> pump() {
        if (!transport.tcp) return core::Result<void>::success();
        const auto now = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < 256; ++i) {
            auto frame = application_stream ? application_stream->poll() : transport.poll();
            if (!frame) break;
            if (monitor && !frame->frame.empty() &&
                (frame->frame.front() == net::desync_combined_kind || frame->frame.front() == net::desync_rows_kind
                    || frame->frame.front() == net::desync_evidence_kind)) {
                auto received = monitor->receive(*frame);
                if (!received) return received;
            }
        }
        // The final summary can trigger a row exchange. Queue close only after
        // that exchange finishes, so every response precedes the close frame.
        const bool expired = deadline && now >= *deadline;
        if (!closing && (!monitor || (monitor->waiting_for_peers().empty() && !monitor->waiting_for_evidence()) || expired)) {
            transport.tcp->close(); closing = true;
        }
        // close() only queues the ordered marker. Flush it even on the final
        // deadline pump before releasing the stream.
        if (expired) (void)transport.tcp->poll();
        if (transport.tcp->closed() || expired) {
            transport.tcp.reset(); transport.pending.clear();
        }
        return core::Result<void>::success();
    }
};
class DrainWorkers {
public:
    ~DrainWorkers() { shutdown(); }
    void start(std::unique_ptr<net::PortMapping> mapping) {
        const std::lock_guard lock(mutex_);
        // A match can release its mapping after the explicit shutdown drain.
        // Keep late work owned here too; final registry destruction joins it
        // before extension unload, while this caller returns without router waits.
        std::erase_if(workers_, [](const Worker& worker) { return worker.finished->load(); });
        auto finished = std::make_shared<std::atomic_bool>(false);
        workers_.push_back({finished, core::jthread([mapping = std::move(mapping), finished]() mutable {
            // Mapping destruction requests stop and waits for bounded router cleanup.
            // Keep that wait off the UI thread, just like the terminal stream drain.
            mapping.reset();
            finished->store(true);
        })});
    }
    void start(std::function<void()> work) {
        const std::lock_guard lock(mutex_);
        std::erase_if(workers_, [](const Worker& worker) { return worker.finished->load(); });
        auto finished = std::make_shared<std::atomic_bool>(false);
        workers_.push_back({finished, core::jthread([work = std::move(work), finished] { work(); finished->store(true); })});
    }
    void start(std::unique_ptr<TerminalIo> io) {
        const std::lock_guard lock(mutex_);
        if (shutting_down_) return;
        // Only completed threads are joined during normal UI cleanup. Their I/O
        // has finished; the join synchronizes the worker's final return.
        std::erase_if(workers_, [](const Worker& worker) { return worker.finished->load(); });
        auto finished = std::make_shared<std::atomic_bool>(false);
        workers_.push_back({finished, core::jthread([io = std::move(io), finished] {
            while (io->transport.tcp) {
                if (!io->pump()) break;
                if (io->transport.tcp) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            finished->store(true);
        })});
    }
    void shutdown() {
        std::vector<Worker> draining;
        {
            const std::lock_guard lock(mutex_);
            shutting_down_ = true;
            draining.swap(workers_);
        }
        // jthread joins outside the registry lock. This runs only after live
        // drivers stop, before the extension unloads, never on a HUD exit path.
    }
private:
    struct Worker {
        std::shared_ptr<std::atomic_bool> finished;
        core::jthread thread;
    };
    std::mutex mutex_;
    bool shutting_down_{};
    std::vector<Worker> workers_;
};
DrainWorkers& drain_workers();
void finish_io(std::unique_ptr<TerminalIo> io);
// Gate advancement without bypassing the core receive path while presentation holds.
// Both online modes hand this exact session to their live driver. Configure it before setup;
// campaign recovery frontiers carry the agreed delay and refuse a pending timing transition.
inline void configure_input_timing(net::SessionOptions& options, const bool online, const net::LobbyGameMode mode) {
    if (!online) return;
    options.non_lan = true;
    options.adaptive_timing = net::AdaptiveTiming{.host = 0, .broadband = true, .rtt_ms = {}, .hold_on_expiry = true, .max_deferrals = 4};
    options.adaptive_timing->responsive = mode == net::LobbyGameMode::galactic;
}

class GatedMonitor final : public net::SessionMonitor {
public:
    net::DesyncMonitor* monitor{};
    bool advance_allowed{};
    core::Result<void> bind(net::DesyncMonitor& value) {
        monitor = &value;
        if (!pending_peer_) return core::Result<void>::success();
        const auto peer = *pending_peer_; pending_peer_.reset();
        return monitor->on_link_repair(peer, std::exchange(pending_ownership_, {}));
    }
    void reset() { monitor = nullptr; pending_peer_.reset(); pending_ownership_ = {}; }
    core::Result<void> on_link_repair(net::PeerIndex peer, std::function<bool(net::PeerIndex)> ownership = {}) override {
        if (monitor) return monitor->on_link_repair(peer, std::move(ownership));
        // The host creates setup before loading binds the concrete monitor.
        // Preserve the creation self-call, including send ownership, until bind.
        if (pending_peer_ && *pending_peer_ != peer)
            return core::Result<void>::failure(diagnostic("EAWR-NET-1790", "Unbound monitor received a peer repair."));
        pending_peer_ = peer; pending_ownership_ = std::move(ownership);
        return core::Result<void>::success();
    }
    bool needs_encoding(std::uint64_t tick, bool end = false) const override { return monitor->needs_encoding(tick, end); }
    core::Result<void> record(std::uint64_t tick, std::string_view hash, std::span<const std::uint8_t> state,
        std::span<const std::uint8_t> input, bool end = false) override { return monitor->record(tick, hash, state, input, end); }
    core::Result<void> record_owned(std::uint64_t tick, std::string_view hash, std::vector<std::uint8_t> state,
        std::span<const std::uint8_t> input, bool end = false) override {
        return monitor->record_owned(tick, hash, std::move(state), input, end);
    }
    core::Result<void> receive(const net::Received& frame) override { return monitor->receive(frame); }
    // An adaptive session reports every agreed delay change. Before the concrete monitor is bound the change is not
    // kept here: the session re-reports its current delay on every later advance, so the monitor learns it then.
    core::Result<void> on_input_delay(std::uint64_t delay, std::uint64_t retained) override {
        return monitor ? monitor->on_input_delay(delay, retained) : core::Result<void>::success();
    }
    core::Result<void> on_activated_input_delay(std::uint64_t delay, std::uint64_t retained) override {
        return monitor ? monitor->on_activated_input_delay(delay, retained) : core::Result<void>::success();
    }
    core::Result<void> on_departure(net::PeerIndex peer, std::uint64_t tick) override { return monitor->on_departure(peer, tick); }
    core::Result<void> on_vacant_peer(net::PeerIndex peer, std::uint64_t since) override { return monitor->on_vacant_peer(peer, since); }
    bool ready_for_resync() const override { return monitor->ready_for_resync(); }
    std::optional<std::uint64_t> deferred_resync_frontier() const override { return monitor->deferred_resync_frontier(); }
    core::Result<void> on_resync(std::uint64_t tick, std::string_view hash) override { return monitor->on_resync(tick, hash); }
    core::Result<void> on_reconnect(std::uint64_t tick, std::string_view hash, std::span<const net::PeerIndex> inactive) override {
        return monitor->on_reconnect(tick, hash, inactive);
    }
    bool may_step() const override { return advance_allowed && monitor->may_step(); }
    bool may_advance() const override { return advance_allowed; }
    bool frozen() const noexcept override { return monitor->frozen(); }
    std::vector<net::PeerIndex> waiting_for_peers() const override { return monitor->waiting_for_peers(); }
    std::vector<net::PeerIndex> false_match_ends() const override { return monitor->false_match_ends(); }
    core::Result<void> settle_match_ends(std::span<const net::PeerIndex> lost = {}) override { return monitor->settle_match_ends(lost); }
    bool unproven_match_end(net::PeerIndex peer) const override { return monitor->unproven_match_end(peer); }
    std::uint64_t peers_ahead() const override { return monitor->peers_ahead(); }
private:
    std::optional<net::PeerIndex> pending_peer_;
    std::function<bool(net::PeerIndex)> pending_ownership_;
};
class LiveAdapter final : public net::SessionAdapter {
public:
    explicit LiveAdapter(tactical::TacticalSetup setup, std::vector<net::SetupSeat> seats, std::shared_ptr<LanTrace> trace)
        : agreed_(std::move(setup)), trace_(std::move(trace)) {
        debug_permitted_ = agreed_.debug_permitted;
        for (const auto& seat : seats) bindings_.push_back({seat.seat, seat.player, true, false});
    }
    bool debug_permitted_{}; // DC-4 #8372: the agreed setup's debug permission; a debug input is refused without it
    // The console commands the last step refused and dropped (the same on every peer), with the seat that typed each.
    std::vector<std::pair<sim::SeatId, std::string>> console_refused;
    // #12483: how many orders of each seat were dropped because the seat was over its own share. A report, not state.
    std::map<sim::SeatId, std::uint64_t> orders_dropped;
    std::set<sim::SeatId> drops_logged; // the seats whose first drop is in the normal log
    platform::LiveStepContext* context{};
    std::shared_ptr<platform::LiveStepContext> staging;
    std::function<core::Result<void>(LiveAdapter&)> activate_if_current;
    std::function<core::Result<void>()> service_io;
    bool advanced{};
    bool record_journal{true};
    std::function<void(net::MatchOptions, std::uint64_t)> options_applied;
    void bind_live_context(platform::LiveStepContext& live, const std::shared_ptr<LanTrace>& trace) {
        context = &live; trace_ = trace;
    }
    std::uint64_t completed_tick() const override { return clock.completed; }
    std::uint64_t session_epoch(std::uint64_t world_epoch) const {
        // A drained input keeps its producer's completed frame as the anchor: a later drain steps back by the world frames since.
        const auto world = context->completed_tick();
        if (clock.paused || world_epoch >= world) return clock.completed + (world_epoch > world && !clock.paused ? world_epoch - world : 0);
        const auto behind = world - world_epoch;
        return clock.completed > behind ? clock.completed - behind : 0;
    }
    std::uint64_t world_boundary(std::uint64_t session_boundary) const {
        if (session_boundary == 0) return 0;
        if (session_boundary <= world_boundaries_.size()) return world_boundaries_[static_cast<std::size_t>(session_boundary - 1)];
        return context->completed_tick() + (clock.paused || session_boundary <= clock.completed ? 0 : session_boundary - clock.completed);
    }
    net::MatchPauseClock clock;
    net::MatchPauseReplay recording;
    // #5355: the seat whose agreed options input last changed the shared speed, and the session tick it applied at.
    std::optional<sim::SeatId> options_actor;
    std::uint64_t options_changed_at{};
    std::optional<sim::SeatId> clock_refused;
    // The last installed tick answered a pause request of this seat: it carried one of its pause inputs, or the hold flipped.
    bool pause_answered(sim::SeatId own) const {
        return clock.paused != pause_before_ || std::any_of(tick_inputs_.begin(), tick_inputs_.end(), [&](const auto& input) {
            return input.key.seat == own && net::is_match_pause(input.bytes);
        });
    }
    std::uint64_t next_control_ms{};
    bool control_due(std::uint64_t now) const { return !clock.paused || now >= next_control_ms; }
    void completed_at(std::uint64_t now) { if (clock.paused) next_control_ms = now + 33; }
    std::string combined_hash(std::string_view world) const {
        auto bytes = control_state();
        bytes.insert(bytes.end(), world.begin(), world.end());
        return core::sha256_hex(bytes);
    }
    std::string state_hash() const override { return combined_hash(context->state_hash()); }
    Bytes canonical_state() const override {
        auto bytes = context->canonical_state();
        const auto control = control_state();
        bytes.reserve(bytes.size() + control.size()); // exact: the desync check keeps this buffer
        bytes.insert(bytes.end(), control.begin(), control.end());
        return bytes;
    }
    const tactical::SeatBinding* binding(sim::SeatId seat) const {
        const auto found = std::find_if(bindings_.begin(), bindings_.end(), [&](const auto& bound) { return bound.seat == seat; });
        return found == bindings_.end() ? nullptr : &*found;
    }
    core::Result<void> validate(const net::SeatInput& input) const override {
        const auto* bound = binding(input.key.seat);
        if (!bound || !bound->active || bound->observer || departed_.contains(bound->seat)) return fail<void>("Inactive human seat.");
        if (net::is_match_pause(input.bytes)) {
            const auto pause = net::decode_match_pause(input.bytes);
            return pause ? core::Result<void>::success() : core::Result<void>::failure(pause.error());
        }
        if (context->departures) for (const auto& control : context->departures())
            if (control.player == bound->player) return fail<void>("This human seat has departed.");
        if (net::is_match_options(input.bytes)) {
            auto decoded = net::decode_match_options(input.bytes);
            return decoded ? core::Result<void>::success() : core::Result<void>::failure(decoded.error());
        }
        auto decoded = net::decode_tactical_input(input, *bound, debug_permitted_);
        return decoded ? core::Result<void>::success() : core::Result<void>::failure(decoded.error());
    }
    core::Result<void> install(std::span<const net::SeatInput> canonical) override {
        if (staging && activate_if_current) {
            auto activated = activate_if_current(*this); if (!activated) return activated;
        }
        pause_before_ = clock.paused;
        trace_commands_.clear(); clock_refused.reset();
        tick_inputs_.clear();
        clock.limiter.expire(clock.completed);
        for (const auto& input : canonical) {
            if (input.key.tick != clock.completed) return fail<void>("Input is not stamped for this session tick.");
            const auto* bound = binding(input.key.seat);
            if (!bound || !bound->active || bound->observer) return fail<void>("Inactive human seat.");
            if (departed_.contains(bound->seat)) continue;
            // Decide before applying even clock controls, so replay sees exactly
            // what drove the match. Playback already has the admitted stream.
            if (record_journal && !journal_budgets_[bound->seat].admit(input, net::match_pause_replay_limit,
                    bindings_.size(), [&] { return is_departure(input); })) {
                ++orders_dropped[bound->seat];
                continue;
            }
            tick_inputs_.push_back(input);
            if (net::is_match_pause(input.bytes)) {
                auto pause = net::decode_match_pause(input.bytes);
                if (!pause) return core::Result<void>::failure(pause.error());
                const auto changed = clock.apply(pause.value(), input.key);
                if (changed == net::MatchPauseClock::Change::throttled) clock_refused = input.key.seat;
                continue;
            }
            if (net::is_match_options(input.bytes)) {
                auto decoded = net::decode_match_options(input.bytes);
                if (!decoded) return core::Result<void>::failure(decoded.error());
                pending_options_ = decoded.value(); pending_options_seat_ = input.key.seat;
                continue;
            }
            auto decoded = net::decode_tactical_input(input, *bound, debug_permitted_);
            if (!decoded) return core::Result<void>::failure(decoded.error());
            // The network retires the voter immediately. Its world departure waits
            // with other world inputs until an actual tactical frame is admitted.
            const bool quits = std::holds_alternative<tactical::QuitPayload>(decoded.value().payload);
            if (quits) departed_.insert(bound->seat);
            // #12483: each seat has its own share of the battle's orders and its own byte budget for the orders that wait here
            // while the match is paused. Past either one only that seat's order is dropped, on every peer alike; the match goes
            // on. A quit always counts.
            auto& queued = pending_bytes_[input.key.seat];
            if (!quits && (input.key.sequence >= sim::seat_order_share(tactical::max_commands, bindings_.size())
                    || queued + input.bytes.size() > net::max_batch_bytes)) {
                ++orders_dropped[input.key.seat];
                continue;
            }
            queued += input.bytes.size(); pending_.push_back(input);
        }
        // Once no humans remain the obsolete human hold cannot block AI fallback.
        if (clock.paused && std::none_of(bindings_.begin(), bindings_.end(), [&](const auto& seat) {
            return seat.active && !seat.observer && !departed_.contains(seat.seat);
        })) clock.paused = false;
        return core::Result<void>::success();
    }
    core::Result<Bytes> canonical_input() const override {
        Bytes bytes(net::match_pause_domain.begin(), net::match_pause_domain.end());
        const auto put = [&](std::uint64_t value, unsigned count) {
            for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8U)));
        };
        put(tick_inputs_.size(), 4);
        for (const auto& input : tick_inputs_) {
            put(input.key.tick, 8); put(input.key.seat.value, 4); put(input.key.sequence, 8); put(input.bytes.size(), 4);
            bytes.insert(bytes.end(), input.bytes.begin(), input.bytes.end());
        }
        if (advanced && context->canonical_input) {
            auto world = context->canonical_input(); if (!world) return world;
            bytes.insert(bytes.end(), world.value().begin(), world.value().end());
        }
        return core::Result<Bytes>::success(std::move(bytes));
    }
    core::Result<net::CompletedTick> step() override {
        if (staging && activate_if_current) { auto activated = activate_if_current(*this); if (!activated) return core::Result<net::CompletedTick>::failure(activated.error()); }
        if (staging && service_io) { auto serviced = service_io(); if (!serviced) return core::Result<net::CompletedTick>::failure(serviced.error()); }
        if (!context->advance_allowed) return fail<net::CompletedTick>("Loading barrier attempted to advance.");
        advanced = false;
        console_refused.clear();
        if (pause_before_ != clock.paused && context->rebase_pacing) context->rebase_pacing();
        if (!clock.paused) {
            std::vector<std::pair<tactical::PlayerCommand, sim::SeatId>> commands;
            for (const auto& input : pending_) {
                const auto* bound = binding(input.key.seat);
                auto decoded = net::decode_tactical_input(input, *bound, debug_permitted_);
                if (!decoded) return core::Result<net::CompletedTick>::failure(decoded.error());
                if (std::holds_alternative<tactical::QuitPayload>(decoded.value().payload)
                    && std::any_of(bindings_.begin(), bindings_.end(), [&](const auto& seat) {
                        return seat.player == bound->player && seat.active && !seat.observer && !departed_.contains(seat.seat);
                    })) continue;
                auto admitted = tactical::admit_human_command(*bound, decoded.value());
                if (!admitted) return core::Result<net::CompletedTick>::failure(admitted.error());
                auto command = std::move(admitted).value().command;
                command.key.tick = context->completed_tick();
                command.key.sequence = sequences_[bound->player]++;
                if (trace_) trace_commands_.emplace_back(input.key, command_kind(command.payload));
                commands.emplace_back(std::move(command), input.key.seat);
            }
            std::sort(commands.begin(), commands.end(), [](const auto& a, const auto& b) { return a.first.key < b.first.key; });
            for (const auto& [command, seat] : commands) {
                // A console command the battle refuses (a side it does not have, one that takes no orders) is dropped and
                // reported to the seat that typed it; every peer decides it from the agreed setup, and the match goes on.
                auto installed = core::Result<void>::success();
                if (command.debug)
                    if (auto shaped = tactical::encode_command_body(command, agreed_); !shaped)
                        installed = core::Result<void>::failure(shaped.error());
                if (installed) installed = context->install(std::span<const tactical::PlayerCommand>(&command, 1));
                if (installed) continue;
                if (installed.error().code == tactical::diagnostic_codes::resource_limit) { ++orders_dropped[seat]; continue; } // #12483
                if (!command.debug) return core::Result<net::CompletedTick>::failure(installed.error());
                console_refused.emplace_back(seat, installed.error().message);
            }
            pending_.clear(); pending_bytes_.clear();
            auto result = context->step();
            if (!result) return core::Result<net::CompletedTick>::failure(result.error());
            advanced = !staging;
        }
        if (pending_options_) {
            if (context->set_target_rate) context->set_target_rate(presentation::ui::speed_step_rates[pending_options_->tactical_speed]);
            // #5355 (d): a restored peer replays every options input while staging; its view must end on the agreed
            // speed too (the pace already does: the staged session takes the rate), so the view is updated here as well.
            if (options_applied) options_applied(*pending_options_, clock.completed);
            // #5355: who changed the shared speed, for every peer's notice. Presentation only: not in control_state or a hash.
            if (!staging && *pending_options_ != applied_options_) { options_actor = pending_options_seat_; options_changed_at = clock.completed; }
            applied_options_ = *pending_options_;
            pending_options_.reset();
        }
        for (const auto& [key, kind] : trace_commands_) trace_->executed(key, kind, context->completed_tick());
        ++clock.completed;
        world_boundaries_.push_back(context->completed_tick());
        const auto hash = combined_hash(context->world_hash ? context->world_hash() : context->state_hash());
        if (record_journal && recording_bytes_ <= net::match_pause_replay_limit) {
            std::size_t size = 76;
            for (const auto& input : tick_inputs_) size += 16 + input.bytes.size();
            recording_bytes_ += size;
            if (recording_bytes_ <= net::match_pause_replay_limit) recording.rows.push_back({context->completed_tick(), tick_inputs_, hash});
            else recording.rows.clear();
        }
        return core::Result<net::CompletedTick>::success({clock.completed, hash, static_cast<bool>(context->world_hash)});
    }
    core::Result<Bytes> record_controls() const {
        if (recording_bytes_ > net::match_pause_replay_limit) return fail<Bytes>("Session recording exceeded its 64 MiB budget.");
        return net::write_match_pause_replay(recording);
    }
    bool is_departure(const net::SeatInput& input) const override {
        const auto* bound = binding(input.key.seat);
        if (!bound) return false;
        auto decoded = net::decode_tactical_input(input, *bound, debug_permitted_);
        return decoded && std::holds_alternative<tactical::QuitPayload>(decoded.value().payload);
    }
private:
    Bytes control_state() const {
        auto bytes = clock.canonical();
        const auto put = [&](std::uint64_t value, unsigned count) {
            for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8U * i)));
        };
        put(sequences_.size(), 4);
        for (const auto& [player, sequence] : sequences_) { put(player, 4); put(sequence, 8); }
        put(departed_.size(), 4); for (const auto seat : departed_) put(seat.value, 4);
        put(pending_.size(), 4);
        for (const auto& input : pending_) {
            put(input.key.tick, 8); put(input.key.seat.value, 4); put(input.key.sequence, 8); put(input.bytes.size(), 4);
            bytes.insert(bytes.end(), input.bytes.begin(), input.bytes.end());
        }
        return bytes;
    }
    tactical::TacticalSetup agreed_;
    std::vector<std::uint64_t> world_boundaries_;
    bool pause_before_{};
    std::vector<net::SeatInput> pending_, tick_inputs_;
    std::map<sim::SeatId, std::size_t> pending_bytes_; // of pending_, by seat
    std::map<sim::SeatId, net::SeatHistoryBudget> journal_budgets_;
    std::size_t recording_bytes_{};
    std::vector<tactical::SeatBinding> bindings_;
    std::set<sim::SeatId> departed_;
    std::map<tactical::PlayerId, std::uint64_t> sequences_;
    std::optional<net::MatchOptions> pending_options_;
    sim::SeatId pending_options_seat_{};
    net::MatchOptions applied_options_{};
    std::shared_ptr<LanTrace> trace_;
    std::vector<std::pair<sim::SeatCommandKey, std::string_view>> trace_commands_;
};
// Playback consumes control-only boundaries without wall waits. The world
// replay remains the sole source of actual player/engine commands; the same
// adapter reconstructs and checks the network clock, queue and limiter state.
class LivePauseReplay final {
public:
    LivePauseReplay(tactical::TacticalSetup setup, std::vector<net::SetupSeat> seats, net::MatchPauseReplay journal)
        : adapter_(std::move(setup), std::move(seats), nullptr), journal_(std::move(journal)) { adapter_.record_journal = false; }
    DriverResult step(platform::LiveStepContext& context, std::span<const tactical::PlayerCommand> recorded) {
        if (!context.advance_allowed) return DriverResult::success(false);
        recorded_.insert(recorded_.end(), recorded.begin(), recorded.end());
        const auto before = context.completed_tick();
        auto playback = context;
        playback.install = [](std::span<const tactical::PlayerCommand>) { return core::Result<void>::success(); };
        playback.step = [&] {
            auto installed = context.install(recorded_); if (!installed) return installed;
            recorded_.clear(); return context.step();
        };
        adapter_.context = &playback;
        struct Unbind { LiveAdapter& adapter; ~Unbind() { adapter.context = nullptr; } } unbind{adapter_};
        while (cursor_ < journal_.rows.size()) {
            const auto& row = journal_.rows[cursor_];
            // One actual world step per live call; trailing paused boundaries
            // are still checked before a caller may stop at the last world tick.
            if (context.completed_tick() != before && row.world_tick > context.completed_tick()) break;
            for (const auto& input : row.inputs) { auto valid = adapter_.validate(input); if (!valid) return DriverResult::failure(valid.error()); }
            auto installed = adapter_.install(row.inputs); if (!installed) return DriverResult::failure(installed.error());
            auto stepped = adapter_.step(); if (!stepped) return DriverResult::failure(stepped.error());
            if (context.completed_tick() != row.world_tick || stepped.value().state_sha256 != row.state_sha256)
                return fail<bool>("Multiplayer replay session/world boundary or digest differs from its journal.");
            ++cursor_;
        }
        return DriverResult::success(context.completed_tick() != before);
    }
    [[nodiscard]] bool complete() const { return cursor_ == journal_.rows.size(); }
private:
    LiveAdapter adapter_;
    net::MatchPauseReplay journal_;
    std::size_t cursor_{};
    std::vector<tactical::PlayerCommand> recorded_;
};

class TcpLanMatch final : public LanMatch, public std::enable_shared_from_this<TcpLanMatch> {
public:
    void set_diagnostic_logger(std::function<void(std::string_view)> logger) override;
    void set_recovery_policy(net::SetupRecoveryPolicy policy, LanCredentialProvider credentials = {}) override;
    bool rejoin() override;
    bool request_speed(std::uint32_t step) override;
    bool request_pause(bool paused) override;
    core::Result<Bytes> record_pause_replay() const override { return adapter_ ? adapter_->record_controls() : fail<Bytes>("No session recording."); }
    explicit TcpLanMatch(std::filesystem::path root, std::uint64_t delay, bool smoke_progress, std::filesystem::path trace);
    bool lobby_enabled() const override;
    void configure_lobby(std::string name, std::uint32_t colour, std::vector<skirmish::SetupMap> maps, LanLobbyBuilder builder) override;
    void configure_map_resolver(std::shared_ptr<skirmish::SetupMapResolver> resolver) override { map_resolver_ = std::move(resolver); }
    void configure_skirmish_content(std::function<core::Result<core::PreparedContentIdentity>()>) override;
    bool lobby_select(net::LobbySelection selection) override;
    void set_lobby_autofire(bool autofire) override;
    bool lobby_assign(net::PeerIndex peer, net::LobbySelection selection) override;
    bool lobby_game(const skirmish::FixtureOptions& options) override;
    bool lobby_ready(bool ready) override;
    bool lobby_chat(std::string text) override;
    bool lobby_kick(net::PeerIndex peer) override;
    void lobby_leave() override;
    std::optional<LanLobbyState> lobby_state() const override;
    void accept_mod_review() override;
    void report_mod_prompt(bool open) override;
    bool refresh_host_mod_description(std::vector<std::uint8_t> description) override;
    void expect_host_mod_refresh(bool expected) override;
    void set_host_mod_refresh_status(std::string status) override;
    void configure_galactic(std::shared_ptr<GalacticLobbyBackend> backend) override;
    bool set_galactic_game(net::GalacticLobbyOptions options) override;
    bool lobby_galactic_game(const net::GalacticLobbyOptions& options) override;
    bool lobby_galactic_checkpoint(const net::GalacticLobbyOptions&, const std::vector<net::SetupSeat>&) override;
    bool galactic_room() const override;
    std::optional<GalacticLobbyStart> galactic_start() const override;
    void cancel_galactic_start() override;
    std::shared_ptr<GalacticLaunch> take_galactic_launch() override;
    void set_joining_after_start(bool on) override { joining_after_start_ = on; }
    bool joining_after_start() const override { return offers_joining_after_start() && joining_after_start_; }
    bool offers_joining_after_start() const override { return online_options_ || capacity_staging_; }
    void set_running_presence(const presentation::ui::LobbyPresence& presence) override { running_presence_ = presence; }
private:
    bool lobby_mutable() const;
    bool identity_pending(const net::LobbySelection& choice) const;
    void flush_lobby_closes();
    bool lobby_feedback(core::Result<void> result);
    core::Result<void> validate_lobby(const net::LobbySnapshot& state, bool starting) const;
    void clear_mesh_repair_material();
    bool current_mesh_credentials(const net::Received& frame);
    core::Result<void> provision_mesh_repair(const net::SetupOffer& offer, std::uint64_t revision);
    net::LobbyHooks lobby_hooks();
    void reset_lobby();
    void start_lobby();
    void pump_lobby(const skirmish::FixtureOptions& selected);
    // Skirmish Ready is sent at once; the local match setup is prepared on a worker and gates Start instead.
    void adopt_lobby_prepare();
    core::Result<void> ensure_lobby_prepare(const net::LobbySnapshot& state);
    net::LobbyGame prepared_game_, preparing_game_;
    std::optional<net::LobbyGame> prepare_failed_game_;
    std::string prepare_failure_;
    // The running prepare belongs to a room this player left (#7527). It still ends before the next one starts (the builder is
    // never run twice at once), but its failure is no news for the next room.
    bool prepare_abandoned_{};
    std::string lobby_name_;
    std::uint32_t lobby_colour_{};
    bool lobby_autofire_{true};                  // AB-45
    net::PeerIndex lobby_self_{};
    mutable std::vector<skirmish::SetupMap> lobby_maps_; // pending entries are decoded on first use (lobby_map)
    std::shared_ptr<skirmish::SetupMapResolver> map_resolver_;
    // The configured map at `path`, decoded if it was pending; null when the list has none.
    [[nodiscard]] const skirmish::SetupMap* lobby_map(const std::string& path) const {
        for (auto& map : lobby_maps_) {
            if (map.path != path) continue;
            if (map_resolver_) map_resolver_->resolve(map);
            return &map;
        }
        return nullptr;
    }
    LanLobbyBuilder lobby_builder_;
    std::future<core::Result<core::PreparedContentIdentity>> admission_content_job_;
    std::optional<core::PreparedContentIdentity> admission_content_;
    std::function<core::Result<core::PreparedContentIdentity>()> admission_content_builder_;
    std::future<core::Result<core::PreparedContentIdentity>> admission_recheck_job_;
    std::uint64_t admission_recheck_revision_{};
    std::vector<std::string> factions_;
    std::vector<std::string> console_refusals_; // guarded by mutex_
    std::shared_ptr<net::LobbySession> lobby_;
    std::shared_ptr<net::LobbyResult> lobby_result_;
    net::MessageTransport* lobby_stream_{};
    std::shared_ptr<std::vector<net::PeerIndex>> mesh_slots_; // online: the room peer of each seat, as the pair-loss hooks read it
    std::optional<tactical::TacticalSetup> prepared_setup_;
    std::future<core::Result<tactical::TacticalSetup>> preparing_;
    std::uint64_t lobby_clock_{};
    std::optional<std::uint64_t> skirmish_load_started_;
    bool skirmish_loaded_{};
    std::chrono::milliseconds link_timeout_{180'000}, setup_timeout_{180'000};
    bool lobby_setup_accepted_{}, lobby_room_committed_{};
    std::uint64_t identity_retry_at_ms_{};
    std::set<net::PeerIndex> removed_peers_, closing_peers_;
    std::map<net::PeerIndex, std::uint64_t> known_edges_;
    std::map<net::PeerIndex, std::uint64_t> mod_review_edges_;
    // Host: guests whose mod prompt is open, by room edge (a new link starts without one). Guest: what this review last reported.
    std::map<net::PeerIndex, std::uint64_t> mod_prompt_edges_;
    bool mod_prompt_reported_{};
    // Host: the last mod-check report each guest was sent (its room edge and the frame): a changed report or a new link sends again.
    std::map<net::PeerIndex, std::pair<std::uint64_t, std::vector<std::uint8_t>>> mod_review_state_sent_;
    void send_mod_review_state(net::MessageTransport&, const net::LobbySnapshot&);
    std::optional<net::LobbyNotice> lobby_notice_;
    std::optional<LanLobbyState> last_lobby_state_;
    // GCMP-07: the Galactic Conquest mode of the room (the host's first options; the Start seam once the room froze).
    std::shared_ptr<GalacticLobbyBackend> galactic_;
    std::optional<net::GalacticLobbyOptions> galactic_host_game_;
    std::string galactic_pick_; // the campaign the host picked last (a saved game's room lists and admits by it, #8497)
    std::atomic<bool> host_mod_refresh_owed_{false}; // #6468: Start waits while the host's mod list refresh is owed
    mutable std::mutex host_mod_status_mutex_;       // #8914: the progress text of that wait, for the Start banner
    std::string host_mod_refresh_status_;
    std::optional<GalacticLobbyStart> galactic_start_;
    std::optional<std::uint64_t> galactic_flush_started_;
    std::uint64_t galactic_selection_epoch_{};
    // #6130: the staging checkpoint transfer is logged once per selection epoch, when this seat has it all.
    std::uint64_t galactic_transfer_logged_epoch_{};
    std::int64_t transfer_blocked_peer_{-1}; // the guest whose missing mod review last blocked the transfer pump (log once)
    bool transfer_blocked_prompt_{};         // ... and whether that guest had its mod prompt open then (#9009)
    void log_checkpoint_transfer();
    core::Result<void> validate_galactic_lobby(const net::LobbySnapshot& state, bool starting) const;
    void start_galactic_lobby();
    // The host's Start waits on the campaign derivation: the options it will publish with (#6045).
    std::optional<net::GalacticLobbyOptions> galactic_pending_start_;
    void finish_galactic_start(net::GalacticLobbyOptions options);
    void settle_galactic_start();
    [[nodiscard]] std::string galactic_prepare_status() const;
    void pump_galactic_start();
public:

    void set_public_invitation(bool value) override;
    void configure_online(OnlineMatchOptions options);
private:
    std::optional<OnlineMatchOptions> online_options_;
    bool joining_after_start_{};
    presentation::ui::LobbyPresence running_presence_;
    std::shared_ptr<OnlineAdmission> online_admission_, online_retiring_;
    std::optional<net::TcpRejoinAuth> mesh_repair_auth_; // Native room-slot keys, I/O owner only; never published.
    std::optional<std::uint64_t> mesh_material_revision_;
    net::MeshSeats mesh_retired_{};
    // Observed after the room opens only to read the service lease and credential age for notices (ticket E) and to release
    // a seat before Start. Weak on purpose: the transport owns signalling, and closing it must release the service session.
    std::weak_ptr<net::NetworkGnsRoom> online_endpoint_;
    std::chrono::steady_clock::time_point online_paired_at_{};
    std::chrono::steady_clock::time_point online_sample_at_{};
    std::optional<std::chrono::steady_clock::time_point> online_snapshot_deadline_;
    std::string online_alias_;
    // The attached room member while its roster has not arrived yet (pump_online).
    std::shared_ptr<net::NetworkGnsRoom> online_pending_;
    std::chrono::steady_clock::time_point online_pending_deadline_{};
    // Seats the single-decider agreement removed, as curated lines for LanView::mesh_notice (oldest first, bounded).
    std::size_t mesh_seen_{};
    std::vector<sim::SeatId> departed_seats_; // durable per-seat departures for LanView::roster
    LanDepartureNotices mesh_notices_;
    std::string mesh_left_text_;
    // The session's seats are positions in the staged roster (host first, admission order), not transport slots.
    std::string seat_name(net::PeerIndex position) const;
    core::Result<void> arm_mesh_repair(const net::LockstepSession& session);
    core::Result<void> retire_mesh_seat(net::PeerIndex dense);
    std::string mesh_repair_message() const;
    // "Connection to <name> could not be restored. You have left the match." for the seat the agreement removed.
    std::string removed_seat_text(const net::LockstepSession& session) const;
    void append_mesh_notice(const net::MeshIncidentResult& result, std::uint64_t now_ms);
    // The room scope a failed or cancelled request opened is closed on a drain worker: its last reference joins a worker
    // that may wait out a pending connect.
    static void retire_room(std::shared_ptr<net::NetworkGnsRoom> room);
    std::uint64_t room_edge(net::PeerIndex peer) const;
    void sample_online_route();
    std::string admission_identity(net::PeerIndex peer, std::uint64_t edge) const;
    // Pair events before Start (docs/net-online-npeer.md, section 3). False once the match has failed.
    bool drain_mesh_events();
    void begin_online(bool hosting, std::string code, std::optional<net::OnlineRoomAdmission> admission = {});
    bool pump_online();
public:
    void configure_factions(std::vector<std::string> factions) override;
    void configure_seats(std::vector<tactical::PlayerId> owners) override;
    void configure_staging_capacity(bool enabled) override { if (!handed_over_) capacity_staging_ = enabled; }
    ~TcpLanMatch() override;
    void set_port_mapping(bool enabled) override;
    void set_timeouts_for_test(std::chrono::milliseconds link, std::chrono::milliseconds setup) override { link_timeout_ = link; setup_timeout_ = setup; }
    void host(std::uint16_t port) override;
    void join_admitted(net::OnlineRoomAdmission admission) override;
    void join(std::string endpoint) override;
    // No GNS line reaches a logger after the match that installed it is cancelled or gone.
    void log_gns_sink(std::string_view action, std::uint64_t generation);
    void install_gns_log();
    void release_gns_log();
    void cancel() override;
    bool request_abort() override;
    void complete_abort() override;
    bool save_diagnostic_details() override;
    void acknowledge_recovery() override;
    void acknowledge_input_feedback() override;
    std::vector<std::string> take_console_refusals() override {
        const std::lock_guard lock(mutex_);
        return std::exchange(console_refusals_, {});
    }
    void set_discard_observer(std::function<void(std::uint64_t)> observer) override;
    void discard_command(const tactical::PlayerCommand& command);
    void discard_recovery_commands();
    void capture_diagnostic(const net::DesyncReport& report);
    void pump_setup(const skirmish::FixtureOptions& selected) override;
    void pump_setup_impl(const skirmish::FixtureOptions& selected);
    void accept() override;
    void start(const skirmish::FixtureOptions& selected) override;
    std::optional<skirmish::FixtureOptions> take_start() override;
    std::optional<skirmish::FixtureOptions> offered_setup() const override;
    LanView view() const override;
    tactical::PlayerId local_player() const override;
    void note_input(std::uint64_t tick, std::uint64_t frame, std::uint64_t ui_epoch) override;
    void note_native_input(std::uint64_t tick, std::uint64_t epoch) override;
    void note_issue(std::uint64_t sequence, std::uint64_t epoch) override;
    void set_submission_observer(std::function<void(std::uint64_t, std::uint64_t)> observer) override;
    void set_input_epoch_provider(std::function<std::optional<std::uint64_t>()> provider) override;
    platform::LiveStepDriver driver(const tactical::TacticalSetup& setup) override;
private:
    void erase_credentials() noexcept;
    void refuse_credentials(const core::Diagnostic& error);
    core::Result<void> service_recovery_io();
    net::TcpRejoinAuth tcp_rejoin_auth(std::uint64_t epoch) const;
    net::SetupResult& setup_result();
    net::LockstepSession& core_session();
    net::PeerIndex diagnostic_peer(sim::SeatId seat);
    void attach_stage_observer();
    // Chat (#9181): the match chat hub follows every session that becomes the core one (start, rejoin).
    void attach_chat(platform::LiveStepContext& context, std::uint64_t now);
    void chat_refresh(platform::LiveStepContext& context);
    void chat_announce_cheats(platform::LiveStepContext& context);
    void chat_departed(net::PeerIndex position);
    core::Diagnostic repair_diagnostic(core::Diagnostic error) const;
    core::Result<void> activate_adapter(LiveAdapter& adapter);
    void update_desync();
    core::Result<void> pump_close();
    void progress(const platform::LiveStepContext& context, std::uint64_t now);
    void input_progress(std::string_view reason);
    void set_failure(const core::Diagnostic& diagnostic, bool terminal = true);
    DriverResult drive(const tactical::TacticalSetup& setup, platform::LiveStepContext& context,
        std::span<const tactical::PlayerCommand> commands, std::uint64_t now);
    std::optional<DriverResult> drive_prepare(const tactical::TacticalSetup& setup, platform::LiveStepContext& context,
        std::span<const tactical::PlayerCommand> commands);
    std::optional<DriverResult> drive_commit(const tactical::TacticalSetup& setup, platform::LiveStepContext& context, std::uint64_t now);
    std::optional<DriverResult> drive_rejoin(const tactical::TacticalSetup& setup, platform::LiveStepContext& context, std::uint64_t now);
    std::optional<DriverResult> drive_submit(platform::LiveStepContext& context, std::uint64_t now);
    DriverResult drive_session(const tactical::TacticalSetup& setup, platform::LiveStepContext& context, std::uint64_t now);
    tactical::PlayerId local_player_unlocked() const;
    std::optional<std::uint64_t> pending_input_epoch();
    std::function<void(std::uint64_t, std::uint64_t)> submission_observer_;
    std::function<void(std::uint64_t)> discard_observer_;
    std::mutex input_epoch_mutex_;
    std::function<std::optional<std::uint64_t>()> input_epoch_provider_;
    std::filesystem::path diagnostic_root_;
    net::DiagnosticSink diagnostic_sink_;
    std::optional<net::DiagnosticBundle> diagnostic_bundle_;
    bool diagnostic_saved_{};
    std::uint64_t input_delay_{3}, monitor_delay_{3};
    std::uint64_t logged_delay_{}, logged_deferrals_{};
    net::SetupRecoveryPolicy recovery_policy_{false, true};
    std::shared_ptr<net::LanReconnectCredentials> credential_state_{std::make_shared<net::LanReconnectCredentials>()};
    LanCredentialProvider credentials_;
    bool default_credentials_{};
    net::SessionOptions retained_options_;
    net::SetupOffer retained_offer_;
    decltype(net::ResyncOptions::rebuild) recovery_factory_;
    std::optional<net::LockstepSession> rejoin_session_;
    std::unique_ptr<net::SessionAdapter> returning_adapter_;
    bool rejoin_requested_{};
    std::uint64_t gns_log_generation_{};
    std::optional<std::uint64_t> last_repair_ms_;
    std::optional<core::Diagnostic> repair_notice_;
    std::deque<net::Received> retained_rejoin_frames_;
    bool smoke_progress_{};
    std::optional<std::uint64_t> last_progress_;
    std::optional<std::uint64_t> offered_delay_, waiting_since_;
    std::string online_host_build_; // Directory observation; native hello independently verifies it.
    std::optional<std::uint64_t> net_stall_at_;
    mutable std::mutex mutex_;
    LanView view_;
    bool map_port_{};
    std::unique_ptr<net::PortMapping> mapping_;
    std::unique_ptr<TerminalIo> io_{std::make_unique<TerminalIo>()};
    std::unique_ptr<LoadTransportPump> load_pump_;
    void start_load_pump();
    std::optional<core::Diagnostic> stop_load_pump();
    bool handed_over_{}, accepted_{}, abort_requested_{};
    net::SetupProviders deferred_providers_;
    std::optional<skirmish::FixtureOptions> pending_, offered_;
    GatedMonitor gate_;
    LiveAdapter* adapter_{};
    platform::LiveStepContext* current_context_{};
    std::optional<net::SetupSession> setup_session_;
    std::optional<net::SetupResult> runtime_;
    std::shared_ptr<const tactical::TacticalSnapshot> chat_snapshot_; // the snapshot the alliance table was last built from
    std::uint64_t announced_cheats_{}; // DC-7 #8374: executed debug commands already announced in the chat (by ordinal)
    std::shared_ptr<net::MatchChatHub> chat_; // simulation thread owns; the viewer reads it through net::ActiveMatchChat
    std::vector<tactical::PlayerCommand> queued_;
    bool capacity_staging_{};
    std::vector<tactical::PlayerId> owners_{1, 2};
    std::optional<core::Diagnostic> roster_error_;
    std::deque<net::Received> early_;
    std::size_t early_bytes_{};
    std::vector<net::MatchOptions> speed_requests_;
    std::vector<bool> pause_requests_;
    net::MatchSpeedWindow speed_window_;
    std::shared_ptr<LanTrace> trace_;
    std::shared_ptr<LanDiagnostics> diagnostics_{std::make_shared<LanDiagnostics>()};
    std::string last_logged_failure_, last_lease_error_;
    // #7533: the last lobby refusal of each source (this player's own action, the room's notice) that went to the log.
    std::string logged_refusal_, logged_notice_;
    void log_lobby_refusal(const core::Diagnostic& diagnostic, std::uint64_t revision, std::string& logged);
    std::uint64_t last_renewal_failure_{};
};
} // namespace eawr::presentation::godot_backend::lan_detail
