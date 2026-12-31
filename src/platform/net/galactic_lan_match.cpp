#include "galactic_lan_match.hpp"
#include "eawr/platform/live_game_lockstep.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/core/perf_diag/sim_feed.hpp"

#include "eawr/net/desync_monitor.hpp"
#include "eawr/net/galactic_adapter.hpp"
#include "eawr/net/galactic_join.hpp"
#include "eawr/net/gns_transport.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/net/match_chat_hub.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "galactic_acceptance.hpp"
#include "lan_diagnostics.hpp"
#include "eawr/platform/save_agreement_log.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <deque>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>

namespace eawr::presentation::godot_backend {
namespace {
namespace galactic = sim::galactic;
using Tick = core::Result<std::optional<campaign::GameTick>>;

core::Diagnostic make_diagnostic(std::string_view code, std::string message) {
    core::Diagnostic error;
    error.code = code;
    error.message = std::move(message);
    return error;
}

std::optional<net::RecoveryDigest> recovery_digest(std::string_view text) {
    if (text.size() != 64) return {};
    net::RecoveryDigest digest{};
    const auto nibble = [](char value) -> std::optional<unsigned> {
        if (value >= '0' && value <= '9') return static_cast<unsigned>(value - '0');
        if (value >= 'a' && value <= 'f') return static_cast<unsigned>(value - 'a') + 10U;
        return {};
    };
    for (std::size_t index = 0; index < digest.size(); ++index) {
        const auto high = nibble(text[index * 2]), low = nibble(text[index * 2 + 1]);
        if (!high || !low) return {};
        digest[index] = static_cast<std::uint8_t>((*high << 4U) | *low);
    }
    return digest;
}

} // namespace

// A seat that watches the galaxy while a battle plays is a bystander for the chat: its join row says stay_out or spectate (the
// agreed BattleRoleChoice, the same source the viewer's battle_seat_view reads), or, once the child battle runs, no battle
// player is bound to it (an observer row, or no row at all). Agreed data only, so every peer reaches the same answer.
bool chat_stays_out(const campaign::GameTick& tick, const sim::SeatId seat) noexcept {
    if (tick.galaxy) {
        const auto& control = tick.galaxy->seat_control();
        if (control && control->battle)
            for (const auto& join : control->battle->joins)
                if (join.seat == seat && (join.side == sim::galactic::BattleJoinSide::stay_out || join.side == sim::galactic::BattleJoinSide::spectate)) return true;
    }
    if (!tick.battle) return false;
    for (const auto& row : tick.battle_seats) if (row.seat == seat) return row.player == 0;
    return true;
}

// Roles per peer, from agreed data only (the seat list and the tick), so every peer builds the same table (GC condition 3).
std::vector<net::ChatRole> galactic_chat_roles(const std::vector<net::PeerSeat>& seats, const campaign::GameTick* tick) {
    std::vector<net::ChatRole> roles;
    for (const auto& seat : seats)
        roles.push_back(!seat.may_submit || (tick && chat_stays_out(*tick, seat.seat)) ? net::ChatRole::bystander : net::ChatRole::player);
    return roles;
}

std::vector<net::MatchPingService::Seat> galactic_ping_roster(const std::vector<net::PeerSeat>& peers,
                                                             const campaign::GameTick* tick) {
    const auto roles = galactic_chat_roles(peers, tick);
    std::vector<net::MatchPingService::Seat> result(peers.size());
    for (std::size_t i = 0; i < peers.size(); ++i) {
        result[i].spectator = roles[i] == net::ChatRole::bystander;
        result[i].seat_id = peers[i].seat.value;
        if (!tick) continue;
        if (tick->battle) {
            for (const auto& seat : tick->battle_seats)
                if (seat.seat == peers[i].seat) { result[i].player = seat.player; break; }
        } else if (tick->galaxy) {
            for (const auto& seat : tick->galaxy->seats())
                if (seat.seat_id == peers[i].seat) { result[i].player = seat.player; break; }
        }
    }
    return result;
}

// The live relation of the two peers' players at this tick: one player (co-op) is allied; otherwise the galaxy's
// ControlRelation; while a child battle runs, its own players_allied for two seated players. Neutral and unknown never ally.
net::ChatAllianceTable galactic_chat_alliance(const std::vector<net::PeerSeat>& peers, const campaign::GameTick& tick) {
    net::ChatAllianceTable table(peers.size());
    if (!tick.galaxy) return table;
    const auto seats = tick.galaxy->seats();
    const auto player_of = [&](sim::SeatId seat) -> std::optional<galactic::PlayerId> {
        for (const auto& row : seats) if (row.seat_id == seat) return row.player;
        return std::nullopt;
    };
    const auto* control = tick.galaxy->control();
    const auto battle_player = [&](sim::SeatId seat) -> sim::tactical::PlayerId {
        for (const auto& row : tick.battle_seats) if (row.seat == seat) return row.player;
        return 0;
    };
    for (net::PeerIndex a = 0; a < peers.size(); ++a)
        for (net::PeerIndex b = a + 1; b < peers.size(); ++b) {
            bool allied{};
            const auto left = player_of(peers[a].seat), right = player_of(peers[b].seat);
            if (left && right) {
                allied = *left == *right;
                if (!allied && control) for (const auto& relation : control->relations)
                    if (relation.allied && ((relation.player == *left && relation.other == *right)
                        || (relation.player == *right && relation.other == *left))) { allied = true; break; }
            }
            if (tick.battle) {
                // In a battle the battle relation alone decides, for both seats. A seat with no battle player (stay out,
                // observer, no row) and neutral players are allied to nobody, and there is no fallback to the galaxy.
                const auto in_a = battle_player(peers[a].seat), in_b = battle_player(peers[b].seat);
                allied = in_a != 0 && in_b != 0 && sim::tactical::players_allied(tick.battle->players(), in_a, in_b);
            }
            table.set(a, b, allied);
        }
    return table;
}

namespace {

// Publish before the view lock is released, including early returns. Only pause notice inputs invalidate the cache;
// ordinary ticks, waiting notices and speed events do not. A reader seeing the revision can then take its snapshot.
class PauseNoticePublication final {
public:
    PauseNoticePublication(const GalacticLanView& view, std::atomic<std::uint64_t>& revision) noexcept
        : view_(view), revision_(revision), paused_(view.clock_paused && galactic_lan_gameplay_enabled(view)),
          actor_(paused_ ? view.clock_actor : sim::SeatId{}) {}
    ~PauseNoticePublication() {
        const bool paused = view_.clock_paused && galactic_lan_gameplay_enabled(view_);
        const auto actor = paused ? view_.clock_actor : sim::SeatId{};
        if (paused_ != paused || actor_ != actor) revision_.fetch_add(1, std::memory_order_release);
    }
private:
    const GalacticLanView& view_;
    std::atomic<std::uint64_t>& revision_;
    bool paused_;
    sim::SeatId actor_;
};

// The core advances only while the cadence allows a tick, but it keeps servicing the transport (as the tactical
// LanMatch gate does): a held presentation never stops receive, seal or send.
class CadenceGate final : public net::SessionMonitor {
public:
    net::DesyncMonitor* monitor{};
    bool advance_allowed{};
    bool needs_encoding(std::uint64_t tick, bool end = false) const override { return monitor->needs_encoding(tick, end); }
    core::Result<void> record(std::uint64_t tick, std::string_view hash, std::span<const std::uint8_t> state,
        std::span<const std::uint8_t> input, bool end = false) override { return monitor->record(tick, hash, state, input, end); }
    core::Result<void> record_owned(std::uint64_t tick, std::string_view hash, std::vector<std::uint8_t> state,
        std::span<const std::uint8_t> input, bool end = false) override {
        return monitor->record_owned(tick, hash, std::move(state), input, end);
    }
    core::Result<void> receive(const net::Received& frame) override { return monitor->receive(frame); }
    core::Result<void> on_input_delay(std::uint64_t delay, std::uint64_t retained) override {
        return monitor->on_input_delay(delay, retained);
    }
    core::Result<void> on_activated_input_delay(std::uint64_t delay, std::uint64_t retained) override {
        return monitor->on_activated_input_delay(delay, retained);
    }
    core::Result<void> on_departure(net::PeerIndex peer, std::uint64_t tick) override { return monitor->on_departure(peer, tick); }
    core::Result<void> on_vacant_peer(net::PeerIndex peer, std::uint64_t since) override { return monitor->on_vacant_peer(peer, since); }
    std::vector<net::PeerIndex> waiting_for_peers() const override { return monitor->waiting_for_peers(); }
    std::vector<net::PeerIndex> false_match_ends() const override { return monitor->false_match_ends(); }
    core::Result<void> settle_match_ends(std::span<const net::PeerIndex> lost = {}) override { return monitor->settle_match_ends(lost); }
    bool unproven_match_end(net::PeerIndex peer) const override { return monitor->unproven_match_end(peer); }
    std::uint64_t peers_ahead() const override { return monitor->peers_ahead(); }
    bool frozen() const override { return monitor->frozen(); }
    bool ready_for_resync() const override { return monitor->ready_for_resync(); }
    std::optional<std::uint64_t> deferred_resync_frontier() const override { return monitor->deferred_resync_frontier(); }
    core::Result<void> on_resync(std::uint64_t tick, std::string_view hash) override { return monitor->on_resync(tick, hash); }
    core::Result<void> on_link_repair(net::PeerIndex peer, std::function<bool(net::PeerIndex)> ownership = {}) override {
        return monitor->on_link_repair(peer, std::move(ownership));
    }
    bool may_step() const override { return advance_allowed && monitor->may_step(); }
    bool may_advance() const override { return advance_allowed; }
    core::Result<void> on_reconnect(std::uint64_t tick, std::string_view hash, std::span<const net::PeerIndex> inactive) override {
        return monitor->on_reconnect(tick, hash, inactive);
    }
};
} // namespace

void prepare_galactic_recovery_base(GalacticLanOptions& options, campaign::GameSession& game,
    net::GalacticSessionAdapter* adapter, std::uint64_t initial_tick) {
    if (options.initial_checkpoint) return;
    options.initial_recovery_refusal = "checkpoint_unavailable";
    if (!adapter || &adapter->game() != &game || initial_tick != 0 || game.completed_tick() != initial_tick) return;
    if (!game.retain_network_resume_state(adapter->checkpoint_network_state())) return;
    auto captured = checkpoint::save_game_checkpoint(game, checkpoint::game_identities(game.galaxy().setup()));
    if (!captured) return;
    options.initial_checkpoint = std::make_shared<const std::vector<std::uint8_t>>(std::move(captured).value());
    options.initial_recovery_refusal.clear();
}

// #10791: the phase counters run while a match with a net log does, so its slow-step line can name where the time went.
// Diagnostics only: nothing saved, hashed or decided reads them.
struct PhaseCounters {
    PhaseCounters() noexcept : was(gc_profile::enabled.exchange(true, std::memory_order_relaxed)) {}
    ~PhaseCounters() { if (!was) gc_profile::enabled.store(false, std::memory_order_relaxed); }
    PhaseCounters(const PhaseCounters&) = delete;
    PhaseCounters& operator=(const PhaseCounters&) = delete;
    bool was;
};

class GalacticLanMatch::State {
public:
    State(net::MessageTransport& transport, GalacticLanOptions options)
        : transport_(transport), options_(std::move(options)) {
        diagnostics_.sink = options_.diagnostic_sink;
        view_.entering = options_.entry.has_value(); // from the first look on, not from the first pass
    }

    State(net::MessageTransport&, GalacticLanOptions options, std::shared_ptr<net::LobbyResult> result,
        net::DesyncMonitor& monitor, std::function<void(bool)> cadence, std::shared_ptr<void> lifetime)
        : transport_(result->transport()), options_(std::move(options)), lifetime_(std::move(lifetime)),
          admission_(std::move(result)), external_cadence_(std::move(cadence)) {
        monitor_ = &monitor;
        adapter_ = dynamic_cast<net::GalacticSessionAdapter*>(&admission_->setup().adapter());
        session_ = &admission_->setup().session();
        session_->enable_departures([](sim::SeatCommandKey key) {
            return net::encode_galactic_input(key, galactic::SeatLeave{});
        });
        if (!adapter_) failed_ = make_diagnostic(net::session_errors::options, "The campaign lobby adapter is not galactic.");
        diagnostics_.sink = options_.diagnostic_sink;
    }

    ~State() {
        try { leave_before_the_first_pass(); } catch (...) { /* The host notices the closed link. */ }
        if (chat_) { chat_->detach(); net::ActiveMatchChat::retire(chat_.get()); }
        if (recovery_publication_) recovery_publication_->result.set_value(net::GalacticRecoveryRefusal::unavailable);
        if (recovery_begin_) recovery_begin_->result.set_value(net::GalacticRecoveryRefusal::unavailable);
        for (auto* opening : {&seat_row_press_, &seat_row_opening_}) if (*opening) (*opening)->result.set_value(std::nullopt);
        if (entry_begin_) entry_begin_->result.set_value({net::GalacticSeatRefusal::unavailable, entry_begin_->person.seat, 0});
        for (auto& [peer, entry] : entries_) { static_cast<void>(peer); if (entry.result) entry.result->set_value({net::GalacticSeatRefusal::unavailable, entry.person.seat, 0}); }
        if (recovery_incident_ && recovery_incident_->result) recovery_incident_->result->set_value(net::GalacticRecoveryRefusal::unavailable);
        // #11178: dropped here and not with the members, which destroy the owner of transport_ (admission_) first: a transfer
        // still in flight gives its pinned link bounds back through that transport.
        recovery_incident_.reset();
        for (auto& query : recovery_queries_) query.result.set_value(core::Result<net::GalacticRecoveryPackage>::failure(
            make_diagnostic(net::reconnect_errors::unavailable, "checkpoint_unavailable")));
    }

    void configure_recovery_restore(net::GalacticRecoveryWorker::Restore restore) { options_.recovery_restore = std::move(restore); }

    std::shared_ptr<net::MatchChatHub> chat_hub() const { const std::lock_guard lock(chat_mutex_); return chat_; }
    void keep_seats_open() noexcept { keep_open_pressed_.store(true, std::memory_order_release); }
    void continue_alone() noexcept { continue_alone_pressed_.store(true, std::memory_order_release); }
    void remove_player(const sim::SeatId seat) {
        const std::lock_guard lock(mutex_);
        if (!session_ended_ && remove_pressed_.size() < net::max_match_seats) remove_pressed_.push_back(seat);
    }
    [[nodiscard]] std::future<GalacticLanSeatAnswer> accept_newcomer(GalacticLanNewcomer person) {
        const auto seat = person.seat;
        SeatEntryBegin begin{std::move(person), {}, 0};
        auto result = begin.result.get_future();
        const std::lock_guard lock(mutex_);
        const bool closed = session_ended_ || entries_closed_;
        if (closed || entry_begin_) begin.result.set_value({closed ? net::GalacticSeatRefusal::unavailable : net::GalacticSeatRefusal::busy, seat, 0});
        else { begin.number = ++entry_requests_; entry_begin_ = std::move(begin); }
        return result;
    }
    // Every request made up to now, the waiting one and those that run; never a later one. The second form: only those for this seat.
    void cancel_newcomer(const sim::SeatId seat) {
        const std::lock_guard lock(mutex_);
        seat_cancelled_[seat.value] = entry_requests_;
        if (!entry_begin_ || entry_begin_->person.seat != seat) return;
        entry_begin_->result.set_value({net::GalacticSeatRefusal::cancelled, seat, 0});
        entry_begin_.reset();
    }
    void cancel_newcomer() {
        const std::lock_guard lock(mutex_);
        entry_cancelled_ = entry_requests_;
        if (!entry_begin_) return;
        entry_begin_->result.set_value({net::GalacticSeatRefusal::cancelled, entry_begin_->person.seat, 0});
        entry_begin_.reset();
    }
    // Hot join C3: the new people's names for later saves. Called under the live session's own lock, as may_save.
    [[nodiscard]] std::vector<platform::LiveSaveSeating> seating_changes() const {
        const std::lock_guard lock(mutex_);
        std::vector<platform::LiveSaveSeating> rows;
        for (const auto& person : view_.newcomers) rows.push_back({person.seat, person.name});
        return rows;
    }
    [[nodiscard]] bool is_host() const { return transport_.self() == 0; }
    [[nodiscard]] sim::SeatId local_seat() const {
        return transport_.self() < options_.seats.size() ? options_.seats[transport_.self()].seat : sim::SeatId{};
    }
    [[nodiscard]] GalacticLanView view() const {
        const std::lock_guard lock(mutex_);
        return view_;
    }
    [[nodiscard]] std::uint64_t clock_events() const noexcept { return clock_events_.load(std::memory_order_acquire); }
    [[nodiscard]] std::uint64_t pause_notice_revision() const noexcept { return pause_notice_revision_.load(std::memory_order_acquire); }

    Tick drive(platform::LiveGameStepContext& context, std::span<const platform::LiveGameOrder> orders, std::uint64_t now) {
        if (session_ended_) {
            auto error = make_diagnostic("EAWR-PLATFORM-0600", "A galactic LAN driver cannot be reused after its live session ended.");
            refuse_deferred(context, error);
            for (const auto& order : orders) context.refuse(order, error);
            return Tick::failure(std::move(error));
        }
        // Every order of this step that is not submitted is refused by name, so a save request cannot stay requested.
        // Never refuse while holding mutex_: the session takes its own lock in refuse, and its save path calls may_save
        // (which takes mutex_) under that lock.
        const auto refuse_all = [&](const std::string& why) {
            refuse_deferred(context, make_diagnostic(net::reconnect_errors::unavailable, why));
            for (const auto& order : orders) context.refuse(order, make_diagnostic(net::reconnect_errors::unavailable, why));
        };
        // Hot join PR S (G10): a survivor held at the recovery fence (or between commit and release) keeps the orders given meanwhile,
        // like during a save barrier, and submits them when the hold ends. The returner has no live game to give orders to.
        const auto hold_recovery_orders = [&](const std::string& why) {
            if (!recovery_incident_ || transport_.self() == recovery_incident_->target || recovery_quarantined_) return refuse_all(why);
            for (const auto& order : orders) {
                if (!std::holds_alternative<galactic::SaveRequest>(order.payload) && deferred_orders_.size() < max_deferred_orders)
                    deferred_orders_.push_back(order);
                else context.refuse(order, make_diagnostic(net::reconnect_errors::unavailable, why));
            }
        };
        service_recovery_queries();
        if (!session_) {
            if (auto opened = open(context); !opened) return end_with_failure(opened.error());
            if (options_.entry) begin_own_entry(now);
        }
        save_barrier_open_.store(session_->checkpoint_pending(), std::memory_order_release); // a recovery may have swapped the session
        attach_recovery_receiver(); recovery_now_ = now;
        service_continue_alone();
        retire_removed();
        chat_service(nullptr, now);
        const bool private_candidate = recovery_incident_ && (transport_.self() == recovery_incident_->target
            || recovery_incident_->local_published || recovery_incident_->commit_seen);
        const bool published = recovery_incident_ && recovery_incident_->local_published;
        // Only a player on the way back gives up over what somebody sends, and only over its source.
        const auto needed = recovery_incident_ && transport_.self() == recovery_incident_->target
            ? std::optional{recovery_incident_->source} : std::nullopt;
        if (!session_->pump_galactic_recovery(private_candidate, published, needed)) {
            quarantine_live_recovery(net::GalacticRecoveryRefusal::limit);
            refuse_all("recovery_quarantined");
            return Tick::success(std::nullopt);
        }
        if (auto grown = service_seat_rows(now); !grown) return end_with_failure(grown.error());
        service_entry_stop();
        service_live_recovery(context, now);
        service_seats(now);
        publish_rejoin_view(now);
        if (service_recovery_publication(context)) { hold_recovery_orders("recovery_publication_pending"); return Tick::success(std::nullopt); }
        if (recovery_incident_ && (transport_.self() == recovery_incident_->target
            || recovery_incident_->local_published || recovery_incident_->commit_seen)) {
            hold_recovery_orders("recovery_publication_pending");
            return Tick::success(std::nullopt);
        }
        if (failed_) {
            if (!recovery_listening_) { refuse_deferred(context, *failed_); return Tick::failure(*failed_); }
            if (!recovery_quarantined_) repair_links(now);
            if (repair_removed_) return end_removed();
            refuse_all("match_failed_recovery_pending");
            return Tick::success(std::nullopt);
        }
        {
            bool ended = false; GalacticLanReason reason{}; std::string message;
            {
                const std::lock_guard lock(mutex_);
                ended = view_.phase == GalacticLanPhase::ended; reason = view_.reason; message = view_.message;
            }
            if (ended) {
                refuse_deferred(context, make_diagnostic("EAWR-PLATFORM-0600", "A galactic LAN match that ended cannot accept orders."));
                for (const auto& order : orders)
                    context.refuse(order, make_diagnostic("EAWR-PLATFORM-0600", "A galactic LAN match that ended cannot accept orders."));
                if (reason == GalacticLanReason::desync && !options_.recovery_restore)
                    return Tick::failure(make_diagnostic("EAWR-PLATFORM-0600", message));
                if (reason != GalacticLanReason::desync) return Tick::success(std::nullopt);
                orders = {}; // refused above: a diagnosed desync keeps running for its recovery and must not submit them too
            }
        }
        if (&adapter_->game() != &context.game)
            return end_with_failure(make_diagnostic(net::session_errors::options,
                "The live campaign differs from the agreed lobby owner."));
        if (acceptance_ && !acceptance_ready_) {
            acceptance_->initialize(context.game, local_seat());
            acceptance_->delay = options_.input_delay;
            session_->set_stage_observer([this](std::string_view event, const net::SeatInput& input, std::uint64_t tick) {
                acceptance_->event(event, input, tick);
            });
            acceptance_ready_ = true;
        }
        adapter_->bind_executor(context.executor);
        if (!save_service_ready_) {
            auto* game = &context.game;
            if (!recovery_adapter_ && !game->network_resume_state().empty())
                if (auto restored = adapter_->restore_network_state(game->network_resume_state()); !restored)
                    return end_with_failure(restored.error());
            net::CheckpointCallbacks callbacks;
            callbacks.capture = [this, game](const auto& sequences) -> core::Result<net::CheckpointProof> {
                if (!active_save_) return core::Result<net::CheckpointProof>::failure(
                    make_diagnostic(net::session_errors::options, "save capture has no accepted request"));
                if (auto retained = game->retain_network_producer_sequences(sequences); !retained)
                    return core::Result<net::CheckpointProof>::failure(retained.error());
                save_sequences_.assign(sequences.begin(), sequences.end());
                if (auto retained = game->retain_network_resume_state(adapter_->checkpoint_network_state()); !retained)
                    return core::Result<net::CheckpointProof>::failure(retained.error());
                // One capture: the container, its bytes, the proof digests and the sealed boundary come from the same pass (#8828).
                // The digests are the ones the resume section binds, so the peer does not parse its own bytes to read them back.
                flush_save_line();
                auto captured = checkpoint::capture_game_agreement(*game, checkpoint::game_identities(game->galaxy().setup()));
                if (!captured) return core::Result<net::CheckpointProof>::failure(captured.error());
                const auto proof = net::CheckpointProof{captured.value().capture_commitment,
                    captured.value().monitor_digest, captured.value().frontier_digest};
                // Only a peer that writes a file edits sections for it; every other peer keeps the bytes and the boundary alone.
                if (active_save_->producer != local_seat() && !keeps_copy(*active_save_)) captured.value().container = {};
                capture_ = std::move(captured).value();
                return core::Result<net::CheckpointProof>::success(proof);
            };
            callbacks.commit = [this, game]() -> core::Result<void> {
                if (!capture_) return core::Result<void>::failure(
                    make_diagnostic(net::session_errors::options, "save commit has no captured agreement"));
                auto capture = std::move(*capture_); capture_.reset();
                // The frontier the capture sealed is the one the session would rebuild now: ticks and input are frozen from
                // the capture to this commit (the barrier refuses any tick past the cutoff), so rebuilding it would repeat the
                // recording copy, the replay serialise and the chained hash. The check keeps a changed tick from reusing it.
                auto boundary = capture.frontier.tick == game->completed_tick()
                    ? core::Result<campaign::HistoryBoundary>::success(capture.frontier) : game->history_frontier();
                const bool writer = active_save_ && active_save_->producer == local_seat();
                current_save_line_.report.capture = capture.timings;
                auto shared = std::make_shared<const std::vector<std::uint8_t>>(std::move(capture.bytes));
                // Scheduled before the base is retained: the base records that its returner rebases like the survivors.
                if (boundary) game->schedule_history_rebase(boundary.value());
                retain_recovery_checkpoint(shared, BaseOrigin::agreed_save);
                if (!boundary) return core::Result<void>::failure(boundary.error());
                const bool copy = !writer && active_save_ && keeps_copy(*active_save_);
                if (writer || copy) {
                    current_save_line_.times = std::make_shared<platform::SaveWriteTimes>();
                    agreed_save_ = platform::AgreedGameSave{*active_save_, game->completed_tick(),
                        writer ? *shared : std::vector<std::uint8_t>{}, {}, false,
                        std::make_shared<checkpoint::Checkpoint>(std::move(capture.container)), current_save_line_.times,
                        copy ? std::optional{local_seat()} : std::nullopt};
                }
                active_save_.reset();
                committed_save_tick_ = game->completed_tick();   // #8828 D: every peer commits at the same agreed tick
                return core::Result<void>::success();
            };
            callbacks.report = [this](const net::CheckpointReport& report) {
                // A timing transition can refuse the barrier inside the pump that produces its request event.
                if (diagnostics_.sink && !report.agreed && !active_save_) early_save_refusal_ = report;
                else on_save_report(report);
            };
            callbacks.refused = [this, game](core::Diagnostic error) {
                if (active_save_ && active_save_->producer == local_seat()) {
                    const bool busy = error.code == net::session_errors::capture_busy;
                    publish_failed_save(platform::AgreedGameSave{*active_save_, game->completed_tick(), {}, std::move(error), busy});
                }
                capture_.reset(); active_save_.reset();
            };
            session_->enable_checkpoint_barrier(std::move(callbacks));
            if (!recovery_log_) recovery_log_.emplace(options_.recovery_log_bytes);
            // The agreed setup, including saved logical seat IDs, is the match
            // lineage. A split invalidates this base before another query runs.
            const auto hash = adapter_->state_hash();
            if (lineage_ == net::RecoveryDigest{}) lineage_ = core::sha256({reinterpret_cast<const std::uint8_t*>(hash.data()), hash.size()});
            if (admission_ && recovery_log_->frontier().epoch == 0) {
                auto offer = net::encode_setup_offer(admission_->setup().offer());
                if (offer) lineage_ = core::sha256(offer.value());
            }
            if (!options_.initial_recovery_refusal.empty()) recovery_refusal_ = options_.initial_recovery_refusal;
            if (options_.initial_checkpoint) {
                retain_recovery_checkpoint(options_.initial_checkpoint, BaseOrigin::load);
                options_.initial_checkpoint.reset();
            }
            session_->set_commit_observer([this](auto tick, auto inputs, const auto& completed) {
                if (const auto digest = recovery_digest(completed.state_sha256)) {
                    const auto refusal = recovery_log_->append(tick, inputs, *digest);
                    if (refusal != net::GalacticRecoveryRefusal::none && refusal != net::GalacticRecoveryRefusal::unavailable)
                        recovery_refusal_ = std::string(net::galactic_recovery_reason(refusal));
                } else { recovery_log_->invalidate(); recovery_refusal_ = "catchup_state_hash_mismatch"; }
            });
            save_service_ready_ = true;
        }
        // Orders held back by a save barrier (#8802) go first, in the order they were given, once the barrier has cleared.
        if (!deferred_orders_.empty() && !session_->checkpoint_pending() && !session_->recovery_rejoin_pending()) {
            auto held = std::move(deferred_orders_);
            deferred_orders_.clear();
            for (const auto& order : held) submit(context, order);
        }
        if (acceptance_) acceptance_->script(context.game, local_seat(), context.game.completed_tick(), [&](const auto& payload) {
            submit(context, platform::LiveGameOrder{local_seat(), payload, {}});
        });
        for (const auto& order : orders) submit(context, order);
        service_removals(context, now);
        // The engine-side source (GC AI) is borrowed for this call only: it runs inside the gated step on every peer.
        if (context.command_source)
            adapter_->set_engine_source([&context](const campaign::GameSession&, std::uint64_t tick) {
                return core::Result<std::vector<galactic::GameCommand>>::success(context.command_source(tick));
            });
        gate_.advance_allowed = context.advance_allowed;
        if (recovery_gate_) recovery_gate_->advance_allowed = context.advance_allowed;
        if (external_cadence_) external_cadence_(context.advance_allowed);
        const auto started = acceptance_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        if (acceptance_drop_.exchange(false) && options_.acceptance_drop_links) options_.acceptance_drop_links();
        if (diagnostics_.sink && !phase_counters_) phase_counters_.emplace();
        const auto step_begun = std::chrono::steady_clock::now();
        const auto step_cpu = core::perf_diag::thread_cpu_now();
        if (phase_counters_) step_phases_ = gc_profile::snapshot();
        // #11147: the press is for the players the dialog showed as lost; nothing is lost any more, nothing happens.
        if (keep_open_pressed_.exchange(false, std::memory_order_acq_rel)) session_->release_mesh_seats(keep_open_seats_);
        auto pumped = session_->pump(now);
        save_barrier_open_.store(session_->checkpoint_pending(), std::memory_order_release);
        adapter_->set_engine_source({});
        if (phase_counters_)
            report_slow_step(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - step_begun).count(),
                step_cpu, pumped && pumped.value().completed.has_value());
        // A refusal callback can quarantine this owner inside receive(). Keep
        // that same pump from reopening simulation or replacement connections.
        if (recovery_quarantined_) return Tick::success(std::nullopt);
        // Preserve the old core's D5/mesh decision before arming any replacement
        // connection: repair must not turn a conclusive close into a new grace. On a LAN nothing else holds a lost pair of two:
        // the host dials again once the departure is applied, so a link that is back first cannot hide the input lost with it.
        if (!recovery_split_ && !session_->lost_pair_departs()) repair_links(now);
        if (repair_removed_) return end_removed();
        if (!pumped) return end_with_failure(pumped.error());
        observe_network(context.advance_allowed, pumped.value().completed.has_value(), now);
        std::optional<campaign::GameTick> tick;
        if (pumped.value().completed) {
            tick = adapter_->take_tick();
            if (!tick) return end_with_failure(make_diagnostic(net::session_errors::simulation,
                "the galaxy adapter completed a tick without publishing it"));
            chat_service(&*tick, now);
            for (const auto& event : tick->save_events) {
                if (event.kind != galactic::GalacticEventKind::save_requested) continue;
                // Any human seat may request a save. One barrier runs at a time: a request that lands while another is
                // in flight is the same on every peer, and only its own producer retries it.
                if (diagnostics_.sink && !active_save_ && (session_->checkpoint_pending() || early_save_refusal_)) {
                    current_save_line_ = {};
                    auto& row = current_save_line_.report;
                    row.requester = event.producer;
                    row.writer = event.producer == local_seat();
                    if (context.save_filename && (row.writer || keeps_copy(event))) {
                        try { row.filename = context.save_filename(event, !row.writer); } catch (...) {} // Logging cannot block a save.
                    }
                    if (early_save_refusal_) {
                        on_save_report(*early_save_refusal_);
                        early_save_refusal_.reset();
                    }
                }
                if (session_->checkpoint_pending() && !active_save_) active_save_ = event;
                else if (event.producer == local_seat()) publish_failed_save(platform::AgreedGameSave{event, context.game.completed_tick(), {},
                    make_diagnostic(net::session_errors::capture_busy, "Save failed: a roster or timing agreement overlaps capture."), true});
            }
            if (acceptance_) acceptance_->observe(context.game, *tick,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
        }
        if (acceptance_) {
            acceptance_->stall(context.advance_allowed && session_->waiting_for() && !session_->waiting_for()->peers.empty());
            if (!acceptance_->healthy()) return end_with_failure(make_diagnostic(net::session_errors::options,
                "Cannot write GC acceptance evidence."));
        }
        if (tick && tick->galaxy) {
            const std::lock_guard lock(mutex_);
            const PauseNoticePublication publish_pause(view_, pause_notice_revision_);
            const auto& game = adapter_->game();
            view_.clock_paused = game.battle() ? game.child_paused()
                : game.galaxy().clock().pause_depth > (game.pending_conflict() || game.battle_summary_hold() ? 1U : 0U);
            if (view_.clock_paused && adapter_->pause_actor()) {
                view_.clock_actor = *adapter_->pause_actor(); view_.clock_action = "paused";
            }
            const auto note_refusals = [&](const std::span<const sim::SeatId> refused, const GalacticLanClockRequest request) {
                for (const auto seat_id : refused) {
                    const auto at = std::find_if(view_.clock_refusals.begin(), view_.clock_refusals.end(),
                        [&](const auto& row) { return row.seat == seat_id && row.request == request; });
                    if (at == view_.clock_refusals.end()) view_.clock_refusals.push_back({seat_id, tick->completed_tick, request});
                    else at->completed_tick = tick->completed_tick;
                }
            };
            note_refusals(adapter_->pause_refusals(), GalacticLanClockRequest::pause);
            note_refusals(adapter_->speed_refusals(), GalacticLanClockRequest::speed);
            if (tick->galaxy != clock_snapshot_) for (const auto& event : tick->galaxy->events()) {
                using Kind = galactic::GalacticEventKind;
                if (event.kind == Kind::seat_removed) note_removed(sim::SeatId{static_cast<std::uint32_t>(event.subject)});
                std::string action;
                if (event.kind == Kind::galaxy_paused) action = "paused";
                else if (event.kind == Kind::galaxy_resumed) action = "resumed";
                else if (event.kind == Kind::speed_changed)
                    action = speed_action_text(event.subject != 0U, static_cast<std::int64_t>(event.value));
                const bool human = std::any_of(options_.seats.begin(), options_.seats.end(),
                    [&](const auto& seat) { return seat.may_submit && seat.seat == event.producer; });
                if (!action.empty() && human) {
                    view_.clock_actor = event.producer; view_.clock_action = std::move(action);
                    view_.clock_change_tick = tick->completed_tick;
                    clock_events_.fetch_add(1, std::memory_order_release); // under mutex_: a reader seeing it reads this view
                }
            }
        }
        if (tick) clock_snapshot_ = tick->galaxy;
        if (adapter_->completed_tick() >= options_.final_tick_count && monitor_->agreed_end() && !session_->checkpoint_pending()) {
            if (options_.final_output_drained && !options_.final_output_drained()) {
                if (!final_drain_started_) final_drain_started_ = now;
                if (now - *final_drain_started_ >= options_.completeness_timeout_ms)
                    return end_with_failure(make_diagnostic(net::session_errors::link_closed,
                        "Final campaign hash output did not drain before the close deadline."));
            } else final_drain_started_.reset();
        }
        refresh(pumped.value(), context.advance_allowed, now);
        return Tick::success(std::move(tick));
    }

    [[nodiscard]] bool may_save(sim::SeatId seat) const noexcept {
        const std::lock_guard lock(mutex_);
        return view_.phase != GalacticLanPhase::ended && transport_.self() < options_.seats.size()
            && options_.seats[transport_.self()].may_submit && seat == options_.seats[transport_.self()].seat;
    }
    // The tick of the last committed agreed save (simulation thread; set inside the barrier's commit on every peer).
    [[nodiscard]] std::optional<std::uint64_t> last_agreed_save_tick() const noexcept { return committed_save_tick_; }
    // The session's own save-log line (#8828 D). Simulation thread; a diagnostic consumer cannot terminate a live match.
    void save_log_line(std::string_view line) {
        if (!diagnostics_.sink) return;
        try { diagnostics_.sink(line); } catch (...) {}
    }
    // #8807: an ended match runs no more save barriers.
    [[nodiscard]] bool saves_closed() const noexcept {
        const std::lock_guard lock(mutex_);
        return view_.phase == GalacticLanPhase::ended;
    }
    // #8954: read by the UI thread while the simulation thread is inside the capture, so it takes no lock.
    [[nodiscard]] bool save_barrier_open() const noexcept { return save_barrier_open_.load(std::memory_order_acquire); }
    // #8807: lost connections ended it (no majority of the mesh, a stall, a closed link, a departure that timed out: the
    // `lost` code set of end_with_failure): the tick this peer stopped at is still held here (LiveGameStepDriver::local_save_open
    // says how far that can be past the last agreed one) and no other player can be asked, so a local save is the only save
    // left. Any other end (a diverged state, a malformed or conflicting frame, a simulation or
    // option error) may leave this peer's state different from the others', and a seat that left on purpose has its own exit.
    [[nodiscard]] bool local_save_open() const noexcept {
        const std::lock_guard lock(mutex_);
        return view_.phase == GalacticLanPhase::ended && lost_connection_;
    }
    // #9636: a fault the live session found outside the lockstep pump ends this match too, and the other peers hear why.
    void announce_failure(const core::Diagnostic& error) noexcept {
        try {
            if (view().phase == GalacticLanPhase::ended) return;
            if (session_) session_->announce_abort(error);
            static_cast<void>(end_with_failure(error));
        } catch (...) {}
    }
    // #8889: the local SeatLeave is sealed and sent to every seat (or the match ended and sends nothing).
    [[nodiscard]] bool leave_settled() const noexcept {
        const std::lock_guard lock(mutex_);
        return view_.phase == GalacticLanPhase::ended || leave_sealed_;
    }
    [[nodiscard]] std::optional<platform::AgreedGameSave> take_agreed_save() {
        if (pending_save_line_ && pending_save_line_->times && pending_save_line_->times->done.load(std::memory_order_acquire)) flush_save_line();
        // A busy refusal is retried once the transition that caused it has settled, not on every tick of a long one. A return whose
        // fence is named is one too (#11426): a request given at the fence, or before the new core applied the rejoin, is refused for good.
        const bool returning = (recovery_incident_ && recovery_incident_->barrier) || (session_ && session_->recovery_rejoin_pending());
        if (!held_retries_.empty() && !agreed_save_ && !returning && !session_->transition_pending()) {
            agreed_save_ = std::move(held_retries_.front()); held_retries_.pop_front();
        }
        return std::exchange(agreed_save_, {});
    }
    // The one log line per barrier (#8828, #8806 item 2). Observer only: it formats numbers already measured and never touches
    // state. A refusal prints at once; an agreed save prints at the commit, except on a peer that writes a file (the requester, and
    // every peer for a prebattle autosave), where it waits for that disk write.
    void on_save_report(const net::CheckpointReport& report) {
        auto line = std::exchange(current_save_line_, {});
        if (!diagnostics_.sink) return;
        auto& row = line.report;
        row.barrier = report; row.tick = adapter_->completed_tick();
        if (!report.agreed && capture_) row.capture = capture_->timings;
        diagnostics_.tick = row.tick;
        if (report.agreed && line.times) { flush_save_line(); pending_save_line_ = std::move(line); }
        else emit_save_line(row, nullptr);
    }
    void emit_save_line(const platform::SaveAgreementReport& row, const platform::SaveWriteTimes* times) {
        if (!diagnostics_.sink) return;
        // A diagnostic consumer cannot terminate a live match.
        try { diagnostics_.sink(platform::format_save_line(row, times)); } catch (...) {}
    }
    // Prints the waiting line of a file this peer writes with whatever the disk phase has reached (publish and disk read none if it never wrote).
    // Also when a player's return replaces or restores the session: that save was agreed and keeps its line.
    void flush_save_line() {
        if (!pending_save_line_) return;
        auto pending = std::move(*pending_save_line_); pending_save_line_.reset();
        emit_save_line(pending.report, pending.times.get());
    }
    // #8806: the reserved prebattle autosave (event subject 1) is the same agreed state on every peer, so each keeps a file of it
    // and the campaign can be resumed when the requester's machine is gone. A manual save stays with the player who asked for it.
    [[nodiscard]] static bool keeps_copy(const galactic::GalacticEvent& event) noexcept { return event.subject == 1U; }
    void publish_failed_save(platform::AgreedGameSave failed) {
        // One save is in flight at a time (the live session admits a request only when none is requested or captured), so
        // this holds at most one; a queue keeps a second one from ever replacing the first, whatever admits it.
        if (failed.retry) held_retries_.push_back(std::move(failed));
        else agreed_save_ = std::move(failed);
    }
    [[nodiscard]] std::span<const sim::SeatId> pause_refusals() const noexcept {
        return adapter_ ? adapter_->pause_refusals() : std::span<const sim::SeatId>{};
    }

    void session_ended() noexcept {
        try { flush_save_line(); } catch (...) { /* A log line never ends a session. */ }
        try { close_seats(); } catch (...) { /* The others notice the closed link. */ }
        // #8814: orders held by a save barrier end with the live session, like the ones still in its inbox: nobody is left to
        // read a refusal, and a later step of this driver must not refuse them to another session.
        deferred_orders_.clear();
        if (acceptance_) {
            try { acceptance_->finish(monitor_ && monitor_->agreed_end()); } catch (...) { /* Missing receipt fails verification. */ }
        }
        {
            const std::lock_guard lock(mutex_);
            session_ended_ = true;
            recovery_worker_.cancel();
            if (recovery_begin_) { recovery_begin_->result.set_value(net::GalacticRecoveryRefusal::unavailable); recovery_begin_.reset(); }
            if (recovery_incident_ && recovery_incident_->result) recovery_incident_->result->set_value(net::GalacticRecoveryRefusal::unavailable);
            recovery_incident_.reset();
            for (auto& query : recovery_queries_) query.result.set_value(core::Result<net::GalacticRecoveryPackage>::failure(
                make_diagnostic(net::reconnect_errors::unavailable, "checkpoint_unavailable")));
            recovery_queries_.clear();
            if (recovery_publication_) {
                recovery_publication_->result.set_value(net::GalacticRecoveryRefusal::unavailable);
                recovery_publication_.reset();
            }
        }
        session_ = nullptr;
        adapter_ = nullptr;
        recovery_rollback_.reset();
        recovery_session_.reset(); recovery_adapter_.reset(); recovery_gate_.reset(); recovery_monitor_.reset();
        owned_session_.reset();
        owned_adapter_.reset();
        // The admitted adapter no longer borrows the live worker executor after stop.
        if (admission_) {
            static const sim::InlineExecutor stopped_executor;
            if (auto* adapter = dynamic_cast<net::GalacticSessionAdapter*>(&admission_->setup().adapter()))
                adapter->bind_executor(stopped_executor);
        }
    }

    [[nodiscard]] std::future<core::Result<net::GalacticRecoveryPackage>> recovery_package(
        net::PeerIndex peer, net::GalacticRecoveryRequest request) {
        RecoveryQuery query{peer, std::move(request), {}};
        auto result = query.result.get_future();
        const std::lock_guard lock(mutex_);
        if (session_ended_ || !recovery_queries_.empty()) {
            query.result.set_value(core::Result<net::GalacticRecoveryPackage>::failure(make_diagnostic(
                net::reconnect_errors::unavailable, session_ended_ ? "checkpoint_unavailable" : "catchup_in_progress")));
        } else recovery_queries_.push_back(std::move(query));
        return result;
    }

    [[nodiscard]] std::future<net::GalacticRecoveryRefusal> request_recovery(net::PeerIndex source) {
        RecoveryBegin begin{source, {}}; auto result = begin.result.get_future();
        const std::lock_guard lock(mutex_);
        if (session_ended_ || recovery_begin_) begin.result.set_value(session_ended_ ? net::GalacticRecoveryRefusal::unavailable : net::GalacticRecoveryRefusal::busy);
        else recovery_begin_ = std::move(begin);
        return result;
    }

    void acceptance_drop_links(bool hold_repair) { repair_held_ = hold_repair; acceptance_drop_ = true; }
    void acceptance_release_repair() { repair_held_ = false; }
    // Hot join PR E (G4): arms the match's repair credentials (idempotent), and starts a new repair attempt (a fresh room
    // reattachment with fresh relay credentials, the grace over again) for every Rejoin press, for every new drop of a link, and
    // every repair_cycle_ms while a link stays down, until the room has held the seat for repair_hold_ms. The credentials, and so
    // the epoch both ends of a pair prove with, stay the same: only the repair stretch is new. When the room says it no longer
    // holds this seat the returner learns it (seat_released) and stops asking. An attempt that failed for the network (this PC is
    // still offline) is tried again sooner: every sixth of the cycle while the others may still keep the player (see below), then
    // with a pause that doubles up to the cycle.
    void repair_links(std::uint64_t now) {
        if (!options_.repair_recovery_links || repair_held_) return;
        static_cast<void>(options_.repair_recovery_links());
        if (!options_.restart_recovery_repair) return;
        const auto count = transport_.peer_count();
        if (repair_peer_open_.size() != count) repair_peer_open_.resize(count, true); // the table may have grown
        if (repair_peer_attached_.size() != count) repair_peer_attached_.resize(count, true);
        bool dropped = false, down = false, returned = false;
        for (net::PeerIndex peer = 0; peer < count; ++peer) {
            if (peer == transport_.self() || (vacant_seat(peer) && !coming_in(peer))) continue;
            const bool open = transport_.link(peer) == net::LinkState::open;
            if (options_.recovery_peer_attached) {
                const bool attached = options_.recovery_peer_attached(peer);
                returned = returned || (!open && attached && !repair_peer_attached_[peer]);
                repair_peer_attached_[peer] = attached;
            }
            const bool gone = peer < options_.seats.size() && std::find(view_.removed_by_host.begin(), view_.removed_by_host.end(),
                options_.seats[peer].seat) != view_.removed_by_host.end();
            if (!open && (gone || (options_.recovery_peer_released && options_.recovery_peer_released(peer)))) {
                repair_peer_open_[peer] = false; // the room let the seat go: the match removes it, nothing is left to repair
                continue;
            }
            dropped = dropped || (repair_peer_open_[peer] && !open);
            down = down || !open; repair_peer_open_[peer] = open;
        }
        const bool pressed = std::exchange(repair_attempt_pressed_, false);
        if (!down) { repair_down_since_ms_.reset(); repair_failures_ = 0; repair_network_failed_ = false; return; }
        if (repair_seat_released_) return;
        // #11147: a player who comes back after the attempts ended gets a new stretch of them: a given-up pair ignores dials.
        returned = returned && repair_down_since_ms_ && now >= *repair_down_since_ms_ + options_.repair_hold_ms;
        if (dropped || returned || !repair_down_since_ms_) {
            repair_down_since_ms_ = now; repair_last_attempt_ms_.reset(); repair_failures_ = 0; repair_network_failed_ = false;
        }
        bool attempt_failed = false;
        if (options_.recovery_repair_refusal) {
            const auto refusal = options_.recovery_repair_refusal();
            if (net::gns_repair_ends_seat(refusal)) {
                repair_seat_released_ = true; // the room ended this seat's hold: nothing is left to repair
                repair_removed_ = refusal == net::gns_repair_seat_removed;
                rejoin_wanted_ = false;
                return;
            }
            attempt_failed = refusal != 0;
        }
        repair_network_failed_ = repair_network_failed_ || attempt_failed;
        // #11147: the pause stays short for as long as the others may still keep the player (the 60 s window of the loss): a
        // network that is back in time must be tried in time.
        const bool may_be_kept = now < *repair_down_since_ms_ + 2 * options_.repair_cycle_ms;
        const auto pause = !attempt_failed ? options_.repair_cycle_ms
            : std::min(options_.repair_cycle_ms, (options_.repair_cycle_ms / 6) << (may_be_kept ? 0U : std::min(repair_failures_, 3U)));
        const bool cycle = repair_last_attempt_ms_ && now >= *repair_last_attempt_ms_ + pause
            && now < *repair_down_since_ms_ + options_.repair_hold_ms;
        if (!(dropped || pressed || !repair_last_attempt_ms_ || cycle)) return;
        if (attempt_failed) ++repair_failures_;
        repair_last_attempt_ms_ = now;
        static_cast<void>(options_.restart_recovery_repair());
    }
    // The Rejoin press (hot join PR A). The owner thread acts on it in service_rejoin(); the result is the incident's.
    [[nodiscard]] std::future<net::GalacticRecoveryRefusal> request_rejoin() {
        std::promise<net::GalacticRecoveryRefusal> promise; auto result = promise.get_future();
        const std::lock_guard lock(mutex_);
        if (session_ended_ || (options_.seats.size() < 3 && !guest_of_two())) promise.set_value(net::GalacticRecoveryRefusal::unavailable);
        else if (rejoin_press_) promise.set_value(net::GalacticRecoveryRefusal::busy);
        else rejoin_press_ = std::move(promise);
        return result;
    }

    [[nodiscard]] std::future<std::optional<net::PeerIndex>> open_seat(const std::uint32_t slot) {
        SeatRowRequest request{slot, {}}; auto result = request.result.get_future();
        const std::lock_guard lock(mutex_);
        if (session_ended_ || seat_row_press_) request.result.set_value(std::nullopt);
        else seat_row_press_ = std::move(request);
        return result;
    }

    [[nodiscard]] std::future<net::GalacticRecoveryRefusal> publish_recovery(net::GalacticRecoveryPackage package,
        net::GalacticRecoveryWorker::Result candidate, std::vector<net::GalacticRecoveryProof> proofs,
        std::optional<net::SeatInput> rejoin) {
        RecoveryPublication publication{std::move(package), std::move(candidate), std::move(proofs), std::move(rejoin), {}};
        auto result = publication.result.get_future();
        const std::lock_guard lock(mutex_);
        if (session_ended_ || recovery_publication_)
            publication.result.set_value(session_ended_ ? net::GalacticRecoveryRefusal::unavailable : net::GalacticRecoveryRefusal::busy);
        else recovery_publication_ = std::move(publication);
        return result;
    }

private:
#include "galactic_lan_match_recovery.inc"
#include "galactic_lan_match_seats.inc"
#include "galactic_lan_match_join.inc"

    bool service_recovery_publication(platform::LiveGameStepContext& context) {
        using Refusal = net::GalacticRecoveryRefusal;
        std::optional<RecoveryPublication> publication;
        { const std::lock_guard lock(mutex_); publication.swap(recovery_publication_); }
        if (!publication) return false;
        auto& request = *publication;
        const auto refuse = [&](Refusal reason) {
            recovery_refusal_ = std::string(net::galactic_recovery_reason(reason)); request.result.set_value(reason); return false;
        };
        auto& package = request.package;
        if (options_.recovery_publication_probe)
            if (const auto forced = options_.recovery_publication_probe(); forced != Refusal::none) return refuse(forced);
        if (recovery_split_ || (package.session_frontier && package.session_frontier->split)) return refuse(Refusal::divergent_epoch);
        if (request.candidate.refusal != Refusal::none) return refuse(request.candidate.refusal);
        auto* adapter = dynamic_cast<net::GalacticSessionAdapter*>(request.candidate.owner.get());
        if (!adapter || (!request.preserve_owner && (!adapter->owned_game() || !context.adopt_recovered_owner)) || !package.session_frontier
            || request.candidate.frontier != package.frontier || package.seats.size() != options_.seats.size()) return refuse(Refusal::restore);
        if (context.game.completed_tick() > package.frontier.completed_tick) return refuse(Refusal::stale_barrier);
        // Two take part: nobody can say which of the two histories is the campaign's.
        if (request.proofs.size() == 2 && context.game.completed_tick() == package.frontier.completed_tick
            && adapter_->state_hash() != adapter->state_hash()) return refuse(Refusal::divergent_epoch);
        const auto state = recovery_digest(adapter->state_hash());
        if (!state || *state != package.frontier.state || adapter->completed_tick() != package.frontier.completed_tick)
            return refuse(Refusal::state_hash);
        for (std::size_t peer = 0; peer < options_.seats.size(); ++peer)
            if (package.seats[peer].seat != options_.seats[peer].seat || package.seats[peer].may_submit != options_.seats[peer].may_submit)
                return refuse(Refusal::seat_binding);
        if (package.session_frontier->peers.size() != options_.seats.size()) return refuse(Refusal::malformed);
        auto encoded = net::encode_galactic_recovery_log(package);
        if (!encoded) return refuse(Refusal::malformed);
        const auto digest = core::sha256(encoded.value());
        std::vector<bool> proved(options_.seats.size());
        for (const auto& proof : request.proofs) {
            if (proof.peer >= proved.size() || proved[proof.peer] || proof.frontier != package.frontier || proof.sealed_log != digest)
                return refuse(Refusal::state_hash);
            proved[proof.peer] = true;
        }
        for (std::size_t peer = 0; peer < proved.size(); ++peer) {
            const bool active = !package.session_frontier->peers[peer].departed
                || (request.rejoin && request.rejoin->key.seat == options_.seats[peer].seat);
            if (proved[peer] != active) return refuse(Refusal::seat_binding);
        }
        // Do not erase newly accepted local input between proof and publication.
        // A late candidate must obtain a new barrier instead of rolling it back.
        const auto current = session_->recovery_frontier(!request.preserve_owner);
        if (!current) return refuse(Refusal::busy);
        if (current.value().split) return refuse(Refusal::divergent_epoch);
        // Only an owner that keeps running has newly accepted input to protect; a replaced one drops its old future with it.
        if (request.preserve_owner) for (const auto& batch : current.value().future) {
            if (batch.tick < package.frontier.completed_tick) {
                if (batch.tick < package.checkpoint.completed_tick) return refuse(Refusal::log_too_old);
                const auto index = batch.tick - package.checkpoint.completed_tick;
                if (index >= package.ticks.size() || package.ticks[static_cast<std::size_t>(index)].tick != batch.tick)
                    return refuse(Refusal::stale_barrier);
                const auto& recorded = package.ticks[static_cast<std::size_t>(index)].inputs;
                for (const auto& input : batch.commands)
                    if (std::find(recorded.begin(), recorded.end(), input) == recorded.end()) return refuse(Refusal::stale_barrier);
                continue;
            }
            const auto expected = std::find_if(package.session_frontier->future.begin(), package.session_frontier->future.end(), [&](const auto& row) {
                return row.sender == batch.sender && row.tick == batch.tick;
            });
            if (expected == package.session_frontier->future.end()) return refuse(Refusal::stale_barrier);
            const auto actual_bytes = net::encode_batch(batch), expected_bytes = net::encode_batch(*expected);
            if (!actual_bytes || !expected_bytes || actual_bytes.value() != expected_bytes.value()) return refuse(Refusal::stale_barrier);
        }
        net::GalacticRecoveryLog retained(options_.recovery_log_bytes);
        if (retained.checkpoint(package.checkpoint, package.bytes, package.seats, package.rebases_history) != Refusal::none)
            return refuse(Refusal::malformed);
        for (const auto& row : package.ticks)
            if (retained.append(row.tick, row.inputs, row.state) != Refusal::none) return refuse(Refusal::limit);
        auto owned_adapter = std::unique_ptr<net::GalacticSessionAdapter>(static_cast<net::GalacticSessionAdapter*>(request.candidate.owner.release()));
        owned_adapter->bind_executor(context.executor);
        // The rebuilt core runs at the delay in force at the frontier: with adaptive timing that is the last agreed change,
        // not the offered default (the frontier is refused while a change is pending).
        const std::uint64_t frontier_delay = package.session_frontier->input_delay;
        net::DesyncOptions monitor_options; monitor_options.initial_tick = package.frontier.completed_tick;
        monitor_options.input_delay = frontier_delay; monitor_options.exchange_every = options_.exchange_every;
        monitor_options.deferred_compare = options_.deferred_compare; monitor_options.final_tick = options_.final_tick_count;
        auto monitor = std::make_unique<net::DesyncMonitor>(transport_, monitor_options);
        auto gate = std::make_unique<CadenceGate>(); gate->monitor = monitor.get();
        net::SessionOptions config = session_->recovery_options();
        config.initial_tick = package.frontier.completed_tick; config.input_delay = frontier_delay;
        config.producer_sequences = owned_adapter->game().producer_sequences();
        config.final_tick_count = options_.final_tick_count; config.completeness_timeout_ms = options_.completeness_timeout_ms;
        config.unconfirmed_departure = net::UnconfirmedDeparture::host_continues;
        auto created = net::LockstepSession::create(*owned_adapter, transport_, options_.seats, config, gate.get());
        if (!created) return refuse(Refusal::restore);
        auto session = std::make_unique<net::LockstepSession>(std::move(created).value());
        session->enable_departures([](sim::SeatCommandKey key) { return net::encode_galactic_input(key, galactic::SeatLeave{}); });
        if (auto restored = session->restore_recovery_frontier(*package.session_frontier, std::move(request.rejoin)); !restored) {
            diagnostics_.emit("recovery-frontier-refused", restored.error().message, transport_.self(),
                "barrier=" + std::to_string(package.frontier.completed_tick) + " code=" + restored.error().code);
            return refuse(Refusal::malformed);
        }
        session->keep_removals(*session_); // who is still away does not know yet that it was removed
        if (!request.preserve_owner) {
            const auto services = std::static_pointer_cast<const platform::CampaignServiceConfiguration>(owned_adapter->runtime_services());
            auto adopted = context.adopt_recovered_owner({owned_adapter->owned_game(), services, package.frontier.completed_tick});
            if (!adopted) return refuse(Refusal::restore);
        }
        // Every fallible proof/restore check precedes the owner callback. The
        // following pointer exchange publishes the corresponding lockstep core.
        // #10108: a survivor keeps the core it ran until the release, so a publication that fails elsewhere can take it back.
        recovery_rollback_.reset();
        if (request.preserve_owner) {
            auto& back = recovery_rollback_.emplace();
            back.monitor = std::move(recovery_monitor_); back.gate = std::move(recovery_gate_);
            back.adapter = std::move(recovery_adapter_); back.session = std::move(recovery_session_);
            back.current_monitor = monitor_; back.current_adapter = adapter_; back.current_session = session_;
            back.log = std::move(recovery_log_); back.lineage = lineage_;
            const std::lock_guard lock(mutex_);
            back.departed = view_.departed; back.departed_lost = view_.departed_lost; back.anchor = view_.recovery_anchor;
        }
        recovery_session_ = std::move(session); recovery_adapter_ = std::move(owned_adapter);
        recovery_gate_ = std::move(gate); recovery_monitor_ = std::move(monitor);
        session_ = recovery_session_.get(); adapter_ = recovery_adapter_.get(); monitor_ = recovery_monitor_.get();
        chat_resync(recovery_now_); // rebind and refresh roles and alliance now, before the replacement's first pump
        attach_recovery_receiver();
        recovery_log_ = std::move(retained); lineage_ = package.frontier.lineage;
        if (!request.preserve_owner) { // this peer is the one that came back
            ++rejoin_synced_count_; rejoin_synced_tick_ = package.frontier.completed_tick;
            rejoin_synced_ms_ = rejoin_started_ms_ && recovery_now_ >= rejoin_started_ms_ ? recovery_now_ - rejoin_started_ms_ : 0;
            rejoin_started_ms_ = 0; rejoin_wanted_ = false; // a new person is in at the release, not yet here
        }
        failed_.reset(); recovery_listening_ = false; recovery_auto_attempts_ = 0;
        wait_peers_.clear(); // the wait of the replaced core
        recovery_refusal_.clear(); save_service_ready_ = false; capture_.reset(); flush_save_line(); active_save_.reset(); clock_snapshot_.reset();
        if (acceptance_) session_->set_stage_observer([this](std::string_view event, const net::SeatInput& input, std::uint64_t tick) {
            acceptance_->event(event, input, tick);
        });
        {
            const std::lock_guard lock(mutex_);
            const PauseNoticePublication publish_pause(view_, pause_notice_revision_);
            view_.phase = GalacticLanPhase::running; view_.reason = GalacticLanReason::none; view_.diagnostic_code.clear(); view_.message.clear();
            lost_connection_ = false;
            view_.completed_tick = package.frontier.completed_tick; view_.recovery_refusal.clear(); view_.recovery_anchor = package.checkpoint;
            view_.departed.clear();
            for (std::size_t peer = 0; peer < package.session_frontier->peers.size(); ++peer)
                if (package.session_frontier->peers[peer].departed && !proved[peer] && !vacant_seat(static_cast<net::PeerIndex>(peer))) view_.departed.push_back(options_.seats[peer].seat);
            // A seat that is back is lost no more: a later drop of it is recorded afresh.
            std::erase_if(view_.departed_lost, [&](const sim::SeatId seat) {
                return std::find(view_.departed.begin(), view_.departed.end(), seat) == view_.departed.end();
            });
        }
        request.result.set_value(Refusal::none);
        return true;
    }

    // #10108: goes back to the core this survivor ran before it published the aborted return. Called between session pumps only.
    void restore_recovery_rollback() {
        if (!recovery_rollback_) return;
        auto& back = *recovery_rollback_;
        back.current_session->adopt_galactic_recovery_input(*session_); // frames of peers that resumed first
        recovery_session_ = std::move(back.session); recovery_adapter_ = std::move(back.adapter);
        recovery_gate_ = std::move(back.gate); recovery_monitor_ = std::move(back.monitor);
        session_ = back.current_session; adapter_ = back.current_adapter; monitor_ = back.current_monitor;
        recovery_log_ = std::move(back.log); lineage_ = back.lineage;
        {
            const std::lock_guard lock(mutex_);
            view_.departed = std::move(back.departed); view_.departed_lost = std::move(back.departed_lost); view_.recovery_anchor = back.anchor;
        }
        recovery_rollback_.reset();
        // The restored session keeps its callbacks and its live clock state: running the first-pass setup again would put the
        // network state retained at the base tick back over the pauses and speed changes made since (a desync).
        save_service_ready_ = true; capture_.reset(); flush_save_line(); active_save_.reset(); clock_snapshot_.reset();
        chat_resync(recovery_now_); attach_recovery_receiver();
    }

    void service_recovery_queries() {
        std::deque<RecoveryQuery> queries;
        { const std::lock_guard lock(mutex_); queries.swap(recovery_queries_); }
        for (auto& query : queries) {
            net::GalacticRecoveryPackage package;
            const auto refusal = recovery_split_ ? net::GalacticRecoveryRefusal::divergent_epoch
                : recovery_log_ ? recovery_log_->package(query.peer, query.request, package)
                : net::GalacticRecoveryRefusal::unavailable;
            if (refusal == net::GalacticRecoveryRefusal::none) {
                auto frontier = session_->recovery_frontier();
                if (!frontier || frontier.value().split) {
                    query.result.set_value(core::Result<net::GalacticRecoveryPackage>::failure(make_diagnostic(
                        net::reconnect_errors::unavailable, frontier ? "divergent_epoch" : "frontier_agreement_in_progress")));
                } else {
                    package.session_frontier = std::move(frontier).value();
                    query.result.set_value(core::Result<net::GalacticRecoveryPackage>::success(std::move(package)));
                }
            }
            else query.result.set_value(core::Result<net::GalacticRecoveryPackage>::failure(make_diagnostic(
                net::reconnect_errors::unavailable, std::string(net::galactic_recovery_reason(refusal)))));
        }
    }
    enum class BaseOrigin { load, agreed_save, rejoin };
    void retain_recovery_checkpoint(std::shared_ptr<const std::vector<std::uint8_t>> bytes, const BaseOrigin origin) {
        if (!recovery_log_ || recovery_split_) return;
        const auto state = recovery_digest(adapter_->state_hash());
        if (!state) { recovery_log_->invalidate(); recovery_refusal_ = "catchup_state_hash_mismatch"; return; }
        const net::GalacticRecoveryAnchor anchor{1, adapter_->completed_tick(), lineage_, *state};
        const bool rebases = adapter_->game().history_rebase_scheduled();
        const bool kept = origin != BaseOrigin::agreed_save || carry_return_across_save(anchor, rebases ? bytes.get() : nullptr);
        const auto refusal = recovery_log_->checkpoint(anchor, std::move(bytes), options_.seats, rebases);
        if (refusal != net::GalacticRecoveryRefusal::none) recovery_refusal_ = std::string(net::galactic_recovery_reason(refusal));
        else { recovery_refusal_.clear(); retain_entry_base(); }
        // A return that cannot be carried across the save would get a final log on another base than the one it restored: let that
        // attempt go (before any vote) and the returner asks again on the new base.
        if (!kept && refusal == net::GalacticRecoveryRefusal::none && recovery_incident_ && !recovery_incident_->voted && !recovery_incident_->commit_seen
            && !recovery_incident_->commit_sent && !recovery_incident_->local_published) stop_live_recovery(net::GalacticRecoveryRefusal::stale_barrier);
    }
    core::Result<void> open(platform::LiveGameStepContext& context) {
        if (options_.seats.empty() || options_.seats.size() != transport_.peer_count() || transport_.self() >= options_.seats.size())
            return core::Result<void>::failure(make_diagnostic(net::session_errors::options,
                "the galactic LAN roster must list exactly one seat per transport peer"));
        net::DesyncOptions monitor_options;
        monitor_options.input_delay = options_.input_delay;
        monitor_options.exchange_every = options_.exchange_every;
        monitor_options.deferred_compare = options_.deferred_compare; monitor_options.final_tick = options_.final_tick_count;
        monitor_options.initial_tick = context.game.completed_tick();
        owned_monitor_.emplace(transport_, monitor_options);
        monitor_ = &*owned_monitor_;
        gate_.monitor = monitor_;
        net::GalacticAdapterOptions adapter_options;
        adapter_options.clock_policy = options_.clock_policy;
        adapter_options.host_seat = options_.seats.front().seat;
        owned_adapter_.emplace(context.game, context.executor, adapter_options);
        adapter_ = &*owned_adapter_;
        if (!context.game.network_resume_state().empty()) {
            auto restored = adapter_->restore_network_state(context.game.network_resume_state());
            if (!restored) return restored;
        }
        net::SessionOptions session_options;
        session_options.initial_tick = context.game.completed_tick();
        session_options.producer_sequences = context.game.producer_sequences();
        session_options.input_delay = options_.input_delay;
        session_options.final_tick_count = options_.final_tick_count;
        session_options.completeness_timeout_ms = options_.completeness_timeout_ms;
        session_options.unconfirmed_departure = net::UnconfirmedDeparture::host_continues; // D5 configured fallback
        session_options.mesh = options_.mesh;
        if (options_.configure_session) options_.configure_session(session_options);
        if (options_.adaptive_timing) {
            session_options.non_lan = true;
            session_options.adaptive_timing = net::AdaptiveTiming{.host = 0, .broadband = true, .rtt_ms = options_.adaptive_rtt_ms, .hold_on_expiry = true};
            session_options.adaptive_timing->responsive = true;
        }
        auto created = net::LockstepSession::create(*adapter_, transport_, options_.seats, session_options, &gate_);
        if (!created) return core::Result<void>::failure(created.error());
        owned_session_.emplace(std::move(created).value());
        session_ = &*owned_session_;
        // GCMP-09: SeatLeave applies WGS-P02/P04 at the agreed tick; D5 keeps the campaign running with its fallback.
        session_->enable_departures([](sim::SeatCommandKey key) {
            return net::encode_galactic_input(key, galactic::SeatLeave{});
        });
        return core::Result<void>::success();
    }

    // Local orders are untimed seat inputs: the core stamps them when it seals the batch of the next open tick.
    void submit(platform::LiveGameStepContext& context, const platform::LiveGameOrder& order) {
        if (recovery_incident_ && recovery_incident_->barrier && adapter_->completed_tick() >= *recovery_incident_->barrier) {
            // Hot join PR S (G10): held, not refused, on a survivor (a save request is never held, one barrier runs at a time).
            if (transport_.self() != recovery_incident_->target && !std::holds_alternative<galactic::SaveRequest>(order.payload)
                && deferred_orders_.size() < max_deferred_orders) {
                deferred_orders_.push_back(order);
                return;
            }
            return context.refuse(order, make_diagnostic(net::reconnect_errors::unavailable, "recovery_publication_pending"));
        }
        // #8889: the adapter fails the whole match on a SeatLeave without a configured seat-control fallback (WGS-P04). A match
        // without one has no instant leave to send: the order is refused here, nothing is waited for, the leave is today's close.
        if (std::holds_alternative<galactic::SeatLeave>(order.payload) && !adapter_->game().galaxy().seat_control()) {
            { const std::lock_guard lock(mutex_); leave_sealed_ = true; }
            return context.refuse(order, make_diagnostic("EAWR-PLATFORM-0600",
                "This match has no configured seat-control fallback, so a leave is not announced."));
        }
        if (order.tick) return context.refuse(order, make_diagnostic("EAWR-PLATFORM-0600",
            "A lockstep live game takes untimed orders only; the agreed batch stamps the tick."));
        if (order.seat != local_seat()) return context.refuse(order, make_diagnostic("EAWR-PLATFORM-0600",
            "A lockstep live game takes orders for its own seat only."));
        // #8802: while a save barrier is open the session takes no input at all. An order given in that window (a battle
        // vote, a fleet move) is held and submitted when the barrier clears, instead of being dropped. A save request is
        // never held (one barrier runs at a time), and the hold is bounded so a stuck barrier cannot grow it without end.
        // Hot join PR S: a recorded seat rejoin that the new core has not applied yet closes input the same way.
        if ((session_->checkpoint_pending() || session_->recovery_rejoin_pending()) && !std::holds_alternative<galactic::SaveRequest>(order.payload)
            && deferred_orders_.size() < max_deferred_orders) {
            deferred_orders_.push_back(order);
            return;
        }
        auto stamped = session_->submit([&order](sim::SeatCommandKey key) {
            return net::encode_galactic_input(key, order.payload);
        });
        if (stamped && std::holds_alternative<galactic::SeatLeave>(order.payload)) leave_tick_ = stamped.value().tick;
        if (!stamped) context.refuse(order, stamped.error());
        else if (acceptance_) {
            auto encoded = net::encode_galactic_input(stamped.value(), order.payload);
            if (encoded) acceptance_->event("input", {stamped.value(), std::move(encoded).value()}, context.game.completed_tick());
        }
    }

    // The match ended or failed: the orders held back by a save barrier get the refusal an order given now would get.
    void refuse_deferred(platform::LiveGameStepContext& context, const core::Diagnostic& error) {
        auto held = std::move(deferred_orders_);
        deferred_orders_.clear();
        for (const auto& order : held) context.refuse(order, error);
    }

    // #11147: the relay or the host's report says this player was removed: the match is over for them, with no Rejoin.
    Tick end_removed() {
        if (rejoin_waiting_) { rejoin_waiting_->set_value(net::GalacticRecoveryRefusal::unavailable); rejoin_waiting_.reset(); }
        rejoin_wanted_ = false; rejoin_started_ms_ = 0;
        auto ended = end_with_failure(make_diagnostic(net::mesh_errors::kicked, "You were removed from this game."));
        const std::lock_guard lock(mutex_);
        view_.rejoin = {};
        return ended;
    }

    // The host's removals: Kick / Remove presses, the relay's denial and the one agreed command per removed seat. Simulation
    // thread, before the pump.
    void service_removals(platform::LiveGameStepContext& context, const std::uint64_t now) {
        std::vector<sim::SeatId> pressed;
        { const std::lock_guard lock(mutex_); pressed.swap(remove_pressed_); }
        if (!may_remove_players()) return;
        const auto listed = [](const std::vector<sim::SeatId>& seats, const sim::SeatId seat) {
            return std::find(seats.begin(), seats.end(), seat) != seats.end();
        };
        for (const auto seat : pressed) {
            const auto peer = peer_of(seat);
            // Hot join C3: somebody who is still on the way in has not played. The entry ends and the room denies them; there is no
            // player for the agreed command to remove.
            if (auto* entry = peer ? entry_of(*peer) : nullptr; entry && entry->handed_over() && !return_committed(*peer)) {
                entry->stop = SeatRefusal::cancelled;
                options_.kick_seat(*peer);
            } else if (peer && *peer != 0 && !kicked_.contains(*peer)) wanted_.try_emplace(*peer, false);
        }
        for (auto it = wanted_.begin(); it != wanted_.end();) {
            const auto peer = it->first;
            // A press during the player's return waits for it: the removal then takes the seat the return leaves them with.
            if (returning(peer)) { it->second = true; ++it; continue; }
            if (!listed(view_.departed, options_.seats[peer].seat)) {
                if (!session_->mesh_can_eject(peer)) {
                    if (it->second) ++it; // waited for the return: asked again until the others can settle it
                    else it = wanted_.erase(it);
                    continue;
                }
                session_->eject_mesh_seats(net::mesh_seat(peer));
            }
            kicked_[peer] = {now, false};
            options_.kick_seat(peer);
            it = wanted_.erase(it);
        }
        for (auto it = kicked_.begin(); it != kicked_.end();) {
            const auto peer = it->first;
            auto& kick = it->second;
            // A denial that was lost with the host's room connection is made again when the player shows up there.
            if (now >= kick.sent_ms + 1000 && options_.recovery_peer_attached && options_.recovery_peer_attached(peer)) {
                kick.sent_ms = now;
                options_.kick_seat(peer);
            }
            const auto seat = options_.seats[peer].seat;
            if (!listed(view_.departed, seat) && !listed(view_.removed_by_host, seat) && !returning(peer)) {
                // Seated again although the command was sent: a return got in first and the command was refused for a seated
                // player. The removal is made again, from the start.
                if (kick.announced) { wanted_.try_emplace(peer, true); it = kicked_.erase(it); continue; }
                // A core that a return replaced meanwhile no longer holds the host's word.
                if (session_->mesh_can_eject(peer)) session_->eject_mesh_seats(net::mesh_seat(peer));
            }
            // The command follows the seat's departure, and waits out a save barrier like any order.
            if (!kick.announced && listed(view_.departed, seat)) {
                kick.announced = true;
                submit(context, platform::LiveGameOrder{local_seat(), galactic::SeatKick{seat}, {}});
            }
            ++it;
        }
    }

    // #11147: one removed seat, from the departure that ejected it or the host's agreed command. Under the view mutex.
    void note_removed(const sim::SeatId seat) {
        if (std::find(view_.removed_by_host.begin(), view_.removed_by_host.end(), seat) != view_.removed_by_host.end()) return;
        view_.removed_by_host.push_back(seat);
    }
    [[nodiscard]] std::optional<net::PeerIndex> peer_of(const sim::SeatId seat) const {
        for (net::PeerIndex peer = 0; peer < options_.seats.size(); ++peer)
            if (options_.seats[peer].seat == seat) return peer;
        return std::nullopt;
    }

    Tick end_with_failure(core::Diagnostic error) {
        failed_ = error;
        const std::lock_guard lock(mutex_);
        const PauseNoticePublication publish_pause(view_, pause_notice_revision_);
        view_.phase = GalacticLanPhase::ended;
        view_.diagnostic_code = error.code;
        view_.message = error.message;
        const bool removed = error.code == net::mesh_errors::kicked;
        const bool lost = error.code == net::session_errors::stalled || error.code == net::session_errors::link_closed
            || error.code == net::departure_errors::timeout || error.code == "EAWR-NET-1778" || error.code == "EAWR-NET-1779"
            || error.code == "EAWR-NET-1780" || error.code == "EAWR-NET-1781" || error.code == "EAWR-NET-1782";
        if (removed) { view_.reason = GalacticLanReason::removed; recovery_listening_ = false; }
        else if (error.code == net::session_errors::stalled) view_.reason = GalacticLanReason::stalled;
        else if (lost) view_.reason = GalacticLanReason::link_lost; // the Rejoin screen reads it
        else view_.reason = GalacticLanReason::failed;
        lost_connection_ = lost;
        // The dropped player of three or more waits for the return, and so does the guest of two, who may also continue alone.
        if (lost && ((options_.seats.size() >= 3 && options_.recovery_restore)
                || (guest_of_two() && session_ && session_->can_continue_alone()))) {
            recovery_listening_ = true; return Tick::success(std::nullopt);
        }
        // Any other two-player match ends here for good (the driver is not called again), so the reason is said now.
        if (lost && options_.seats.size() < 3) view_.rejoin.unavailable = "two_player";
        return Tick::failure(std::move(error));
    }

    // Network diagnostics only: log lines and the view's overlay data. Nothing here reaches the simulation, a hash, a
    // save or the wire. Runs on the simulation thread once per poll, like the skirmish driver's equivalent.
    // #10791: one net-log line for a step that held the session: a host that cannot pump looks dead to its peers. A low CPU
    // share means the thread was waiting or paging, not computing. Phases are each one's own time, longest first.
    void report_slow_step(const double ms, const core::perf_diag::ThreadCpuStamp& cpu_begin, const bool stepped) {
        const auto limit = static_cast<double>(options_.slow_step_ms);
        if (ms < limit || (options_.slow_step_ms == 0 && !stepped)) return;
        const auto delta = gc_profile::difference(step_phases_, gc_profile::snapshot());
        std::vector<std::pair<std::uint64_t, std::size_t>> rows; // the serial phases; the rest are summed across threads
        for (std::size_t phase = 0; phase < static_cast<std::size_t>(gc_profile::Phase::perception); ++phase)
            if (delta[phase].exclusive_ns >= 1'000'000) rows.emplace_back(delta[phase].exclusive_ns, phase);
        std::sort(rows.rbegin(), rows.rend());
        rows.resize(std::min<std::size_t>(rows.size(), 8));
        std::ostringstream detail;
        detail << std::fixed << std::setprecision(0) << "ms=" << ms << " cpu=" << std::setprecision(2)
               << core::perf_diag::thread_cpu_ratio(cpu_begin, core::perf_diag::thread_cpu_now()) << " phases=";
        for (const auto& [ns, phase] : rows) detail << gc_profile::names[phase] << ':' << (ns / 1'000'000) << ',';
        diagnostics_.tick = adapter_->completed_tick();
        diagnostics_.emit("slow-step", "step-time", transport_.self(), detail.str());
    }

    // The lockstep pacer's interval: the speed of the layer that runs, and the nominal rate while it is paused.
    static double agreed_tick_ms(const campaign::GameSession& game) {
        const auto& clock = game.galaxy().clock();
        const bool battle = game.mode() == campaign::SessionMode::battle;
        const auto speed = (battle ? game.child_paused() : clock.pause_depth != 0) ? sim::math::Fixed::from_raw(sim::math::Fixed::scale)
            : battle ? clock.tactical_speed : clock.strategic_speed;
        return std::chrono::duration<double, std::milli>(platform::LiveGameSession::tick_interval(speed)).count();
    }

    void observe_network(bool due, bool stepped, std::uint64_t now) {
        diagnostics_.seat = transport_.self();
        diagnostics_.tick = adapter_->completed_tick();
        // Say once which input-delay mode this match runs, then every agreed change: proposals should be rare (a stable
        // link proposes once, to leave the offered delay), so the count is part of the line.
        if (const auto delay = session_->input_delay(); delay != logged_delay_) {
            diagnostics_.emit(logged_delay_ == 0 ? "timing-mode" : "input-delay-change",
                session_->adaptive_timing_enabled() ? "adaptive" : "fixed", transport_.self(),
                "delay=" + std::to_string(delay) + " changes=" + std::to_string(logged_delay_ == 0 ? 0 : ++delay_changes_) + " galactic=true");
            logged_delay_ = delay;
        }
        // The core reports its completeness wait only while the cadence gate is open; the monitor's wait (hash
        // exchange) is live regardless.
        const auto& completeness = session_->waiting_for();
        const bool core_waiting = due && completeness && !completeness->peers.empty();
        const std::vector<net::PeerIndex> missing = core_waiting ? completeness->peers : monitor_->waiting_for_peers();
        const auto wait_kind = session_->wait_kind(due, stepped);
        const bool waiting = wait_kind != net::SessionWaitKind::none;
        diagnostics_.stall(waiting, now, missing);
        diagnostics_.ledger.observe(now, waiting, missing.empty() ? net::PeerIndex{} : missing.front(),
            waiting ? static_cast<presentation::ui::NetWaitKind>(wait_kind) : presentation::ui::NetWaitKind::batch);
        diagnostics_.links(transport_, [](net::PeerIndex) { return "transport"; });
        // The ledger scan is bounded but the driver polls far more often than the overlay redraws.
        if (net_view_at_ && now >= *net_view_at_ && now - *net_view_at_ < 100) return;
        net_view_at_ = now;
        std::vector<presentation::ui::NetPeerLink> peers;
        for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
            if (peer == transport_.self()) continue;
            const auto stats = transport_.link_stats(peer);
            constexpr double per_ms = 1.0 / 1000.0;
            const auto route = options_.link_route ? options_.link_route(peer) : presentation::ui::NetRouteInfo{};
            diagnostics_.route(peer, route, stats ? stats->loss_pct : 0.0);
            peers.push_back(stats
                ? presentation::ui::NetPeerLink{peer, true, static_cast<double>(stats->smoothed_rtt.count()) * per_ms,
                                                static_cast<double>(stats->jitter.count()) * per_ms, stats->loss_pct, route.route, route.lossy}
                : presentation::ui::NetPeerLink{peer, false, 0.0, 0.0, 0.0, route.route, route.lossy});
        }
        auto stall = diagnostics_.ledger.snapshot(now);
        for (auto& peer : peers) {
            peer.input_tick_ms = diagnostics_.input_tick_ms(peer.peer, session_->received_through(peer.peer), now);
            LanDiagnostics::receipts(peer, *session_, peer.peer);
        }
        const auto local_tick_ms = diagnostics_.input_tick_ms(transport_.self(), adapter_->completed_tick(), now);
        const std::lock_guard lock(mutex_);
        view_.net_seat = transport_.self();
        view_.net_peers = std::move(peers);
        view_.net_stall = stall;
        view_.net_input_delay = session_->input_delay();
        view_.net_lead_ticks = session_->next_seal() > adapter_->completed_tick()
            ? session_->next_seal() - adapter_->completed_tick() : 0;
        view_.net_local_tick_ms = local_tick_ms;
        view_.net_poll_gap_ms = session_->max_poll_gap_ms();
        view_.net_tick_ms = agreed_tick_ms(adapter_->game());
    }

    // Simulation thread, once per drive. Out of sim: reads the agreed tick, writes only the hub.
    void chat_service(const campaign::GameTick* tick, std::uint64_t now) {
        if (!session_ || options_.seats.size() < 2 || transport_.self() >= options_.seats.size()) return;
        if (!chat_) {
            net::MatchChatHub::Options hub;
            hub.self = transport_.self();
            hub.host = 0; // peer zero offers the setup and hosts the room
            hub.roles = galactic_chat_roles(options_.seats, nullptr);
            hub.seats = chat_seat_labels();
            const std::lock_guard lock(chat_mutex_);
            chat_ = std::make_shared<net::MatchChatHub>(std::move(hub));
        }
        if (tick) {
            chat_->set_roles(galactic_chat_roles(options_.seats, tick));
            chat_->set_alliance(galactic_chat_alliance(options_.seats, *tick)); // the live relation, every completed tick
            for (const auto& use : tick->debug_announcements) {
                const auto* verb = galactic::find_debug_verb(use.verb);
                if (!verb) continue;
                for (net::PeerIndex peer = 0; peer < options_.seats.size(); ++peer)
                    if (options_.seats[peer].seat == use.seat) {
                        chat_->announce_cheat(peer, (std::uint64_t{1} << 63) | use.id, std::string(verb->name));
                        break;
                    }
            }
        }
        if (tick) chat_->set_ping_roster(galactic_ping_roster(options_.seats, tick));
        if (chat_session_ != session_) {
            chat_->attach(*session_, now); // the new core's transport and handler; the old session's chat handler goes quiet
            chat_session_ = session_;
            net::ActiveMatchChat::publish(chat_);
        }
        chat_->pump(now);
    }
    // The replacement core after a recovery: the agreed state of the recovered game is read directly (the same rows a
    // completed tick carries), so the hub is bound to the new session and holds the recovered alliance and roles before the
    // replacement pumps once (GC 12-02). Out of sim: reads the game, writes only the hub.
    void chat_resync(std::uint64_t now) {
        chat_session_ = nullptr;
        if (!chat_ || !session_ || !adapter_) { return; }
        campaign::GameTick view;
        const auto& game = adapter_->game();
        view.galaxy = game.galaxy().snapshot();
        if (const auto* battle = game.battle()) view.battle = battle->snapshot();
        if (const auto* conflict = game.conflict(); conflict && view.battle) view.battle_seats = conflict->seats;
        chat_->set_roles(galactic_chat_roles(options_.seats, &view));
        chat_->set_alliance(galactic_chat_alliance(options_.seats, view));
        chat_->attach(*session_, now);
        chat_session_ = session_;
    }
    void chat_departed(sim::SeatId seat) {
        if (!chat_) return;
        for (net::PeerIndex peer = 0; peer < options_.seats.size(); ++peer)
            if (options_.seats[peer].seat == seat) chat_->depart(peer);
    }

    void refresh(const net::PumpResult& pumped, bool due, std::uint64_t now) {
        const std::lock_guard lock(mutex_);
        const PauseNoticePublication publish_pause(view_, pause_notice_revision_);
        view_.completed_tick = adapter_->completed_tick();
        view_.recovery_refusal = recovery_refusal_;
        view_.may_remove = may_remove_players();
        view_.recovery_anchor = recovery_log_ && recovery_log_->frontier().epoch && !recovery_split_
            ? std::optional{recovery_log_->frontier()} : std::nullopt;
        const auto& game = adapter_->game();
        view_.clock_paused = game.battle() ? game.child_paused()
            : game.galaxy().clock().pause_depth > (game.pending_conflict() || game.battle_summary_hold() ? 1U : 0U);
        for (const auto& event : pumped.departure_events) {
            // The host of two goes on with the whole campaign; a guest that chose to continue alone has split from it.
            if (event.reason != net::DepartureReason::quit && session_->split()) {
                recovery_split_ = view_.split = true;
                if (recovery_log_) recovery_log_->invalidate();
                recovery_refusal_ = view_.recovery_refusal = "divergent_epoch";
                view_.recovery_anchor.reset();
            }
            if (event.reason == net::DepartureReason::quit) recovery_quit_seats_.push_back(event.key.seat);
            view_.departed.push_back(event.key.seat);
            chat_departed(event.key.seat);
            for (net::PeerIndex peer = 0; peer < options_.seats.size(); ++peer)
                if (options_.seats[peer].seat == event.key.seat && (session_->mesh_ejected() & net::mesh_seat(peer))) note_removed(event.key.seat);
            (event.reason == net::DepartureReason::quit ? view_.departed_quit : view_.departed_lost).push_back(event.key.seat);
            if (event.key.seat == local_seat()) {
                view_.phase = GalacticLanPhase::ended;
                view_.reason = GalacticLanReason::local_left;
                view_.message = "You left the Galactic match at agreed tick " + std::to_string(event.key.tick) + ".";
            } else if (view_.reason != GalacticLanReason::local_left)
                view_.message = "Seat " + std::to_string(event.key.seat.value) + " departed at agreed tick "
                    + std::to_string(event.key.tick) + ". You can continue playing or quit.";
        }
        // #8889: sealing a batch sends it to every seat, so once the stamped tick is behind the seal point the leave is out.
        if (leave_tick_ && !leave_sealed_ && session_->next_seal() > *leave_tick_) leave_sealed_ = true;
        if (view_.phase == GalacticLanPhase::ended) return;
        // The core only reports a completeness wait while the cadence gate is open; keep the last one otherwise.
        if (due) {
            const auto& waiting = session_->waiting_for();
            if (waiting && !waiting->peers.empty()) {
                wait_peers_ = waiting->peers;
                wait_since_ = waiting->since_ms;
            } else wait_peers_.clear();
        }
        if (monitor_->frozen()) {
            view_.phase = GalacticLanPhase::ended;
            view_.reason = GalacticLanReason::desync;
            view_.message = "The match state of the players diverged.";
            // With two players left nobody can say which history is the campaign's, however many the table has room for.
            if (options_.recovery_restore && monitor_->active_peers() < 3) {
                recovery_split_ = true; if (recovery_log_) recovery_log_->invalidate();
                recovery_refusal_ = view_.recovery_refusal = "divergent_epoch"; view_.recovery_anchor.reset();
            }
            return;
        }
        if (view_.completed_tick >= options_.final_tick_count && monitor_->agreed_end() && !final_drain_started_
            && !session_->checkpoint_pending()) {
            view_.phase = GalacticLanPhase::ended;
            view_.reason = GalacticLanReason::completed;
            return;
        }
        bool connected = monitor_->setup_agreed();
        // A seat that left by an agreed departure is out until a recovery brings it back. Its transport edge may sit in
        // `connecting` while the host keeps a listener open; that must not turn the running match into "connecting".
        const auto departed_peer = [&](net::PeerIndex peer) {
            return peer < options_.seats.size() && (vacant_seat(peer)
                || std::find(view_.departed.begin(), view_.departed.end(), options_.seats[peer].seat) != view_.departed.end());
        };
        for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer)
            if (peer != transport_.self() && !departed_peer(peer) && transport_.link(peer) == net::LinkState::connecting) connected = false;
        view_.waiting_for.clear();
        publish_disconnect(pumped, due, now, departed_peer);
        if (!connected) view_.phase = GalacticLanPhase::connecting;
        else if (!wait_peers_.empty() && now >= wait_since_ && now - wait_since_ > options_.waiting_notice_ms) {
            view_.phase = GalacticLanPhase::waiting_for_peer;
            view_.waiting_for = wait_peers_;
        } else if (!view_.departed.empty()) view_.phase = GalacticLanPhase::departed;
        else view_.phase = GalacticLanPhase::running;
    }

    // #11147: the disconnect dialog's facts and the players' choice on it. Simulation thread, under the view mutex. The wait is
    // counted from the last completed tick here: the session starts its own wait again while a pair-loss incident runs.
    template <class Departed>
    void publish_disconnect(const net::PumpResult& pumped, bool due, std::uint64_t now, const Departed& departed_peer) {
        // What the match waits for: an input batch (the session's list, read while the cadence gate is open), a hash, or a lost
        // player. The session does not always list a lost player (a pending timing vote or departure agreement stops it first).
        auto waiting = wait_peers_;
        const bool batch_wait = !waiting.empty();
        if (!batch_wait) waiting = monitor_->waiting_for_peers();
        const auto mesh = session_->mesh_wait_status();
        if (lost_since_.size() != transport_.peer_count()) lost_since_.resize(transport_.peer_count());
        GalacticLanDisconnect facts;
        bool any_down = false;
        for (net::PeerIndex peer = 0; peer < transport_.peer_count(); ++peer) {
            if (peer == transport_.self() || departed_peer(peer)) { lost_since_[peer].reset(); continue; }
            GalacticLanPeerWait row;
            row.peer = peer;
            // A pair that is down holds the match while a pair-loss incident runs, also when others still reach the player (one
            // broken pair): it is waited for, but only a player nobody reaches is lost.
            row.down = transport_.link(peer) != net::LinkState::open;
            row.lost = row.down && (!mesh || (mesh->missing & net::mesh_seat(peer)) != 0);
            if (!row.lost) lost_since_[peer].reset();
            else if (!lost_since_[peer]) lost_since_[peer] = now;
            if (row.lost) row.lost_ms = now - *lost_since_[peer];
            any_down = any_down || row.down;
            facts.peers.push_back(row);
        }
        const bool anyone = !waiting.empty() || any_down;
        if (pumped.completed || (due && !anyone)) stall_since_.reset();
        else if (anyone && !stall_since_) stall_since_ = batch_wait ? std::min(wait_since_, now) : now;
        if (stall_since_) facts.waited_ms = now - *stall_since_;
        for (auto& row : facts.peers) {
            row.waited = stall_since_.has_value()
                && (row.down || std::find(waiting.begin(), waiting.end(), row.peer) != waiting.end());
            if (row.waited || row.down) {
                const auto heard = session_->last_heard_ms(row.peer);
                const auto since = heard != 0 ? heard : stall_since_.value_or(now);
                row.silent_ms = now > since ? now - since : 0;
            }
            row.can_kick = view_.may_remove && (row.waited || row.lost) && !kicked_.contains(row.peer) && !wanted_.contains(row.peer)
                && session_->mesh_can_eject(row.peer);
        }
        facts.removing = (mesh && mesh->ejected != 0) || !wanted_.empty()
            || std::any_of(kicked_.begin(), kicked_.end(), [](const auto& row) { return !row.second.announced; });
        // The online room's agreement is what can give a seat up: only a seat nobody reaches, and only while the others are a
        // majority (never a silent player whose link is open, and never one side of a single broken pair).
        const bool choosable = mesh && session_->mesh_gives_seats_up() && mesh->majority && mesh->missing != 0;
        if (choosable && mesh->remaining) facts.remaining_ms = static_cast<std::uint64_t>(mesh->remaining->count());
        facts.keeping_open = mesh && mesh->released != 0;
        facts.can_keep_open = choosable && !facts.keeping_open;
        keep_open_seats_ = facts.can_keep_open ? mesh->missing : net::MeshSeats{};
        view_.disconnect = std::move(facts);
    }

    struct RecoveryQuery {
        net::PeerIndex peer{};
        net::GalacticRecoveryRequest request;
        std::promise<core::Result<net::GalacticRecoveryPackage>> result;
    };
    struct RecoveryPublication {
        net::GalacticRecoveryPackage package;
        net::GalacticRecoveryWorker::Result candidate;
        std::vector<net::GalacticRecoveryProof> proofs;
        std::optional<net::SeatInput> rejoin;
        std::promise<net::GalacticRecoveryRefusal> result;
        bool preserve_owner{};
    };
    std::optional<RecoveryPublication> recovery_publication_;
    std::deque<RecoveryQuery> recovery_queries_;
    std::optional<net::GalacticRecoveryLog> recovery_log_;
    net::RecoveryDigest lineage_{};
    std::string recovery_refusal_;
    bool recovery_split_{}, recovery_listening_{}, recovery_quarantined_{};
    std::vector<sim::SeatId> recovery_quit_seats_; // Hot join PR S (G11): seats whose agreed departure was a deliberate leave, simulation thread only
    // Hot join PR A. rejoin_press_ is guarded by mutex_; the rest belongs to the simulation thread.
    std::atomic<bool> acceptance_drop_{}, repair_held_{};
    std::optional<std::promise<net::GalacticRecoveryRefusal>> rejoin_press_, rejoin_waiting_;
    // Hot join PR E: the repair attempts of one loss (simulation thread only).
    std::vector<bool> repair_peer_open_, repair_peer_attached_;
    std::optional<std::uint64_t> repair_down_since_ms_, repair_last_attempt_ms_;
    bool repair_attempt_pressed_{}, repair_seat_released_{}, repair_network_failed_{};
    unsigned repair_failures_{};
    bool rejoin_wanted_{}; // a pressed Rejoin keeps asking (bounded) until the player is back, whatever ends an attempt
    std::uint64_t rejoin_started_ms_{}, rejoin_wait_started_ms_{}, rejoin_synced_count_{}, rejoin_synced_tick_{}, rejoin_synced_ms_{};
    net::MessageTransport& transport_;
    GalacticLanOptions options_;
public:
    std::unique_ptr<GalacticAcceptance> acceptance_;
private:
    bool acceptance_ready_{}, save_service_ready_{};
    std::optional<galactic::GalacticEvent> active_save_;
    std::vector<std::pair<sim::SeatId, std::uint64_t>> save_sequences_; // the producer cursors the latest save capture sealed
    static constexpr std::size_t max_deferred_orders = 256;
    std::vector<platform::LiveGameOrder> deferred_orders_; // orders given while a save barrier was open (#8802), driver thread only
    // The agreed capture between the barrier's capture and its commit or refusal (#8828), simulation thread only.
    std::optional<checkpoint::GameCapture> capture_;
    // Keep the request identity through commit (which clears active_save_) and any asynchronous disk write.
    struct PendingSaveLine { platform::SaveAgreementReport report; std::shared_ptr<platform::SaveWriteTimes> times; };
    PendingSaveLine current_save_line_;
    std::optional<net::CheckpointReport> early_save_refusal_;
    std::optional<PendingSaveLine> pending_save_line_;
    std::optional<platform::AgreedGameSave> agreed_save_;
    std::atomic<bool> save_barrier_open_{}; // #8954: written by the simulation thread at the start of a drive and after its pump
    std::optional<std::uint64_t> committed_save_tick_;   // #8828 D: tick of the last committed agreed save, none before the first
    std::deque<platform::AgreedGameSave> held_retries_;
    mutable std::mutex mutex_;
    GalacticLanView view_;
    bool lost_connection_{}; // #8807: the match ended for a lost connection (guarded by mutex_)
    std::optional<std::uint64_t> leave_tick_; // #8889: the tick our own SeatLeave was stamped for (driver thread only)
    bool leave_sealed_{}; // #8889: the batch that carries it has been sealed and sent (guarded by mutex_)
    LanDiagnostics diagnostics_; // simulation thread only
    std::optional<PhaseCounters> phase_counters_;
    gc_profile::Snapshot step_phases_{}; // the counters before the running pump
    std::optional<std::uint64_t> net_view_at_;
    std::uint64_t logged_delay_{}, delay_changes_{};
    std::atomic<std::uint64_t> pause_notice_revision_{};
    std::atomic<std::uint64_t> clock_events_{}; // #5355: see GalacticLanMatch::clock_events()
    std::shared_ptr<const galactic::GalacticSnapshot> clock_snapshot_;
    std::optional<core::Diagnostic> failed_;
    bool session_ended_{};
    std::optional<std::uint64_t> final_drain_started_;
    // Declaration order is destruction order reversed: the session goes before the adapter, gate and monitor it uses.
    std::shared_ptr<void> lifetime_;
    std::shared_ptr<net::LobbyResult> admission_;
    std::function<void(bool)> external_cadence_;
    std::unique_ptr<net::DesyncMonitor> recovery_monitor_;
    std::unique_ptr<CadenceGate> recovery_gate_;
    std::unique_ptr<net::GalacticSessionAdapter> recovery_adapter_;
    std::unique_ptr<net::LockstepSession> recovery_session_;
    std::optional<net::DesyncMonitor> owned_monitor_;
    CadenceGate gate_;
    std::optional<net::GalacticSessionAdapter> owned_adapter_;
    std::optional<net::LockstepSession> owned_session_;
    net::DesyncMonitor* monitor_{};
    net::GalacticSessionAdapter* adapter_{};
    net::LockstepSession* session_{};
    // #10108: what a survivor ran before it published a return, kept until the source releases that return. Members are
    // declared so that the session is destroyed before what it uses.
    struct RecoveryRollback {
        // User-provided: with an implicit one, clang cannot emplace this nested type while the enclosing class is incomplete.
        RecoveryRollback() noexcept {}
        std::unique_ptr<net::DesyncMonitor> monitor;
        std::unique_ptr<CadenceGate> gate;
        std::unique_ptr<net::GalacticSessionAdapter> adapter;
        std::unique_ptr<net::LockstepSession> session;
        net::DesyncMonitor* current_monitor{};
        net::GalacticSessionAdapter* current_adapter{};
        net::LockstepSession* current_session{};
        std::optional<net::GalacticRecoveryLog> log;
        net::RecoveryDigest lineage{};
        std::vector<sim::SeatId> departed, departed_lost;
        std::optional<net::GalacticRecoveryAnchor> anchor;
    };
    std::optional<RecoveryRollback> recovery_rollback_;
    // Chat (#9181). The hub lives as long as the match; chat_session_ is the session it is chained into (null forces a
    // re-attach after a recovery swapped the core).
    std::shared_ptr<net::MatchChatHub> chat_;
    net::LockstepSession* chat_session_{};
    mutable std::mutex chat_mutex_; // guards the one assignment of chat_ against chat_hub() readers
    std::vector<net::PeerIndex> wait_peers_;
    std::uint64_t wait_since_{};
    // #11147: the disconnect dialog (simulation thread), and the press from the UI thread.
    std::optional<std::uint64_t> stall_since_;
    std::vector<std::optional<std::uint64_t>> lost_since_;
    net::MeshSeats keep_open_seats_{};
    std::atomic<bool> keep_open_pressed_{}, continue_alone_pressed_{};
    // #11147: the host's removals. remove_pressed_ is guarded by mutex_, the rest belongs to the simulation thread.
    struct Kick { std::uint64_t sent_ms{}; bool announced{}; };
    std::vector<sim::SeatId> remove_pressed_;
    std::map<net::PeerIndex, Kick> kicked_;
    std::map<net::PeerIndex, bool> wanted_; // presses not acted on yet; true once one had to wait for a return
    std::size_t retired_{}; // entries of view_.removed_by_host whose pair is retired
    bool repair_removed_{}; // the room refused this player's return: the host removed them
};

GalacticLanMatch::GalacticLanMatch(net::MessageTransport& transport, GalacticLanOptions options)
    : state_(std::make_shared<State>(transport, std::move(options))) {}
GalacticLanMatch::GalacticLanMatch(net::MessageTransport& transport, GalacticLanOptions options,
    std::shared_ptr<net::LobbyResult> result, net::DesyncMonitor& monitor,
    std::function<void(bool)> cadence, std::shared_ptr<void> lifetime)
    : state_(std::make_shared<State>(transport, std::move(options), std::move(result), monitor,
        std::move(cadence), std::move(lifetime))) {}
GalacticLanMatch::~GalacticLanMatch() = default;

std::shared_ptr<platform::LiveGameStepDriver> GalacticLanMatch::driver() {
    class Driver final : public platform::LiveGameStepDriver {
    public:
        explicit Driver(std::shared_ptr<State> state) : state_(std::move(state)) {}
        core::Result<std::optional<campaign::GameTick>> step(platform::LiveGameStepContext& context,
            std::span<const platform::LiveGameOrder> orders, std::uint64_t now_ms) override {
            return state_->drive(context, orders, now_ms);
        }
        void session_ended() noexcept override { state_->session_ended(); }
        bool may_save(sim::SeatId seat) const noexcept override { return state_->may_save(seat); }
        bool saves_closed() const noexcept override { return state_->saves_closed(); }
        bool local_save_open() const noexcept override { return state_->local_save_open(); }
        bool save_barrier_open() const noexcept override { return state_->save_barrier_open(); }
        bool leave_settled() const noexcept override { return state_->leave_settled(); }
        std::vector<platform::LiveSaveSeating> seating_changes() const override { return state_->seating_changes(); }
        void announce_failure(const core::Diagnostic& error) noexcept override { state_->announce_failure(error); }
        std::optional<platform::AgreedGameSave> take_agreed_save() override { return state_->take_agreed_save(); }
        void save_log_line(std::string_view line) override { state_->save_log_line(line); }
        std::optional<std::uint64_t> last_agreed_save_tick() const noexcept override { return state_->last_agreed_save_tick(); }
        std::span<const sim::SeatId> pause_refusals() const noexcept override { return state_->pause_refusals(); }
    private:
        std::shared_ptr<State> state_;
    };
    return std::make_shared<Driver>(state_);
}
std::future<core::Result<net::GalacticRecoveryPackage>> GalacticLanMatch::recovery_package(
    net::PeerIndex peer, net::GalacticRecoveryRequest request) {
    return state_->recovery_package(peer, std::move(request));
}
void GalacticLanMatch::keep_seats_open() { state_->keep_seats_open(); }
void GalacticLanMatch::continue_alone() { state_->continue_alone(); }
void GalacticLanMatch::remove_player(const sim::SeatId seat) { state_->remove_player(seat); }

std::future<net::GalacticRecoveryRefusal> GalacticLanMatch::request_recovery(net::PeerIndex source) {
    return state_->request_recovery(source);
}
std::future<std::optional<net::PeerIndex>> GalacticLanMatch::open_seat(const std::uint32_t slot) { return state_->open_seat(slot); }
std::future<net::GalacticRecoveryRefusal> GalacticLanMatch::request_rejoin() { return state_->request_rejoin(); }
std::future<GalacticLanSeatAnswer> GalacticLanMatch::accept_newcomer(GalacticLanNewcomer person) { return state_->accept_newcomer(std::move(person)); }
void GalacticLanMatch::cancel_newcomer() { state_->cancel_newcomer(); }
void GalacticLanMatch::cancel_newcomer(const sim::SeatId seat) { state_->cancel_newcomer(seat); }
void GalacticLanMatch::acceptance_drop_links(bool hold_repair) { state_->acceptance_drop_links(hold_repair); }
void GalacticLanMatch::acceptance_release_repair() { state_->acceptance_release_repair(); }
std::future<net::GalacticRecoveryRefusal> GalacticLanMatch::publish_recovery(net::GalacticRecoveryPackage package,
    net::GalacticRecoveryWorker::Result candidate, std::vector<net::GalacticRecoveryProof> proofs, std::optional<net::SeatInput> rejoin) {
    return state_->publish_recovery(std::move(package), std::move(candidate), std::move(proofs), std::move(rejoin));
}
GalacticLanView GalacticLanMatch::view() const { return state_->view(); }
std::uint64_t GalacticLanMatch::clock_events() const noexcept { return state_->clock_events(); }
std::uint64_t GalacticLanMatch::pause_notice_revision() const noexcept { return state_->pause_notice_revision(); }
bool GalacticLanMatch::is_host() const { return state_->is_host(); }
sim::SeatId GalacticLanMatch::local_seat() const { return state_->local_seat(); }
std::shared_ptr<net::MatchChatHub> GalacticLanMatch::chat_hub() const { return state_->chat_hub(); }
void GalacticLanMatch::configure_recovery_restore(net::GalacticRecoveryWorker::Restore restore) {
    state_->configure_recovery_restore(std::move(restore));
}
void GalacticLanMatch::configure_acceptance(std::filesystem::path directory, std::string campaign, bool stock, std::string difficulty,
    std::string difficulty_level) {
    if (!directory.empty()) state_->acceptance_ = std::make_unique<GalacticAcceptance>(std::move(directory), std::move(campaign), stock,
        std::move(difficulty), std::move(difficulty_level));
}

} // namespace eawr::presentation::godot_backend
