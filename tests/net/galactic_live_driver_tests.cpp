#include "../galactic/ability_fixture.hpp"
#include "../galactic/galactic_support.hpp"
#include "../galactic/raid_fixture.hpp"
#include "galactic_lan_match.hpp"
#include "eawr/platform/live_game_lockstep.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/core/work_counters.hpp"
#include "eawr/platform/save_agreement_log.hpp"
#include "eawr/net/galactic_adapter.hpp"
#include "eawr/net/galactic_checkpoint_transfer.hpp"
#include "eawr/net/gns_transport.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "eawr/sim/galactic/fleet_intelligence.hpp"

#include "eawr/campaign/debug_console_live.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "eawr/campaign/synthetic.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/campaign_battle_view.hpp"
#include "eawr/platform/tactical_feed.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/hero_tray.hpp"
#include "eawr/presentation/audio/gift_notifications.hpp"
#include "eawr/presentation/ui/net_perf.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "../../apps/viewer/src/galactic/battle_seat_view.hpp"
#include "../../apps/viewer/src/galactic/galactic_reveal.hpp"
#include "../../apps/viewer/src/galactic/live_battle_dialog_view.hpp"
#include "../../src/platform/galactic/save_names.hpp"

#include <algorithm>
#include <cstdio>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <system_error>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

// GCMP-03 (#4359): two LiveGameSessions with their own simulation threads, joined by the real LockstepSession through
// GalacticLanMatch (the galaxy adapter and the desync monitor included). Local orders are untimed seat inputs, ticks run
// only on the agreed frontier (also while paused), and both peers keep equal per-tick digests at 1/2/4/8 workers.
namespace {

using galactic_test::expect;
namespace net = eawr::net;
namespace galactic = eawr::sim::galactic;
namespace math = eawr::sim::math;
namespace viewer = eawr::presentation::godot_backend;
using eawr::platform::LiveGameOrder;
using eawr::platform::LiveGameSession;
using namespace std::chrono_literals;

template <class T> T require(eawr::core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
    return std::move(result).value();
}

galactic::GalacticSetup versus_setup(const std::uint32_t players = 3, const std::uint32_t human_sides = 2) {
    eawr::campaign::SyntheticCampaign campaign;
    campaign.name = "net-galactic-live-versus";
    campaign.galaxy.seed = 31;
    campaign.galaxy.planets = 24;
    campaign.galaxy.players = players;
    campaign.galaxy.human_sides = human_sides;
    campaign.galaxy.fleets_per_player = 2;
    campaign.galaxy.members_per_fleet = 3;
    campaign.galaxy.debug_commands = true;
    campaign.fiscal_cycle_seconds = math::Fixed::from_decimal("2.5").value();
    return require(eawr::campaign::build_synthetic_campaign(campaign));
}
// The recorded seat-control policy (WGS-P01..P04): a leaving human is replaced by its AI fallback seat.
galactic::GalacticSetup policy_setup() {
    auto setup = versus_setup();
    setup.seats.push_back({{4}, 1, eawr::sim::SeatKind::ai, 0, false, 0});
    setup.seats.push_back({{5}, 2, eawr::sim::SeatKind::ai, 0, false, 0});
    setup.seat_control.emplace();
    setup.seat_control->teams.push_back({1, {1}, false});
    setup.seat_control->teams.push_back({2, {2}, false});
    for (std::uint32_t player = 1; player <= 3; ++player)
        setup.seat_control->controllers.push_back({player,
            player <= 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    return setup;
}
std::vector<eawr::sim::SeatId> human_seats(const galactic::GalacticSetup& setup) {
    std::vector<eawr::sim::SeatId> seats;
    for (const auto& seat : setup.seats) if (seat.kind == eawr::sim::SeatKind::human) seats.push_back(seat.seat_id);
    std::sort(seats.begin(), seats.end());
    return seats;
}

template <class Predicate> bool until(const Predicate& predicate, const std::chrono::milliseconds limit = 30s) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

// Thread-safe in-memory streams: each live session polls its own end from its simulation thread.
class Pipes {
public:
    explicit Pipes(const std::uint32_t count) : inbox_(count), open_(count, true), links_(count, std::vector<bool>(count, true)) {}
    struct HeldPair {
        net::PeerIndex from{}, to{};
        net::GalacticRecoveryStage stage{};
        bool blocked{}, enabled{true};
        std::deque<net::Received> frames;
    };
    struct Delivery {
        net::PeerIndex from{}, to{};
        std::uint8_t kind{};
        std::uint64_t tick{};
    };
    std::size_t defer(net::PeerIndex from, net::PeerIndex to, net::GalacticRecoveryStage stage) {
        const std::lock_guard lock(mutex);
        held.push_back({from, to, stage, false, true, {}});
        return held.size() - 1;
    }
    void release(std::size_t index) {
        const std::lock_guard lock(mutex);
        auto& pair = held.at(index);
        while (!pair.frames.empty()) {
            // Hot join PR S: a tampered sender's held vote is tampered when it is delivered, like a vote that was never held.
            if (tamper_vote_from == pair.from && pair.stage == net::GalacticRecoveryStage::vote && pair.frames.front().frame.size() == 139)
                pair.frames.front().frame[137] ^= 1U;
            inbox_[pair.to].push_back(std::move(pair.frames.front())); pair.frames.pop_front();
        }
        pair.enabled = pair.blocked = false;
    }
    // The latest recovery vote of each peer, as it sent it.
    std::map<net::PeerIndex, std::vector<std::uint8_t>> latest_vote;
    std::mutex mutex;
    std::vector<std::deque<net::Received>> inbox_;
    std::vector<bool> open_;
    // A peer's edge that sits in `connecting` (the host's retained listener) instead of `closed`.
    std::vector<bool> connecting_ = std::vector<bool>(16, false);
    // #11147: a silent peer (no FIN): the links still read open, sends succeed and nothing to or from it arrives.
    std::vector<bool> silent_ = std::vector<bool>(16, false);
    std::vector<std::vector<bool>> links_;
    // Frames (from, to) are lost although the sender's link still reads open: the other end's connection is gone already.
    std::set<std::pair<net::PeerIndex, net::PeerIndex>> swallowed;
    // As the online room's transport does it: a pair that one of its ends closed stays closed, also when the connection is back.
    bool closes_for_good{};
    std::set<std::pair<net::PeerIndex, net::PeerIndex>> closed_for_good;
    [[nodiscard]] bool up(const net::PeerIndex self, const net::PeerIndex peer) const {
        return open_[peer] && links_[self][peer] && !closed_for_good.contains({self, peer}) && !closed_for_good.contains({peer, self});
    }
    [[nodiscard]] bool link_up(const net::PeerIndex self, const net::PeerIndex peer) { const std::lock_guard lock(mutex); return up(self, peer); }
    // The transport names its connections (an online room does): the generation of the pair each peer reads; 0 names none.
    std::vector<std::uint64_t> generation_ = std::vector<std::uint64_t>(16, 0);
    // The connection of `falls_from` (the host, or the guest) to the other one of peers 0 and 1 falls away under its next frame of this
    // kind: the link reads connecting from that send on.
    std::optional<std::uint8_t> falls_under;
    net::PeerIndex falls_from{0};
    // This peer's links refuse its frames of `refused_kind` although they stay open.
    std::optional<net::PeerIndex> refuses_open_from;
    std::uint8_t refused_kind{};
    std::vector<unsigned> drains_sent = std::vector<unsigned>(16, 0); // save barriers each peer joined
    std::optional<net::PeerIndex> drop_on_commit;
    // A peer whose recovery votes reach the others with one sealed-log digest bit flipped.
    std::optional<net::PeerIndex> tamper_vote_from;
    std::vector<HeldPair> held;
    // #8802: the success release of a save barrier from this peer is kept back (target peer, frame) until the test delivers it.
    std::optional<net::PeerIndex> hold_release_from;
    std::deque<std::pair<net::PeerIndex, net::Received>> held_release;
    // Hot join PR S: the votes each peer tried to send (kept back or not), so a test can show who had voted when an attempt ended.
    std::vector<unsigned> votes_sent = std::vector<unsigned>(16, 0);
    // Hot join PR S: refusals sent by this peer are kept back (a slow path for the source's abort notice) until the test delivers them.
    std::optional<net::PeerIndex> hold_refusals_from;
    std::deque<std::pair<net::PeerIndex, net::Received>> held_refusals;
    void release_refusals() {
        const std::lock_guard lock(mutex);
        for (auto& row : held_refusals) inbox_[row.first].push_back(std::move(row.second));
        held_refusals.clear(); hold_refusals_from.reset();
    }
    // Hot join PR B: the returner's replay-progress reports each peer sent (kept or dropped), and a sender whose reports are dropped.
    std::vector<unsigned> progress_sent = std::vector<unsigned>(16, 0);
    std::optional<net::PeerIndex> drop_progress_from;
    // Hot join B: the base announcements to one peer are lost, or all of them wait until the test delivers them.
    std::optional<net::PeerIndex> drop_rebase_to;
    bool hold_rebases{};
    std::deque<std::pair<net::PeerIndex, net::Received>> held_rebases;
    void release_rebases() {
        const std::lock_guard lock(mutex);
        for (auto& row : held_rebases) inbox_[row.first].push_back(std::move(row.second));
        held_rebases.clear(); hold_rebases = false;
    }
    // #11178: send-rate control on every link, and the bounds last set on each (from, to).
    bool rate_control{};
    std::map<std::pair<net::PeerIndex, net::PeerIndex>, std::pair<std::uint32_t, std::uint32_t>> rate_limits;
    // A link is limited for a transfer while its bounds are not the transport's own.
    bool limited(const net::PeerIndex from, const net::PeerIndex to) {
        const std::lock_guard lock(mutex);
        const auto found = rate_limits.find({from, to});
        return found != rate_limits.end() && found->second != std::pair{net::save_send_rate_base, net::save_send_rate_release_max};
    }
    // #10791: this peer's input-delay votes never arrive (it leaves before casting them); how many were lost.
    std::optional<net::PeerIndex> drop_timing_vote_from;
    unsigned dropped_timing_votes{};
    bool trace{};
    std::vector<Delivery> delivered;
    // As TCP and the online room do it: a refused message closes the pair and what was queued on it is gone. Each connection of a pair
    // then has its own identity.
    bool refusal_closes{};
    std::map<std::pair<net::PeerIndex, net::PeerIndex>, std::uint64_t> pair_connection;
    void close_pair(const net::PeerIndex a, const net::PeerIndex b) {
        links_[a][b] = links_[b][a] = false;
        std::erase_if(inbox_[a], [&](const auto& row) { return row.from == b; });
        std::erase_if(inbox_[b], [&](const auto& row) { return row.from == a; });
    }
    void reopen_pair(const net::PeerIndex a, const net::PeerIndex b) {
        close_pair(a, b); ++pair_connection[{std::min(a, b), std::max(a, b)}];
        links_[a][b] = links_[b][a] = true;
    }
};
class PipeTransport final : public net::MessageTransport {
public:
    PipeTransport(Pipes& pipes, const net::PeerIndex self) : pipes_(&pipes), self_(self) {}
    eawr::core::Result<void> send(const net::PeerIndex to, const std::span<const std::uint8_t> frame) override {
        const std::lock_guard lock(pipes_->mutex);
        if (pipes_->drop_timing_vote_from == self_ && !frame.empty() && frame.front() == net::timing_ready_kind) {
            ++pipes_->dropped_timing_votes;
            return eawr::core::Result<void>::success();
        }
        if (!frame.empty() && frame.front() == net::checkpoint_drain_kind) ++pipes_->drains_sent[self_];
        if (frame.size() == 139 && frame.front() == net::gc_recovery_proof_kind
            && frame[25] == static_cast<std::uint8_t>(net::GalacticRecoveryStage::vote)) pipes_->latest_vote[self_].assign(frame.begin(), frame.end());
        if (self_ == pipes_->falls_from && self_ < 2 && to == 1 - self_ && !frame.empty() && pipes_->falls_under == frame.front()) {
            pipes_->connecting_[to] = true; pipes_->falls_under.reset();
        }
        if (pipes_->refuses_open_from == self_ && !frame.empty() && frame.front() == pipes_->refused_kind) {
            eawr::core::Diagnostic error;
            error.code = "EAWR-TEST-PIPE-REFUSED";
            error.message = "pipe is open and refuses the frame";
            return eawr::core::Result<void>::failure(std::move(error));
        }
        // As the online room's transport does: a link that is not open takes no frame.
        if (pipes_->connecting_[to]) {
            eawr::core::Diagnostic error;
            error.code = "EAWR-TEST-PIPE-CONNECTING";
            error.message = "pipe is not open";
            return eawr::core::Result<void>::failure(std::move(error));
        }
        if (pipes_->drop_on_commit && frame.size() == 139 && frame.front() == net::gc_recovery_proof_kind
            && frame[25] == static_cast<std::uint8_t>(net::GalacticRecoveryStage::commit)) {
            pipes_->open_[*pipes_->drop_on_commit] = false; pipes_->drop_on_commit.reset();
        }
        if (pipes_->hold_release_from == self_ && frame.size() == 10 && frame.front() == net::checkpoint_release_kind && frame[9] == 1) {
            pipes_->held_release.emplace_back(to, net::Received{self_, std::vector<std::uint8_t>(frame.begin(), frame.end())});
            return eawr::core::Result<void>::success();
        }
        if (frame.size() == 139 && frame.front() == net::gc_recovery_proof_kind
            && frame[25] == static_cast<std::uint8_t>(net::GalacticRecoveryStage::vote) && self_ < pipes_->votes_sent.size()) ++pipes_->votes_sent[self_];
        if (frame.size() == 139 && frame.front() == net::gc_recovery_proof_kind
            && frame[25] == static_cast<std::uint8_t>(net::GalacticRecoveryStage::progress) && self_ < pipes_->progress_sent.size()) {
            ++pipes_->progress_sent[self_];
            if (pipes_->drop_progress_from == self_) return eawr::core::Result<void>::success();
        }
        if (frame.size() == 139 && frame.front() == net::gc_recovery_proof_kind
            && frame[25] == static_cast<std::uint8_t>(net::GalacticRecoveryStage::rebase)) {
            if (pipes_->drop_rebase_to == to) return eawr::core::Result<void>::success();
            if (pipes_->hold_rebases) {
                pipes_->held_rebases.emplace_back(to, net::Received{self_, std::vector<std::uint8_t>(frame.begin(), frame.end())});
                return eawr::core::Result<void>::success();
            }
        }
        if (pipes_->hold_refusals_from == self_ && !frame.empty() && frame.front() == net::gc_recovery_refusal_kind && pipes_->open_[to] && pipes_->links_[self_][to]) {
            pipes_->held_refusals.emplace_back(to, net::Received{self_, std::vector<std::uint8_t>(frame.begin(), frame.end())});
            return eawr::core::Result<void>::success();
        }
        if (!pipes_->up(self_, to)) {
            eawr::core::Diagnostic error;
            error.code = "EAWR-TEST-PIPE-CLOSED";
            error.message = "pipe closed";
            return eawr::core::Result<void>::failure(std::move(error));
        }
        if (pipes_->silent_[self_] || pipes_->silent_[to] || pipes_->swallowed.contains({self_, to})) return eawr::core::Result<void>::success();
        // Delay this entire pair after the selected control; other senders may
        // overtake it at the receiver, while each pair remains FIFO.
        for (auto& pair : pipes_->held) {
            if (!pair.enabled || pair.from != self_ || pair.to != to) continue;
            const bool matches = frame.size() == 139 && frame.front() == net::gc_recovery_proof_kind
                && frame[25] == static_cast<std::uint8_t>(pair.stage);
            if (pair.blocked || matches) {
                pair.blocked = true; pair.frames.push_back({self_, {frame.begin(), frame.end()}});
                return eawr::core::Result<void>::success();
            }
        }
        std::vector<std::uint8_t> delivered(frame.begin(), frame.end());
        // The control frame ends with the sealed-log digest and one removal byte.
        if (pipes_->tamper_vote_from == self_ && frame.size() == 139 && frame.front() == net::gc_recovery_proof_kind
            && frame[25] == static_cast<std::uint8_t>(net::GalacticRecoveryStage::vote)) delivered[frame.size() - 2] ^= 1U;
        pipes_->inbox_[to].push_back({self_, std::move(delivered)});
        return eawr::core::Result<void>::success();
    }
    std::optional<net::Received> poll() override {
        const std::lock_guard lock(pipes_->mutex);
        auto& inbox = pipes_->inbox_[self_];
        if (inbox.empty()) return std::nullopt;
        auto received = std::move(inbox.front());
        inbox.pop_front();
        if (pipes_->trace && !received.frame.empty()) {
            std::uint64_t tick{};
            if (received.frame.front() == net::sealed_batch_kind) {
                const auto batch = net::decode_batch(received.frame);
                if (batch) tick = batch.value().tick;
            }
            pipes_->delivered.push_back({received.from, self_, received.frame.front(), tick});
        }
        return received;
    }
    net::LinkState link(const net::PeerIndex peer) const override {
        const std::lock_guard lock(pipes_->mutex);
        if (pipes_->connecting_[peer]) return net::LinkState::connecting;
        return pipes_->up(self_, peer) ? net::LinkState::open : net::LinkState::closed;
    }
    std::uint64_t edge_identity(const net::PeerIndex peer) const override {
        if (link(peer) != net::LinkState::open) return 0;
        const std::lock_guard lock(pipes_->mutex);
        if (pipes_->refusal_closes) return pipes_->pair_connection[{std::min(self_, peer), std::max(self_, peer)}] + 1;
        return pipes_->generation_[self_];
    }
    void fail_repair(const net::PeerIndex peer, unsigned) override {
        const std::lock_guard lock(pipes_->mutex);
        if (pipes_->refusal_closes) pipes_->close_pair(self_, peer);
    }
    net::PeerIndex self() const override { return self_; }
    std::uint32_t peer_count() const override { return static_cast<std::uint32_t>(pipes_->inbox_.size()); }
    // #11178: with `rate_control` the pipes act as a transport that can pace a link, as an online room's does.
    std::optional<net::LinkStats> link_stats(const net::PeerIndex) const override {
        const std::lock_guard lock(pipes_->mutex);
        if (!pipes_->rate_control) return std::nullopt;
        net::LinkStats stats; stats.last_rtt = stats.smoothed_rtt = std::chrono::milliseconds(7); stats.sample_count = 1;
        return stats;
    }
    net::SendRateReport set_send_rate_limits(const net::PeerIndex to, const std::uint32_t min_bps, const std::uint32_t max_bps) override {
        const std::lock_guard lock(pipes_->mutex);
        if (!pipes_->rate_control) return {};
        pipes_->rate_limits[{self_, to}] = {min_bps, max_bps};
        net::SendRateReport report; report.controlled = true; report.ping_ms = 7; report.before = report.after = min_bps;
        return report;
    }
private:
    Pipes* pipes_;
    net::PeerIndex self_;
};

// #8449: a battle with two or more human seats stays at tick zero until each seat has reported its battle view. These headless
// peers have no viewer, so the run loops report for every seat that has a row, once per conflict, as a viewer would.
template <class Lives>
void report_battles_ready(const Lives& lives, const std::vector<eawr::sim::SeatId>& humans, std::vector<eawr::sim::EntityId>& sent) {
    sent.resize(lives.size());
    for (std::size_t peer = 0; peer < lives.size(); ++peer) {
        if (!lives[peer]) continue;
        const auto frame = lives[peer]->frame();
        if (!frame.conflict || !frame.battle_join || sent[peer] == frame.conflict->id) continue;
        const auto view = eawr::viewer::galactic::battle_seat_view(frame, humans[peer]);
        if (!view.enter || !view.commandable) continue;
        if (auto order = eawr::platform::battle_ready_order(frame, humans[peer], frame.conflict->id)) {
            lives[peer]->submit(std::move(*order));
            sent[peer] = frame.conflict->id;
        }
    }
}

// #9635: the gate of a conflict stays open while the fighters' reports are held back, so a test can act inside the window in which an
// uninvolved seat still chooses; `send_ready_reports` then sends every report that is due, the way the run loops would.
template <class Group>
void hold_ready_reports(Group& group, const eawr::sim::EntityId conflict) { group.ready_sent.assign(group.lives.size(), conflict); }
template <class Group>
void send_ready_reports(Group& group, const eawr::sim::EntityId conflict) {
    for (std::size_t peer = 0; peer < group.lives.size(); ++peer)
        if (auto order = eawr::platform::battle_ready_order(group.lives[peer]->frame(), group.humans[peer], conflict))
            group.lives[peer]->submit(std::move(*order));
}

// #6198: a run that stops short under load says why, once per fixture: the demanded tick, how long the wait took, and each peer's
// completed tick, failure and match view. The caller's assertion names only the step that needed the ticks.
template <class Lives, class Matches>
void explain_stopped_run(const Lives& lives, const Matches& matches, const std::uint64_t wanted, const std::chrono::steady_clock::time_point began, bool& explained) {
    if (std::exchange(explained, true)) return;
    std::string text = "run_to(" + std::to_string(wanted) + ") stopped after "
        + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()) + " ms";
    for (std::size_t peer = 0; peer < lives.size(); ++peer) {
        text += "\n  peer " + std::to_string(peer) + ":";
        if (!lives[peer]) { text += " not started"; continue; }
        const auto failure = lives[peer]->failure();
        const auto view = matches[peer]->view();
        text += " tick " + std::to_string(lives[peer]->completed_tick())
            + ", failure " + (failure ? failure->code + " '" + failure->message + "'" : std::string("none"))
            + ", match tick " + std::to_string(view.completed_tick) + " phase " + std::to_string(static_cast<int>(view.phase))
            + " reason " + std::to_string(static_cast<int>(view.reason)) + " code '" + view.diagnostic_code + "' message '" + view.message + "' waits for [";
        for (const auto other : view.waiting_for) text += " " + std::to_string(other);
        text += " ]";
    }
    std::cerr << text << std::endl;
}

// Two peers over one setup. Transports and matches are declared first: they must outlive the live sessions.
struct Pair {
    Pair(galactic::GalacticSetup initial, const std::array<std::size_t, 2> workers,
        const LiveGameSession::Pacing pacing = LiveGameSession::Pacing::driven,
        const std::uint64_t notice_ms = 3000, const std::size_t started = 2,
        const std::uint64_t final_tick_count = net::max_session_ticks,
        const net::GalacticClockPolicy clock_policy = net::GalacticClockPolicy::limited,
        const std::function<void(viewer::GalacticLanOptions&, net::PeerIndex)>& configure = {})
        : setup(std::move(initial)), humans(human_seats(setup)), pipes(2), worker_counts(workers), pacing_(pacing) {
        if (humans.size() != 2) throw std::runtime_error("the fixture needs exactly two human seats");
        viewer::GalacticLanOptions options;
        options.clock_policy = clock_policy;
        options.seats = {{humans[0], true}, {humans[1], true}};
        options.exchange_every = 10;
        options.waiting_notice_ms = notice_ms;
        options.final_tick_count = final_tick_count;
        for (net::PeerIndex peer = 0; peer < 2; ++peer) {
            transports[peer] = std::make_unique<PipeTransport>(pipes, peer);
            auto local_options = options;
            if (configure) configure(local_options, peer);
            matches[peer] = std::make_unique<viewer::GalacticLanMatch>(*transports[peer], std::move(local_options));
        }
        for (net::PeerIndex peer = 0; peer < started; ++peer) start(peer);
    }
    ~Pair() {
        for (auto& live : lives) if (live) live->stop();
    }
    void start(const net::PeerIndex peer, const std::function<void(LiveGameSession::Options&)>& tweak = {}) {
        LiveGameSession::Options options;
        options.workers = worker_counts[peer];
        options.pacing = pacing_;
        options.step_driver = matches[peer]->driver();
        if (tweak) tweak(options);
        lives[peer] = require(LiveGameSession::start(setup, std::move(options)));
    }
    void order(const net::PeerIndex peer, galactic::CommandPayload payload) {
        lives[peer]->submit(LiveGameOrder{humans[peer], std::move(payload), {}});
    }
    // One atomic hand-over to the session thread: the payloads are drained together, so the lockstep core stamps them in the same
    // sealed batch (same agreed tick, in this order). Separate order() calls give no such guarantee: the session thread polls
    // every ~2 ms and, under load, can drain and seal between two calls, which lands the second order on a later tick.
    void order_together(const net::PeerIndex peer, std::vector<galactic::CommandPayload> payloads) {
        std::vector<LiveGameOrder> batch;
        batch.reserve(payloads.size());
        for (auto& payload : payloads) batch.push_back(LiveGameOrder{humans[peer], std::move(payload), {}});
        lives[peer]->submit_batch(std::move(batch));
    }
    // Driven pacing: both peers target `tick` and must reach it.
    bool run_to(const std::uint64_t tick) {
        const auto began = std::chrono::steady_clock::now();
        bool reached = true;
        auto cursor = lives[0]->completed_tick();
        do {
            cursor = std::min<std::uint64_t>(tick, cursor + 20);
            report_battles_ready(lives, humans, ready_sent);
            for (auto& live : lives) live->advance_to(cursor);
            for (auto& live : lives) reached = live->wait_for(cursor, 30s) && reached;
        } while (cursor < tick && reached && !lives[0]->failure() && !lives[1]->failure());
        reached = reached && !lives[0]->failure() && !lives[1]->failure();
        if (!reached) explain_stopped_run(lives, matches, tick, began, run_explained);
        return reached;
    }
    bool run_explained{};
    std::vector<eawr::sim::EntityId> ready_sent;
    [[nodiscard]] math::Fixed speed(const net::PeerIndex peer) const {
        return lives[peer]->frame().latest->clock().strategic_speed;
    }
    [[nodiscard]] std::uint32_t pause(const net::PeerIndex peer) const {
        return static_cast<std::uint32_t>(lives[peer]->frame().latest->clock().pause_depth);
    }
    [[nodiscard]] std::uint64_t galaxy_frame(const net::PeerIndex peer) const {
        return static_cast<std::uint64_t>(lives[peer]->frame().latest->clock().galactic_frame);
    }

    galactic::GalacticSetup setup;
    std::vector<eawr::sim::SeatId> humans;
    Pipes pipes;
    std::array<std::size_t, 2> worker_counts;
    LiveGameSession::Pacing pacing_;
    std::array<std::unique_ptr<PipeTransport>, 2> transports;
    std::array<std::unique_ptr<viewer::GalacticLanMatch>, 2> matches;
    std::array<std::unique_ptr<LiveGameSession>, 2> lives;
};

// The host of the pair is gone: the guest's match freezes with its choices, and this one plays on without the host.
bool guest_continues_alone(Pair& pair) {
    const bool offered = until([&] { return pair.matches[1]->view().rejoin.can_continue_alone; });
    expect(offered, "a guest that lost the host may continue alone");
    pair.matches[1]->continue_alone();
    return offered;
}

// The no-transport oracle: the same stamped commands, including the agreed LAN clock history.
std::vector<std::string> reference(const galactic::GalacticSetup& setup, std::vector<galactic::GameCommand> commands,
    const std::uint64_t ticks) {
    std::sort(commands.begin(), commands.end(), [](const auto& left, const auto& right) { return left.key < right.key; });
    auto game = require(eawr::campaign::GameSession::create(setup));
    const eawr::platform::ThreadWorkerAdapter executor(1);
    net::GalacticAdapterOptions options;
    options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter adapter(game, executor, options);
    std::vector<std::string> hashes;
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        std::vector<net::SeatInput> inputs;
        for (const auto& command : commands) if (command.key.tick == tick) {
            const eawr::sim::SeatCommandKey key{tick, command.key.seat, command.key.sequence};
            inputs.push_back({key, require(net::encode_galactic_input(key, command.payload))});
        }
        require(adapter.install(inputs));
        hashes.push_back(require(adapter.step()).state_sha256);
    }
    return hashes;
}

const math::Fixed double_speed = math::Fixed::from_raw(2 * math::Fixed::scale);

void agreed_commands_and_digests(const std::array<std::size_t, 2> workers) {
    const std::string label = "workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
    Pair pair(versus_setup(), workers);
    const auto planets = pair.setup.planets.size();
    expect(pair.run_to(20), label + "both peers reach tick 20 on the agreed frontier");
    // Orders from both seats, and a pause that only the agreed stream can deliver to both.
    pair.order(0, galactic::DebugSetPlanetOwner{pair.setup.planets[3 % planets].id, 1});
    pair.order(1, galactic::DebugSetPlanetOwner{pair.setup.planets[7 % planets].id, 2});
    pair.order(0, galactic::PauseGalaxy{});
    pair.order(1, galactic::DebugSetFleetOrbit{pair.setup.fleets[1].id, pair.setup.planets[11 % planets].id});
    expect(pair.run_to(40), label + "ticks keep running while the galaxy is paused");
    expect(pair.pause(0) > 0 && pair.pause(1) > 0, label + "the agreed pause reached both peers");
    std::array<std::uint64_t, 2> clock_events{}, pause_revisions{};
    for (std::size_t peer = 0; peer < 2; ++peer) {
        const auto& match = pair.matches[peer];
        expect(match->view().clock_actor == pair.humans[0] && match->view().clock_action == "paused" && match->view().clock_paused,
            label + "the HUD pause receipt names the actual human issuer");
        pause_revisions[peer] = match->pause_notice_revision();
        expect(pause_revisions[peer] > 0, label + "the agreed pause publishes the child notice revision");
        clock_events[peer] = match->clock_events();
        expect(clock_events[peer] >= 1, label + "the lock-free clock event count moved with the agreed pause (#5355)");
    }
    const auto frozen = pair.galaxy_frame(0);
    expect(pair.run_to(50), label + "the paused session still ticks");
    expect(pair.galaxy_frame(0) == frozen && pair.galaxy_frame(1) == frozen, label + "the paused galaxy frame does not move");
    for (std::size_t peer = 0; peer < 2; ++peer)
        expect(pair.matches[peer]->pause_notice_revision() == pause_revisions[peer],
            label + "ordinary paused ticks do not invalidate the notice cache");
    pair.order(0, galactic::ResumeGalaxy{});
    pair.order(1, galactic::SetSpeed{false, double_speed});
    expect(pair.run_to(80), label + "resume and speed change are agreed commands");
    expect(pair.pause(0) == 0 && pair.pause(1) == 0, label + "the agreed resume reached both peers");
    for (std::size_t peer = 0; peer < 2; ++peer) {
        expect(!pair.matches[peer]->view().clock_paused, label + "HUD observes the agreed resume");
        expect(pair.matches[peer]->pause_notice_revision() > pause_revisions[peer],
            label + "the agreed resume invalidates the paused notice");
    }
    // Both events are counted, but which of the two orders (resume from seat 0, speed from seat 1) executes last depends
    // on the ticks they were stamped for, so the last action is either one; the peers must agree on it (#6640).
    for (std::size_t peer = 0; peer < 2; ++peer) {
        const auto& action = pair.matches[peer]->view().clock_action;
        expect(pair.matches[peer]->clock_events() >= clock_events[peer] + 2
            && (action == "resumed" || action == "set the galactic speed to 2x"),
            label + "the resume and the speed change each move the clock event count (#5355): peer " + std::to_string(peer)
            + " events " + std::to_string(clock_events[peer]) + " -> " + std::to_string(pair.matches[peer]->clock_events())
            + ", last action '" + action + "' at tick " + std::to_string(pair.matches[peer]->view().clock_change_tick));
    }
    expect(pair.matches[0]->view().clock_action == pair.matches[1]->view().clock_action
        && pair.matches[0]->view().clock_change_tick == pair.matches[1]->view().clock_change_tick,
        label + "both peers show the same last clock action");
    expect(pair.speed(0) == double_speed && pair.speed(1) == double_speed, label + "the agreed speed change reached both peers");
    expect(pair.galaxy_frame(0) > frozen && pair.galaxy_frame(0) == pair.galaxy_frame(1), label + "the galaxy runs again, equally");
    for (auto& live : pair.lives) live->stop();
    expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), label + "no failure");
    expect(pair.lives[0]->rejected_orders().empty() && pair.lives[1]->rejected_orders().empty(), label + "no refused order");
    const auto first = pair.lives[0]->tick_hashes();
    const auto second = pair.lives[1]->tick_hashes();
    expect(first.size() == 80 && second.size() == 80, label + "each peer completed exactly the demanded ticks");
    expect(first == second, label + "equal per-tick digests on both peers");
    // The executed stream, replayed without any network, reproduces the digests: nothing was stamped or stepped outside it.
    expect(reference(pair.setup, pair.lives[0]->record().commands, first.size()) == first, label + "the unnetworked replay agrees");
    const auto commands = pair.lives[0]->record().commands;
    const auto peer_commands = pair.lives[1]->record().commands;
    bool same = commands.size() == peer_commands.size() && !commands.empty();
    for (std::size_t index = 0; same && index < commands.size(); ++index)
        same = !(commands[index].key < peer_commands[index].key) && !(peer_commands[index].key < commands[index].key)
            && commands[index].payload == peer_commands[index].payload;
    expect(same, label + "both peers executed the same commands in the same order");
}

// #10793: the owner's chain in a two-player galactic session: the console's tech steps up to 6. The sixth level is refused on
// both peers and the campaign runs on, with equal hashes at different worker counts.
void console_tech_past_maximum() {
    auto setup = versus_setup(2);
    const auto f = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    setup.player_economy = galactic::PlayerEconomySetup{{{1, f(0), f(100), 1, 5}, {2, f(0), f(100), 1, 5}}};
    setup.production = galactic::ProductionSetup{5, {{1, true, false, true, f(50), f(0), {}, {}, {}, {}},
        {2, true, false, true, f(50), f(0), {}, {}, {}, {}}}, {}, {}, {}};
    setup.rules.maximum_fleet_movement_distance = f(10000);
    setup.rules.fiscal_cycle_frames = 3;
    setup.fleet_control = galactic::FleetControlSetup{{}, {{1000, false, true, false}, {1001, false, true, false}, {1002, false, true, false}}, {}};
    setup.fiscal = galactic::FiscalSetup{f(2500), {{1, true, f(1)}, {2, true, f(1)}}, {}};
    for (const auto& planet : setup.planets) {
        setup.fiscal->planets.push_back({planet.id, f(10)});
        galactic::PlanetProduction production; production.planet = planet.id;
        production.target_owner = 1; production.starbase_owner = 1; production.ground_occupier = 1;
        setup.production->planets.push_back(production);
    }
    const auto humans = human_seats(setup);
    auto first = require(eawr::campaign::GameSession::create(setup));
    auto second = require(eawr::campaign::GameSession::create(setup));
    expect(bool(eawr::campaign::bind_debug_console_verbs(first, {})), "#10793: the first peer binds the verbs");
    expect(bool(eawr::campaign::bind_debug_console_verbs(second, {})), "#10793: the second peer binds the verbs");
    const eawr::platform::ThreadWorkerAdapter a_executor(1), b_executor(8);
    net::GalacticSessionAdapter a(first, a_executor), b(second, b_executor);
    for (std::uint64_t tick = 0; tick < 40; ++tick) {
        std::vector<net::SeatInput> inputs;
        if (tick % 5 == 0 && tick < 25) {
            const eawr::sim::SeatCommandKey key{tick, humans[1], tick / 5 + 1};
            const auto command = galactic::encode_debug_verb(galactic::DebugTechArgs{2, static_cast<std::int64_t>(tick / 5) + 2});
            inputs.push_back({key, require(net::encode_galactic_input(key, command))});
        }
        expect(bool(a.install(inputs)) && bool(b.install(inputs)), "#10793: both peers admit the agreed inputs");
        const auto one = require(a.step()).state_sha256;
        const auto two = require(b.step()).state_sha256;
        expect(one == two, "#10793: equal hashes on both peers at tick " + std::to_string(tick));
    }
    for (const auto* game : {&first, &second}) {
        const auto account = game->galaxy().snapshot()->player_economy()->players[1];
        expect(account.current_tech == 5 && account.maximum_tech == 5, "#10793: tech stops at the supported maximum");
    }
}

void raid_commands_and_digests() {
    for (const bool refused : {false, true}) {
        auto setup = raid_test::setup();
        if (refused) setup.movement->raid->rules.max_limited = 0;
        Pair pair(setup, {1, 2});
        pair.order(0, galactic::MoveFleet{10, {1, 2}, {}, true});
        expect(pair.run_to(32), "raid and refused-raid peers reach the agreed frontier");
        for (auto& live : pair.lives) live->stop();
        const auto first = pair.lives[0]->tick_hashes(), second = pair.lives[1]->tick_hashes();
        expect(first.size() == 32 && first == second, "raid/refusal holds equal per-tick digests on both peers");
        for (const auto& live : pair.lives) {
            expect(!live->failure() && live->rejected_orders().empty(), "raid input travels through the ordinary agreed inbox");
            const auto snapshot = live->frame().latest;
            const auto& fleet = snapshot->fleets().front();
            expect(fleet.raid_destination == (refused ? std::optional<galactic::PlanetId>{} : std::optional<galactic::PlanetId>{2}),
                "only an accepted raid records its destination on each peer");
            expect(fleet.orbit == (refused ? 1U : 2U), "deterministic raid qualification controls actual arrival");
            const auto commands = live->record().commands;
            expect(commands.size() == 1 && std::get<galactic::MoveFleet>(commands.front().payload).raid,
                "both accepted and refused raid orders are recorded with the canonical raid bit");
        }
        expect(reference(pair.setup, pair.lives[0]->record().commands, first.size()) == first,
            "raid/refusal command stream reproduces without the network");
    }
}

// #7757: a campaign of two human players. Seat 2 has a corruptor over a planet of player 1; the first choice there authors a space
// mission (a map and a script), which only a single-player campaign may take (WGCH-08).
galactic::GalacticSetup two_seat_corruption_setup() {
    using Corruption = galactic::corruption_fixture::Type;
    auto setup = ability_fixture::base_setup();
    auto& host = *setup.ability_host;
    host.multiplayer = true; // the campaign plan sets it for a multiplayer campaign
    host.profiles[0].has_market = false; host.profiles[0].corruption = galactic::CorruptionAbilityProfile{"ACT", true};
    host.activated_corruption_abilities = {"ACT"};
    setup.economy_corruption->planets[0].corruption = Corruption::none;
    auto& control = ability_fixture::add_control(setup); control.types = {{1000, 0, false, false}};
    setup.census->types.push_back({3000, {}, 0});
    for (const auto& planet : setup.planets) {
        galactic::ControlPlanet row; row.planet = planet.id; row.type = 3000; row.retains_residual = true; row.surface_accessible = true;
        row.ground_base = {planet.owner, 1}; row.starbase = {planet.owner, 1}; control.planets.push_back(row);
        galactic::CorruptionPlanet choices; choices.planet = planet.id; choices.type = 3000; choices.retains_influence = true;
        auto& mission = choices.slots[0];
        mission.type = Corruption::piracy; mission.price = ability_fixture::whole(100);
        mission.mode = 2; mission.map = "AUTHORED"; mission.script = "PLOT";
        host.corruption_planets.push_back(choices);
    }
    for (const auto player : ability_fixture::all_players) { galactic::CorruptionPlayer row; row.player = player; host.corruption_players.push_back(row); }
    auto& observer = ability_fixture::add_observer(setup, 1, {1000, 3000});
    observer.human_observers = {1, 2}; observer.solo_reference_human = 0;
    galactic_test::mark_multiplayer(setup);
    return setup;
}

// #7757, WGCH-08: in a two-seat campaign one human corrupts a planet. The choice takes the direct route although it authors a
// mission, only the acting seat sees the menu, and both peers (and a run without the network) stay equal on every tick.
void corruption_is_direct_and_agreed(const std::array<std::size_t, 2> workers) {
    const std::string label = "corruption, workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
    std::array<std::atomic<unsigned>, 2> missions{}; // how often a peer was asked to build the mission battle
    Pair pair(two_seat_corruption_setup(), workers, LiveGameSession::Pacing::driven, 3000, 0);
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
        services->configure = [&missions, peer](eawr::campaign::GameSession& game) {
            game.set_corruption_mission_service([&missions, peer](const auto&, const auto&, const auto&, auto) {
                ++missions[peer];
                return eawr::core::Result<std::optional<eawr::campaign::RecordedAdmission>>::success({});
            });
            return eawr::core::Result<void>::success();
        };
        pair.start(peer, [&](LiveGameSession::Options& options) { options.services = services; });
    }
    const auto target = pair.setup.planets[0].id;
    const auto view = [&](const net::PeerIndex peer, const std::size_t seat) { return pair.lives[peer]->frame(pair.humans[seat]).latest; };
    pair.order(1, galactic::PrepareGalacticAbility{pair.setup.fleets[1].members[0].id, target, galactic::AbilityKind::corruption});
    expect(pair.run_to(20), label + "both peers run the preparation");
    std::optional<galactic::PreparedAbility> chosen;
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto other = view(peer, 0), acting = view(peer, 1);
        expect(!other->corruption_menu(), label + "the other seat gets no corruption menu");
        const auto* menu = acting->corruption_menu();
        const bool open = menu && menu->player == 2 && menu->planet == target && menu->choices.size() == 1 && menu->choices[0].live_prepared;
        expect(open, label + "the acting seat gets its menu with the one choice");
        if (open) chosen = *menu->choices[0].live_prepared;
    }
    if (!chosen) return;
    pair.order(1, galactic::ExecutePreparedAbility{*chosen});
    expect(pair.run_to(40), label + "both peers run the choice");
    const auto transition = [&](const net::PeerIndex peer) -> std::optional<galactic::LiveCorruptionTransition> {
        const auto shown = view(peer, 1);
        for (const auto& row : shown->corruption_transitions()) if (row.planet == target) return row;
        return std::nullopt;
    };
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto row = transition(peer);
        expect(row && row->transition.active() && row->transition.target == galactic::corruption_fixture::Type::piracy,
            label + "the corruption runs on its timer");
        expect(!view(peer, 1)->corruption_menu(), label + "the menu closes with the choice");
    }
    expect(pair.run_to(240), label + "both peers run past the end of the corruption");
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto row = transition(peer);
        expect(row && !row->transition.active() && row->transition.current == galactic::corruption_fixture::Type::piracy,
            label + "the planet is corrupted");
        expect(missions[peer] == 0 && !pair.lives[peer]->frame().pending_conflict, label + "no mission battle is asked for");
    }
    for (auto& live : pair.lives) live->stop();
    for (const auto& live : pair.lives) {
        // The list also carries notes: the choice consumes the corruptor, whose return is reported there.
        const auto notes = live->rejected_orders();
        expect(!live->failure() && std::all_of(notes.begin(), notes.end(), [](const auto& note) { return note.severity == eawr::core::Severity::info; }),
            label + "nothing was refused");
        expect(live->record().commands.size() == 2, label + "both orders ran (" + std::to_string(live->record().commands.size()) + ")");
    }
    const auto first = pair.lives[0]->tick_hashes(), second = pair.lives[1]->tick_hashes();
    expect(first.size() == 240 && first == second, label + "equal per-tick digests on both peers");
    expect(reference(pair.setup, pair.lives[0]->record().commands, first.size()) == first, label + "the unnetworked replay agrees");
}

// #8956: orders while the galaxy is paused in a room of two human sides (versus). With the policy the room now carries
// (PausePolicy::admit_all) a fleet order given during a pause is admitted on both peers, set at the agreed tick and equal on
// every peer at every worker mix; with the retail policy (a versus game made before the rule) the same order is refused the same way
// on both. Invasion from orbit stays refused (pause_policy_tests); the order is a plain fleet move.
void paused_orders_commands_and_digests(const std::array<std::size_t, 2> workers) {
    std::array<std::vector<std::string>, 2> digests; // [admit]: the digests differ only if the order changed the galaxy
    for (const bool admit : {false, true}) {
        const std::string label = std::string("paused orders ") + (admit ? "admitted" : "refused") + ", workers "
            + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
        auto setup = raid_test::setup();
        setup.fleet_control->pause = admit ? galactic::PausePolicy::admit_all() : galactic::PausePolicy{};
        Pair pair(setup, workers);
        expect(pair.run_to(10), label + "both peers reach tick 10");
        pair.order(0, galactic::PauseGalaxy{});
        expect(pair.run_to(20), label + "the pause is agreed");
        expect(pair.pause(0) > 0 && pair.pause(1) > 0, label + "the agreed pause reached both peers");
        pair.order(0, galactic::MoveFleet{10, {1, 2}, {}, false});
        expect(pair.run_to(30), label + "the order is agreed while paused");
        pair.order(0, galactic::ResumeGalaxy{});
        expect(pair.run_to(60), label + "the agreed resume runs the paused order");
        for (auto& live : pair.lives) live->stop();
        const auto first = pair.lives[0]->tick_hashes(), second = pair.lives[1]->tick_hashes();
        expect(first.size() == 60 && first == second, label + "equal per-tick digests on both peers");
        for (const auto& live : pair.lives) expect(!live->failure(), label + "no session failure");
        expect(reference(pair.setup, pair.lives[0]->record().commands, first.size()) == first,
            label + "the command stream reproduces without the network");
        digests[admit ? 1 : 0] = first;
    }
    // The retail refusal leaves the galaxy as if no order was given; the admitted order moves the fleet, so the digests part.
    expect(digests[0] != digests[1], "the admitted paused order changes the galaxy, the refused one does not");
}

void real_time_follows_the_agreed_clock() {
    Pair pair(versus_setup(), {2, 2}, LiveGameSession::Pacing::real_time);
    pair.order(1, galactic::SetSpeed{false, double_speed}); // A separate seat budget from pause/resume.
    pair.order(1, galactic::DebugSetPlanetOwner{pair.setup.planets[2].id, 2});
    const bool reached = until([&] { return pair.lives[0]->completed_tick() >= 90 && pair.lives[1]->completed_tick() >= 90; });
    expect(reached, "real-time lockstep peers run on the shared cadence");
    // legacy #7472: the network view's tick length is the pacer's: the agreed 2x here, the nominal 30 Hz while paused.
    const auto tick_length = [&](const double expected) {
        return until([&] { return std::all_of(pair.matches.begin(), pair.matches.end(), [&](const auto& match) {
            return std::abs(match->view().net_tick_ms - expected) < 0.01; }); });
    };
    expect(tick_length(1000.0 / 60.0), "the network view reports the agreed 2x tick length");
    pair.order(0, galactic::PauseGalaxy{});
    const auto paused = until([&] { return pair.pause(0) > 0 && pair.pause(1) > 0; });
    expect(paused, "a pause is agreed while real-time ticks keep flowing");
    expect(tick_length(1000.0 / 30.0), "a paused session's network view reports the nominal tick length");
    const auto tick = pair.lives[0]->completed_tick();
    expect(until([&] { return pair.lives[0]->completed_tick() > tick + 6 && pair.lives[1]->completed_tick() > tick + 6; }),
        "a paused real-time lockstep session keeps its cadence");
    pair.order(0, galactic::ResumeGalaxy{});
    expect(until([&] { return pair.pause(0) == 0 && pair.pause(1) == 0; }), "the agreed resume runs while paused");
    for (auto& live : pair.lives) live->stop();
    expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), "real-time run has no failure");
    const auto first = pair.lives[0]->tick_hashes();
    const auto second = pair.lives[1]->tick_hashes();
    const auto common = std::min(first.size(), second.size());
    expect(common >= 90 && std::equal(first.begin(), first.begin() + static_cast<std::ptrdiff_t>(common), second.begin()),
        "real-time peers hold equal digests");
    expect(pair.speed(0) == double_speed && pair.speed(1) == double_speed, "the speed set by one seat applies to both");
}

void refusals_never_stamp_locally() {
    Pair pair(versus_setup(), {1, 1});
    expect(pair.run_to(5), "refusal fixture runs");
    auto& live = *pair.lives[0];
    live.submit(LiveGameOrder{pair.humans[0], galactic::PauseGalaxy{}, std::uint64_t{50}}); // timed
    live.submit(LiveGameOrder{pair.humans[1], galactic::PauseGalaxy{}, {}});                // another seat's order
    live.submit(galactic::GameCommand{{6, pair.humans[0], 1}, galactic::PauseGalaxy{}});        // pre-stamped command
    expect(until([&] { return live.rejected_orders().size() >= 3; }), "every local-stamp path is refused");
    for (const auto& error : live.rejected_orders()) expect(error.code == "EAWR-PLATFORM-0600", "refusal code");
    expect(pair.run_to(30), "refusals do not disturb the match");
    expect(pair.pause(0) == 0 && pair.pause(1) == 0, "none of the refused pauses executed");
    expect(pair.lives[1]->rejected_orders().empty(), "the other peer saw no refusal");
}

void views_connect_wait_and_run() {
    Pair pair(versus_setup(), {2, 2}, LiveGameSession::Pacing::driven, 40, 1);
    pair.lives[0]->advance_to(10);
    expect(until([&] { return pair.matches[0]->view().phase == viewer::GalacticLanPhase::connecting; }, 5s),
        "alone, the first peer is connecting");
    std::this_thread::sleep_for(100ms);
    expect(pair.lives[0]->completed_tick() == 0 && pair.matches[0]->view().phase == viewer::GalacticLanPhase::connecting,
        "no tick runs without the other peer");
    expect(!viewer::galactic_lan_gameplay_enabled(pair.matches[0]->view()), "no gameplay input before the other peer joins");
    pair.start(1);
    expect(pair.run_to(10), "the second peer joins and both run");
    expect(until([&] { return pair.matches[0]->view().phase == viewer::GalacticLanPhase::running
        && pair.matches[1]->view().phase == viewer::GalacticLanPhase::running; }, 5s), "both views are running");
    // The second peer stops at tick 10; the first one wants more and waits on it.
    pair.lives[0]->advance_to(60);
    expect(until([&] { return pair.matches[0]->view().phase == viewer::GalacticLanPhase::waiting_for_peer; }, 10s),
        "the frontier waiting on a peer is a view state");
    const auto waiting = pair.matches[0]->view();
    expect(waiting.waiting_for == std::vector<net::PeerIndex>{1} && viewer::galactic_lan_gameplay_enabled(waiting),
        "the view names the peer it waits on and still takes input");
    pair.lives[1]->advance_to(60);
    expect(pair.run_to(60), "the wait ends when the peer continues");
    expect(until([&] { return pair.matches[0]->view().phase == viewer::GalacticLanPhase::running; }, 5s), "back to running");
}

// Co-op campaign network diagnostics: an injected peer wait (the second peer stops at tick 10, the first wants more)
// logs stall-start and stall-end with the waiting peer and the duration, and fills the view's overlay data, which the
// viewer turns into the same report and 5 s summary line as a skirmish. Diagnostics only: no tick or digest changes.
void netdiag_reports_waits() {
    std::mutex log_mutex;
    std::vector<std::string> lines;
    const auto logged = [&](const std::string_view event) {
        const std::lock_guard lock(log_mutex);
        return std::any_of(lines.begin(), lines.end(), [&](const std::string& line) {
            return line.find(std::string("event=") + std::string(event)) != std::string::npos;
        });
    };
    std::atomic<bool> route_gone{false};   // the transport's route disappears (the link closed) while flagged
    Pair pair(versus_setup(), {2, 2}, LiveGameSession::Pacing::driven, 3000, 2, net::max_session_ticks,
        net::GalacticClockPolicy::limited, [&](viewer::GalacticLanOptions& options, const net::PeerIndex peer) {
            if (peer != 0) return;
            options.slow_step_ms = 0; // #10791: every completed tick writes its slow-step line, so the line is seen here
            options.link_route = [&route_gone](net::PeerIndex) {
                return route_gone.load() ? eawr::presentation::ui::NetRouteInfo{}
                    : eawr::presentation::ui::NetRouteInfo{eawr::presentation::ui::NetRoute::relay_cloudflare, true};
            };
            options.diagnostic_sink = [&](const std::string_view line) {
                const std::lock_guard lock(log_mutex);
                lines.emplace_back(line);
            };
        });
    expect(pair.run_to(10), "both peers run to tick 10");
    {
        const std::lock_guard lock(log_mutex);
        const auto slow = std::find_if(lines.begin(), lines.end(), [](const std::string& line) {
            return line.find("event=slow-step") != std::string::npos; });
        expect(slow != lines.end() && slow->find(" ms=") != std::string::npos && slow->find(" cpu=") != std::string::npos
            && slow->find(" phases=") != std::string::npos, "a slow step names its time, CPU share and phases");
    }
    // The second peer stays at tick 10 while the first wants more.
    pair.lives[0]->advance_to(60);
    expect(until([&] { return logged("stall-start"); }, 15s), "a wait of a second or more logs stall-start");
    {
        const std::lock_guard lock(log_mutex);
        const auto start = std::find_if(lines.begin(), lines.end(), [](const std::string& line) {
            return line.find("event=stall-start") != std::string::npos; });
        expect(start != lines.end() && start->find("seat=0") != std::string::npos
            && start->find("peer=1") != std::string::npos && start->find("reason=lockstep-wait") != std::string::npos
            && start->find("missing=1,") != std::string::npos, "stall-start names the waiting peer and the missing peers");
    }
    const bool wait_in_view = until([&] {
        const auto view = pair.matches[0]->view();
        return view.net_stall.waiting && view.net_stall.wait_peer == 1 && view.net_stall.wait_ms >= 1000;
    }, 5s);
    expect(wait_in_view, "the view reports the running wait, its peer and its length");
    const auto waiting = pair.matches[0]->view();
    expect(waiting.net_seat == 0 && waiting.net_peers.size() == 1 && waiting.net_peers[0].peer == 1,
        "the view carries one link row per remote peer");
    expect(!waiting.net_peers.empty() && waiting.net_peers[0].route == eawr::presentation::ui::NetRoute::relay_cloudflare
        && waiting.net_peers[0].route_lossy, "the view carries the transport's route, its relay provider and the degraded flag");
    expect(logged("route"), "the route is logged once it is known");
    expect(logged("route-degraded"), "the degraded route is logged when the transport flags it");
    expect(waiting.net_stall.longest_ms_10s >= 1000, "the ledger keeps the longest wait for the overlay");
    namespace ui = eawr::presentation::ui;
    ui::NetPerfReport report;
    report.seat = waiting.net_seat; report.peers = waiting.net_peers; report.stall = waiting.net_stall;
    const std::string summary = ui::net_summary_line(report);
    expect(summary.find("verdict=network") != std::string::npos && summary.find("wait_peer=1") != std::string::npos,
        "the summary line blames the network and names the peer: " + summary);
    expect(summary.find("1:route=relay-cloudflare,degraded,") != std::string::npos, "the summary line names each peer's route: " + summary);
    expect(ui::net_route_hint(report).starts_with("Network route degraded (relay cloudflare, "), "the overlay hint names the relay: " + ui::net_route_hint(report));
    // Let the wait outlast the one-per-second line spacing, then resume the peer.
    std::this_thread::sleep_for(1200ms);
    pair.lives[1]->advance_to(60);
    expect(pair.run_to(60), "the wait ends when the peer continues");
    expect(until([&] { return logged("stall-end"); }, 15s), "the end of the wait logs stall-end");
    {
        const std::lock_guard lock(log_mutex);
        const auto end = std::find_if(lines.begin(), lines.end(), [](const std::string& line) {
            return line.find("event=stall-end") != std::string::npos; });
        expect(end != lines.end() && end->find("peer=1") != std::string::npos
            && end->find("duration_ms=") != std::string::npos && end->find("start_tick=") != std::string::npos,
            "stall-end names the peer and the duration");
        const auto degraded = std::find_if(lines.begin(), lines.end(), [](const std::string& line) {
            return line.find("event=route-degraded") != std::string::npos; });
        expect(degraded != lines.end() && degraded->find("reason=relay (cloudflare)") != std::string::npos,
            "the log names the relay as 'relay (cloudflare)'");
    }
    // The flagged peer's route disappears: the log says it recovered instead of staying silent.
    route_gone = true;
    pair.lives[0]->advance_to(80);
    pair.lives[1]->advance_to(80);
    expect(pair.run_to(80), "both peers run on after the route is gone");
    expect(until([&] { return logged("route-recovered"); }, 15s), "a flagged peer whose route is gone logs route-recovered");
}

// GCMP-04: an invasion acceptance crosses the same agreed input stream as other seat commands.
// A stale offer is refused by execution on both peers, never dropped at the local adapter.
void invasion_accept_is_agreed(const std::array<std::size_t, 2> workers) {
    Pair pair(versus_setup(), workers);
    expect(pair.run_to(5), "invasion acceptance fixture runs");
    const galactic::CommandPayload accept = galactic::InvasionAccept{900};
    pair.order(0, accept);
    expect(pair.run_to(30), "a stale invasion acceptance does not disturb lockstep");
    for (auto& live : pair.lives) live->stop();
    for (const auto& live : pair.lives) {
        const auto rejected = live->rejected_orders();
        expect(rejected.size() == 1 && rejected.front().message == "invasion offer is no longer available",
            "each peer refuses the stale offer at execution");
        const auto record = live->record();
        expect(record.commands.size() == 1 && record.commands.front().payload == accept
            && record.commands.front().key.seat == pair.humans[0],
            "each peer journals the typed invasion acceptance");
    }
    const auto first = pair.lives[0]->tick_hashes();
    expect(first == pair.lives[1]->tick_hashes(), "invasion acceptance keeps both peers byte-equal");
    expect(reference(pair.setup, pair.lives[0]->record().commands, first.size()) == first,
        "the agreed invasion acceptance replays identically");
}

// The match chat's side of a departure, through the driver: a request frame from a seated peer is stamped and shown by the
// host; after that peer's committed departure the driver marks the seat departed, so the same peer's request is refused and
// never relayed. Fails if the driver's chat_departed call is removed.
bool chat_spoken(const viewer::GalacticLanMatch& match, const net::PeerIndex sender, const std::string& text) {
    const auto hub = match.chat_hub();
    const auto snapshot = hub ? hub->snapshot() : nullptr;
    if (!snapshot) return false;
    return std::any_of(snapshot->lines.begin(), snapshot->lines.end(), [&](const auto& line) {
        return !line.system && line.sender == sender && line.text == text;
    });
}
void chat_request_from(Pipes& pipes, const net::PeerIndex from, const net::PeerIndex to, const std::string& text) {
    std::vector<std::uint8_t> frame{net::match_chat_request_kind, 0, static_cast<std::uint8_t>(text.size()), 0};
    frame.insert(frame.end(), text.begin(), text.end());
    const std::lock_guard lock(pipes.mutex);
    pipes.inbox_[to].push_back({from, std::move(frame)});
}

void departure_continues_alone() {
    Pair pair(policy_setup(), {1, 4});
    expect(pair.run_to(20), "departure fixture runs");
    expect(until([&] { return pair.matches[0]->chat_hub() != nullptr; }, 10s), "the host's driver started the match chat");
    chat_request_from(pair.pipes, 1, 0, "before the leave");
    expect(until([&] { return chat_spoken(*pair.matches[0], 1, "before the leave"); }, 10s),
        "a request from a seated peer is stamped and shown by the host");
    pair.order(1, galactic::SeatLeave{});
    // The leaver's pacer stops once its seat departed, so only the survivor is held to the target.
    for (auto& live : pair.lives) live->advance_to(32);
    expect(pair.lives[0]->wait_for(32, 30s), "the leave executes at an agreed tick and the survivor goes on");
    expect(until([&] { return pair.matches[1]->view().phase == viewer::GalacticLanPhase::ended; }, 5s)
        && pair.matches[1]->view().reason == viewer::GalacticLanReason::local_left, "the leaver ends with local_left");
    expect(until([&] { return pair.matches[0]->view().phase == viewer::GalacticLanPhase::departed; }, 5s),
        "the survivor is in the departed state");
    const auto view = pair.matches[0]->view();
    expect(view.departed.size() == 1 && view.departed[0] == pair.humans[1], "the departed seat is named");
    expect(viewer::galactic_lan_gameplay_enabled(view), "the survivor keeps playing");
    // #6013: the leaver's edge goes back to `connecting` while the host keeps listening; the departure must stay "departed",
    // or the clock controls stay disabled for good.
    { const std::lock_guard lock(pair.pipes.mutex); pair.pipes.connecting_[1] = true; }
    pair.lives[0]->advance_to(50);
    expect(pair.lives[0]->wait_for(50, 30s), "the survivor runs while the leaver's edge is connecting");
    expect(pair.matches[0]->view().phase == viewer::GalacticLanPhase::departed
        && viewer::galactic_lan_gameplay_enabled(pair.matches[0]->view()),
        "a departed seat's connecting edge does not turn the match back into connecting");
    // The committed departure reached the chat: the same peer's request is refused (counted) and never shown or relayed.
    const auto refused_before = pair.matches[0]->chat_hub()->snapshot()->refused_frames;
    chat_request_from(pair.pipes, 1, 0, "after the leave");
    pair.lives[0]->advance_to(60);
    expect(pair.lives[0]->wait_for(60, 30s), "the survivor runs on with the departed peer's request queued");
    expect(until([&] { return pair.matches[0]->chat_hub()->snapshot()->refused_frames > refused_before; }, 10s),
        "the driver marked the seat departed: its chat request is refused");
    expect(!chat_spoken(*pair.matches[0], 1, "after the leave"), "a departed seat's request is not shown by the host");
    expect(chat_spoken(*pair.matches[0], 1, "before the leave"), "what the seat said before it left stays");
    pair.order(1, galactic::PauseGalaxy{});
    expect(until([&] { return !pair.lives[1]->rejected_orders().empty(); }, 5s),
        "orders after local_left reach rejected_orders");
    const auto rejected = pair.lives[1]->rejected_orders();
    expect(rejected.size() == 1 && rejected.front().code == "EAWR-PLATFORM-0600"
        && rejected.front().message.find("ended") != std::string::npos, "departure rejection explains the ended match");
    pair.lives[0]->advance_to(70);
    expect(pair.lives[0]->wait_for(70, 30s) && !pair.lives[0]->failure(), "the survivor continues alone");
    expect(view.message.find("Seat " + std::to_string(pair.humans[1].value)) != std::string::npos
        && view.message.find("agreed tick") != std::string::npos
        && view.message.find("continue playing or quit") != std::string::npos,
        "the survivor diagnostic identifies the departure and continuation policy");
    const auto snapshot = pair.lives[0]->frame().latest;
    expect(snapshot->seat_control() && snapshot->seat_control()->control.controllers[1].kind == galactic::FactionControl::ai,
        "D5: the published galaxy uses the departed opponent's configured AI fallback");
    expect(std::any_of(snapshot->seats().begin(), snapshot->seats().end(), [](const auto& seat) {
        return seat.player == 2 && seat.kind == eawr::sim::SeatKind::ai && seat.active;
    }), "the published fallback AI issuer is active");
    pair.order(0, galactic::SeatRejoin{});
    expect(until([&] { return !pair.lives[0]->rejected_orders().empty(); }, 5s), "a local rejoin intent is refused");
    const auto rejoin_refusals = pair.lives[0]->rejected_orders();
    expect(!rejoin_refusals.empty() && rejoin_refusals.front().code == net::session_errors::admission
        && rejoin_refusals.front().message.find("not a player command") != std::string::npos,
        "the refusal explains why Galactic rejoin is unavailable");
    pair.lives[0]->advance_to(80);
    expect(pair.lives[0]->wait_for(80, 30s) && !pair.lives[0]->failure(), "a refused rejoin leaves the campaign running");
    pair.order(0, galactic::SeatLeave{});
    pair.lives[0]->advance_to(96);
    expect(until([&] { return pair.matches[0]->view().reason == viewer::GalacticLanReason::local_left; }, 5s),
        "the remaining versus human can choose to quit after playing against the fallback");
    for (auto& live : pair.lives) live->stop();
    const auto first = pair.lives[0]->tick_hashes();
    const auto second = pair.lives[1]->tick_hashes();
    expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), "both voluntary departures finish without failure");
    expect(first.size() >= second.size() && std::equal(second.begin(), second.end(), first.begin()),
        "live peers have equal digests through the opponent's agreed departure tick");
    const auto first_commands = pair.lives[0]->record().commands;
    const auto second_commands = pair.lives[1]->record().commands;
    const auto leave = [&](const auto& command) {
        return command.key.seat == pair.humans[1] && std::holds_alternative<galactic::SeatLeave>(command.payload);
    };
    const auto first_leave = std::find_if(first_commands.begin(), first_commands.end(), leave);
    const auto second_leave = std::find_if(second_commands.begin(), second_commands.end(), leave);
    expect(first_leave != first_commands.end() && second_leave != second_commands.end()
        && first_leave->key == second_leave->key && second.size() == first_leave->key.tick + 1
        && view.message.find("agreed tick " + std::to_string(first_leave->key.tick) + ".") != std::string::npos,
        "live replay stamps and the view diagnostic name the same applied departure tick");
}

void closed_link_applies_fallback() {
    Pair pair(policy_setup(), {2, 8});
    expect(pair.run_to(20), "closed-link fixture runs");
    pair.lives[1]->stop();
    {
        const std::lock_guard lock(pair.pipes.mutex);
        pair.pipes.open_[1] = false;
    }
    pair.lives[0]->advance_to(70);
    expect(pair.lives[0]->wait_for(70, 30s) && !pair.lives[0]->failure(), "the survivor agrees a disconnect and continues");
    expect(pair.matches[0]->view().phase == viewer::GalacticLanPhase::departed
        && pair.matches[0]->view().message.find("departed at agreed tick") != std::string::npos
        && pair.matches[0]->view().message.find("Rejoin is disabled") == std::string::npos,
        "a closed link publishes departed and a departure diagnostic that no longer claims rejoin is disabled");
    const auto snapshot = pair.lives[0]->frame().latest;
    expect(snapshot->seat_control() && snapshot->seat_control()->control.controllers[1].kind == galactic::FactionControl::ai,
        "an agreed disconnect activates the configured AI fallback");
    expect(std::any_of(snapshot->seats().begin(), snapshot->seats().end(), [&](const auto& seat) {
        return seat.seat_id == pair.humans[1] && !seat.active;
    }), "the disconnected human stays inactive");
}

void install_observer(galactic::GalacticSetup& setup, const std::uint32_t human_sides = 2) {
    auto& observer = setup.observer.emplace();
    for (std::uint32_t player = 1; player <= human_sides; ++player) observer.human_observers.push_back(player);
    for (const auto& player : setup.players) {
        galactic::ObserverPlayer facts; facts.player = player.player_id; facts.ai = player.player_id > human_sides;
        facts.minimum_visible_base_level = 100; observer.players.push_back(facts);
    }
    for (const auto& planet : setup.planets) {
        galactic::ObserverPlanet facts; facts.planet = planet.id;
        facts.allegiance = facts.target_owner = facts.current_owner = facts.current_controller = planet.owner;
        observer.planets.push_back(facts);
    }
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
        if (std::none_of(observer.types.begin(), observer.types.end(), [&](const auto& row) { return row.type == member.type; }))
            observer.types.push_back({member.type});
    std::sort(observer.types.begin(), observer.types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    std::vector<galactic::ObserverHome> homes;
    for (const auto player : observer.human_observers) {
        const auto home = std::find_if(setup.planets.begin(), setup.planets.end(), [&](const auto& row) { return row.owner == player; });
        homes.push_back({player, home == setup.planets.end() ? std::nullopt : std::optional(home->id)});
    }
    require(galactic::initialize_campaign_observers(setup, homes));
}

void private_views_and_digests(const std::array<std::size_t, 2> workers) {
    auto initial = versus_setup(); install_observer(initial);
    Pair pair(initial, workers);
    for (const auto peer : {0U, 1U}) {
        const auto frame = pair.lives[peer]->frame(pair.humans[peer]);
        const auto player = peer + 1;
        expect(frame.latest && frame.latest->view_player() == player, "agreed live peer publishes its own human observer");
        std::vector<galactic::FleetDisplayVisibility> sight;
        for (const auto& row : frame.latest->observations()) {
            expect(row.player == player, "private live frame excludes other players' observer rows");
            sight.push_back({row.planet, row.discovered});
        }
        const auto fleets = galactic::observed_fleets(*frame.latest, player, {}, 0, sight);
        expect(!fleets.presence.empty(), "private fixture exposes the requesting human's fleet");
        for (const auto& row : fleets.presence) expect(row.owner == player, "other human's secret force stays out of tick-zero publication");
    }
    expect(pair.run_to(16), "private live peers advance the agreed frontier");
    for (const auto& live : pair.lives) {
        for (const auto seat : pair.humans) {
            const auto view = live->frame(seat);
            expect(view.latest && view.previous && view.latest->completed_tick() == view.session_tick,
                "observer snapshot and published session tick describe one completed frontier");
            expect(view.previous->completed_tick() <= view.latest->completed_tick(),
                "observer previous snapshot never comes from a later frontier");
        }
    }
    for (auto& live : pair.lives) live->stop();
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "different live view players have equal per-tick digests");
    expect(require(galactic::write_replay(pair.lives[0]->record())) == require(galactic::write_replay(pair.lives[1]->record())),
        "different live view players produce identical replay bytes");
}

// #10794: one peer draws its publication revealed. That view is its own: the other peer's view, both peers' truth
// publications, the per-tick digests (1 and 4 workers) and the replay bytes are those of a game without any reveal.
void reveal_stays_on_one_screen() {
    auto initial = versus_setup(); install_observer(initial);
    Pair pair(initial, {1, 4});
    expect(pair.run_to(16), "reveal: both peers advance");
    const auto discovered = [](const galactic::GalacticSnapshot& view) {
        std::size_t count = 0;
        for (const auto& row : view.observations()) count += row.discovered ? 1 : 0;
        return count;
    };
    const auto host = pair.lives[0]->frame(pair.humans[0]).latest;
    const auto joined = pair.lives[1]->frame(pair.humans[1]).latest;
    const auto host_before = discovered(*host), joined_before = discovered(*joined);
    const auto revealed = eawr::viewer::galactic::reveal_snapshot(host);
    expect(discovered(*revealed) == initial.planets.size() && host_before < initial.planets.size(),
        "reveal: the revealing peer's view has every planet discovered");
    expect(discovered(*host) == host_before && discovered(*joined) == joined_before
            && discovered(*pair.lives[1]->frame(pair.humans[1]).latest) == joined_before,
        "reveal: the publications and the other peer's view keep their own discovery");
    expect(pair.run_to(40), "reveal: both peers keep advancing");
    for (auto& live : pair.lives) live->stop();
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "reveal: equal per-tick digests at 1 and 4 workers");
    expect(require(galactic::write_replay(pair.lives[0]->record())) == require(galactic::write_replay(pair.lives[1]->record())),
        "reveal: identical replay bytes");
}

galactic::GalacticSetup multiplayer_child_setup(const std::uint32_t players = 3, const std::uint32_t human_sides = 2) {
    auto setup = versus_setup(players, human_sides);
    install_observer(setup, human_sides);
    setup.victory.emplace();
    auto& context = setup.victory->context;
    context.multiplayer = true;
    context.types.push_back({"FixturePlanet", 1});
    for (const auto& player : setup.players) {
        galactic::VictoryPlayer row;
        row.player = player.player_id; row.faction = "Faction" + std::to_string(player.player_id);
        row.playable = true; row.human = player.player_id <= human_sides; row.ai = !row.human;
        context.players.push_back(std::move(row));
        for (const auto& other : setup.players)
            context.relations.push_back({player.player_id, other.player_id, player.player_id == other.player_id});
    }
    for (const auto& planet : setup.planets)
        context.planets.push_back({planet.id, 1, planet.owner, planet.owner, planet.owner, false});
    // #9636 follow-up: Begin stages a battle with the forces that are at the conflict planet and drops a fleet that is alive
    // elsewhere. The child fixture's conflict is at the first planet between sides 1 and 2, so the fleet each of them fights
    // with (child_services picks the first of their fleets) is in orbit there, as a real conflict has it.
    for (const std::uint32_t owner : {1U, 2U}) {
        const auto fleet = std::find_if(setup.fleets.begin(), setup.fleets.end(), [owner](const auto& row) { return row.owner == owner; });
        if (fleet != setup.fleets.end()) fleet->orbit = setup.planets.front().id;
    }
    return setup;
}

eawr::sim::tactical::TacticalContent child_content(const eawr::campaign::ConflictRecord& entry) {
    namespace tactical = eawr::sim::tactical;
    const auto whole = [](std::int64_t value) { return math::Fixed::from_integer(value).value(); };
    tactical::TacticalContent content;
    // Without damage rules the legacy durability contract records projectile events but applies no shot damage.
    content.durability.damage.emplace();
    content.durability.damage->shield_recharge_frames = 90;
    for (const auto& force : entry.forces) {
        if (std::any_of(content.durability.profiles.begin(), content.durability.profiles.end(),
            [&](const auto& row) { return row.type_id == force.type; })) continue;
        tactical::DurabilityProfile hull; hull.type_id = force.type; hull.max_hull = whole(100);
        content.durability.profiles.push_back(hull);
        content.victory.relevant_types.push_back(force.type);
        tactical::CombatProfile combat;
        combat.type_id = force.type; combat.category_bits = 1;
        // No autonomous ship scan: this fixture settles only after the authenticated Attack order.
        combat.max_attack_distance = whole(0);
        combat.collision = tactical::CollisionBox{{whole(-5), whole(-5), whole(-5)}, {whole(5), whole(5), whole(5)}};
        tactical::WeaponProfile gun;
        gun.range = whole(1000); gun.cone_width = whole(360); gun.cone_height = whole(180);
        tactical::ShotProfile shot; shot.damage = whole(1000); shot.speed = whole(100); shot.max_travel = whole(1000);
        gun.shot = shot; combat.weapons.push_back(gun);
        content.combat.profiles.push_back(std::move(combat));
        content.sensors.push_back({force.type, whole(1000)});
    }
    const auto by_type = [](const auto& a, const auto& b) { return a.type_id < b.type_id; };
    std::sort(content.durability.profiles.begin(), content.durability.profiles.end(), by_type);
    std::sort(content.combat.profiles.begin(), content.combat.profiles.end(), by_type);
    std::sort(content.sensors.begin(), content.sensors.end(), by_type);
    std::sort(content.victory.relevant_types.begin(), content.victory.relevant_types.end());
    content.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    content.victory.contenders = {1, 2}; content.victory.controlled_players = {1, 2}; content.victory.humans = {1, 2};
    content.victory.countdown_frames = 2;
    return content;
}

eawr::campaign::GameSession::VoteProgress child_vote_progress() {
    return [](const auto&, const auto& votes) {
        return eawr::core::Result<std::optional<bool>>::success(votes.size() == 2 ? std::optional(true) : std::nullopt);
    };
}

bool conflict_human(const galactic::GalacticSetup& initial, const eawr::campaign::ConflictRecord& entry,
    const eawr::sim::tactical::PlayerId player) {
    return std::any_of(entry.seats.begin(), entry.seats.end(), [&](const auto& binding) {
        return binding.player == player && std::any_of(initial.seats.begin(), initial.seats.end(), [&](const auto& seat) {
            return seat.seat_id == binding.seat && seat.kind == galactic::SeatKind::human;
        });
    });
}

// Synthetic assets use production session arbitration and the real tactical AI host.
std::shared_ptr<eawr::platform::CampaignServiceConfiguration> child_services(
    const galactic::GalacticSetup& initial, const bool automatic, const bool multiplayer_votes = false,
    const std::uint64_t timeout_ticks = 450, const bool tactical_ai = false, const bool stage_direct = false,
    const bool hero_transports = false, const bool unarmed = false, const bool forfeit_station = false,
    const bool armed_direct = false, const bool second_conflict = false) {
    namespace cp = eawr::campaign;
    namespace tactical = eawr::sim::tactical;
    auto services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
    const auto content = [initial, tactical_ai, stage_direct, unarmed, armed_direct](const cp::ConflictRecord& entry) {
        auto rules = child_content(entry);
        // Keep the directly staged AI-only child alive while its readiness transition is observed.
        if ((stage_direct && !armed_direct) || unarmed) for (auto& profile : rules.combat.profiles) profile.weapons.clear();
        if (tactical_ai) std::erase_if(rules.victory.humans, [&](auto player) {
            return !conflict_human(initial, entry, player);
        });
        return eawr::core::Result<tactical::TacticalContent>::success(std::move(rules));
    };
    services->restore.content = content;
    services->configure = [initial, automatic, multiplayer_votes, timeout_ticks, tactical_ai, content, stage_direct, hero_transports, forfeit_station, second_conflict](cp::GameSession& game) {
        cp::ConflictRecord entry;
        entry.id = game.galaxy().next_entity_id();
        entry.planet = initial.planets.front().id; entry.invader = 1; entry.defender = 2;
        entry.layer = automatic ? cp::BattleLayer::land : cp::BattleLayer::space;
        entry.tactical.content_identity = initial.content_identity; entry.tactical.first_free_entity_id = entry.id + 1;
        entry.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
        for (const auto owner : {1U, 2U}) {
            const auto fleet = std::find_if(initial.fleets.begin(), initial.fleets.end(), [owner](const auto& row) { return row.owner == owner; });
            const auto member = fleet->members.front();
            entry.forces.push_back({member.id, member.type, owner, fleet->id});
            tactical::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = owner;
            unit.position.x = math::Fixed::from_integer(owner == 1 ? -50 : 50).value();
            entry.tactical.units.push_back(unit);
        }
        if (hero_transports) {
            const auto fleet = std::find_if(initial.fleets.begin(), initial.fleets.end(), [](const auto& row) { return row.owner == 1; });
            const auto member = fleet->members[1];
            entry.forces.push_back({member.id, member.type, 1, fleet->id});
            tactical::UnitState second; second.entity_id = member.id; second.type_id = member.type; second.owner = 1;
            entry.tactical.units.push_back(second);
            entry.tactical.first_free_entity_id = entry.id + 3;
            std::size_t n = 0;
            for (auto& unit : entry.tactical.units) if (unit.owner == 1) {
                tactical::CarriedObject rider; rider.entity_id = entry.id + 1 + static_cast<eawr::sim::EntityId>(n);
                rider.type_id = static_cast<tactical::TypeId>(900001 + n);
                rider.parent = unit.entity_id; rider.named_hero = true;
                unit.contained.push_back(rider); ++n;
            }
        }
        if (forfeit_station) {
            // #10517: side 1 holds only its planet starbase (the station stands in for its one force): nothing that can leave.
            const auto mine = std::find_if(entry.forces.begin(), entry.forces.end(), [](const auto& row) { return row.owner == 1; });
            entry.station = mine->id; entry.station_owner = 1; entry.station_level = 1;
            const auto station_id = entry.station;
            game.set_pending_retreat_planner(cp::BattleLayer::space, [station_id](const cp::ConflictRecord& record) {
                cp::PendingRetreatRules rules;
                for (const auto player : {record.invader, record.defender}) {
                    cp::PendingRetreatSide side; side.player = player;
                    for (const auto& force : record.forces)
                        if (cp::pending_retreat_left_behind(record, force, player, false) || cp::pending_retreat_station_of(record, force, player))
                            side.forfeit_assets = true;
                    rules.sides.push_back(side);
                }
                std::sort(rules.sides.begin(), rules.sides.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
                for (const auto& force : record.forces) {
                    if (force.id == station_id) continue; // a station has no locomotion: not a roster member
                    tactical::RetreatActor actor; actor.id = force.id; actor.owner = force.owner; actor.live = true;
                    actor.locomotion = actor.hyperspace = actor.locomotor_allowed = actor.persistent = true;
                    rules.actors.push_back(actor);
                }
                return eawr::core::Result<cp::PendingRetreatRules>::success(std::move(rules));
            });
        }
        std::sort(entry.forces.begin(), entry.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        std::sort(entry.tactical.units.begin(), entry.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
        for (const auto& seat : initial.seats) if (seat.active && (multiplayer_votes || seat.player <= 2))
            entry.seats.push_back({seat.seat_id, seat.player <= 2 ? seat.player : 0});
        game.set_conflict_service([](const auto&, const auto&, auto) {
            return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({});
        }, content, {}, cp::ScriptRequirement::none);
        game.set_vote_progress(child_vote_progress());
        if (multiplayer_votes) {
            auto configured = game.configure_multiplayer_votes(timeout_ticks);
            if (!configured) return configured;
        }
        if (tactical_ai) {
            // The same skirmish player selection and prepared tactical host used by
            // StockSpaceEntry::prepare_ai and the LAN battle path. Only asset data is synthetic.
            auto bind = std::make_shared<cp::GameSession::ChildConfigurator>();
            auto installed = game.set_child_script_services([initial, bind](const cp::ConflictRecord& conflict) {
                eawr::battle::BattleStart start; start.setup = conflict.tactical;
                for (const auto& player : conflict.tactical.players) {
                    eawr::battle::StartPlayer row; row.player = player; row.faction = "Fixture"; row.lobby = true;
                    // A faction with a standby AI binding in the battle's policy is prepared as AI, as the stock entry does.
                    const bool standby = conflict.tactical.controllers && std::any_of(conflict.tactical.controllers->seats.begin(),
                        conflict.tactical.controllers->seats.end(), [&](const auto& binding) {
                            return binding.player == player.player_id && binding.kind == eawr::sim::SeatKind::ai; });
                    row.human = !standby && conflict_human(initial, conflict, player.player_id);
                    start.players.push_back(std::move(row));
                }
                auto setup = eawr::skirmish::ai_setup(start, {}, {});
                for (const auto& force : conflict.forces) if (std::none_of(setup.content.types.begin(), setup.content.types.end(),
                    [&](const auto& row) { return row.type_id == force.type; })) {
                    eawr::script::foc::AiType type; type.type_id = force.type; type.name = "Fixture";
                    type.locomotor = true; type.category_bits = 1; type.unit_ai = true; setup.content.types.push_back(type);
                }
                setup.freestore_module = "GcMpAiFixture.lua";
                setup.player_ai_start_ticks.emplace(2, 20);
                const std::map<std::string, std::string> modules{
                    {"GcMpAiFixture.lua", "function Base_Definitions() ServiceRate=0; UnitServiceRate=0 end\n"
                        "function main() FogOfWar.Reveal_All(PlayerObject) end\n"
                        "function On_Unit_Service(unit) local enemy=Find_Nearest(unit,PlayerObject,false); "
                        "if enemy and not unit.Has_Attack_Target() then unit.Attack_Target(enemy) end end"},
                    {"data/scripts/library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
                auto prepared = eawr::script::foc::prepare_session(setup, modules);
                if (!prepared) return eawr::core::Result<eawr::script::authoritative::ScriptScheduler>::failure(prepared.error());
                *bind = std::move(prepared.value().bind);
                return eawr::core::Result<eawr::script::authoritative::ScriptScheduler>::success(std::move(prepared.value().scripts));
            }, [bind](auto& child) { return (*bind)(child); });
            if (!installed) return installed;
        }
        if (automatic || multiplayer_votes) {
            game.set_auto_resolver([](const auto& conflict, const auto&, const auto&, const auto&) {
                cp::AutoResolveOutcomeApplication outcome;
                outcome.planet = conflict.planet; outcome.planet_type = "FixturePlanet";
                outcome.invader = conflict.invader; outcome.defender = conflict.defender; outcome.land = conflict.layer == cp::BattleLayer::land;
                outcome.result.conflict = conflict.id; outcome.result.winner = conflict.defender;
                for (const auto& force : conflict.forces) outcome.result.forces.push_back({force.id, cp::ForceDisposition::survived});
                return eawr::core::Result<std::optional<cp::AutoResolveOutcomeApplication>>::success(outcome);
            });
            cp::AutoResolveOutcomeServices outcomes;
            outcomes.control = [](auto&, const auto&) { return eawr::core::Result<void>::success(); };
            game.set_auto_resolve_outcome_services(std::move(outcomes));
        }
        if (stage_direct) {
            auto rules = content(entry);
            if (!rules) return eawr::core::Result<void>::failure(rules.error());
            return game.stage_battle(entry, rules.value(), cp::ScriptRequirement::none);
        }
        const cp::Arbitration route{automatic ? cp::ConflictRoute::instant_auto : cp::ConflictRoute::pending_tactical};
        auto queued = game.queue_conflict(entry, route);
        if (!queued || !second_conflict) return queued;
        // #8828 D: a second prompt waits behind the first (the second fleet of each side, the next planet), so one session shows two.
        cp::ConflictRecord next = entry;
        next.id = entry.id + 2; next.planet = initial.planets[1].id;
        next.tactical.first_free_entity_id = next.id + 1;
        next.forces.clear(); next.tactical.units.clear();
        for (const auto owner : {1U, 2U}) {
            std::size_t seen = 0;
            for (const auto& fleet : initial.fleets) {
                if (fleet.owner != owner || ++seen != 2) continue;
                const auto member = fleet.members.front();
                next.forces.push_back({member.id, member.type, owner, fleet.id});
                tactical::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = owner;
                unit.position.x = math::Fixed::from_integer(owner == 1 ? -50 : 50).value();
                next.tactical.units.push_back(unit);
            }
        }
        std::sort(next.forces.begin(), next.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        std::sort(next.tactical.units.begin(), next.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
        return game.queue_conflict(next, route);
    };
    return services;
}

// #10601: 1 against 1 over the live transport. The host's link closes during the battle; the survivor agrees the departure,
// its battle runs on under the controller policy and the host's faction is AI-controlled. That the battle AI then gives the
// orders needs real data (galactic_space_one_on_one_stock): this fixture's script host has no battle AI to hand over.
void multiplayer_host_drops_in_battle() {
    namespace tactical = eawr::sim::tactical;
    auto initial = multiplayer_child_setup(3);
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}, {2, {2}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id <= 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    Pair pair(initial, {1, 4}, LiveGameSession::Pacing::driven, 3000, 0);
    const auto services = child_services(initial, false, true, 450, true);
    const auto configure = [services](auto& options) { options.services = services; };
    pair.start(0, configure); pair.start(1, configure);
    expect(pair.run_to(10), "#10601 the vote is reached");
    const auto pending = pair.lives[1]->frame().pending_conflict;
    expect(bool(pending), "#10601 both humans are asked");
    if (!pending) return;
    const auto conflict = pending->conflict.id;
    pair.order(1, galactic::BattleChoice{conflict, true});
    expect(pair.run_to(20) && pair.lives[1]->frame().battle, "#10601 Fight opens the 1 against 1 battle");
    for (const std::uint32_t peer : {0U, 1U}) pair.order(peer, galactic::BattleViewReady{conflict});
    expect(pair.run_to(30), "#10601 the battle runs with both players");
    pair.lives[0]->stop();
    {
        const std::lock_guard lock(pair.pipes.mutex);
        pair.pipes.open_[0] = false;
    }
    pair.lives[1]->advance_to(100);
    guest_continues_alone(pair);
    expect(pair.lives[1]->wait_for(100, 30s) && !pair.lives[1]->failure(), "#10601 the survivor goes on after the host dropped");
    const auto after = pair.lives[1]->frame();
    expect(after.battle && after.battle->completed_tick() > 30 && after.latest && after.latest->seat_control()
        && after.latest->seat_control()->control.controllers[0].kind == galactic::FactionControl::ai,
        "#10601 the battle runs on and the dropped host's faction is AI-controlled");
    pair.lives[1]->stop();
}

// GCMP-06: production policy over two live owners and the real LockstepSession.
// Every comparison covers the complete per-tick digest stream, including the frozen galaxy.
void multiplayer_arbitration() {
    enum class Case { both_yes, one_no, timeout, refusal, land, ai_begin, ai_resolve, ai_timeout, no_human };
    for (const auto scenario : {Case::both_yes, Case::one_no, Case::timeout, Case::refusal, Case::land, Case::ai_begin, Case::ai_resolve,
            Case::ai_timeout, Case::no_human}) {
        const bool human_ai = scenario == Case::ai_begin || scenario == Case::ai_resolve || scenario == Case::ai_timeout;
        auto initial = multiplayer_child_setup(scenario == Case::no_human ? 4 : 3);
        if (human_ai || scenario == Case::no_human) {
            for (auto& seat : initial.seats) {
                if (seat.seat_id.value == 2) seat.player = human_ai ? 3 : 4;
                else if (seat.seat_id.value == 3) seat.player = human_ai ? 2 : 1;
                else if (seat.seat_id.value == 1 && scenario == Case::no_human) seat.player = 3;
                else if (seat.seat_id.value == 4) seat.player = 2;
            }
            initial.observer->human_observers = human_ai ? std::vector<std::uint32_t>{1, 3} : std::vector<std::uint32_t>{3, 4};
            for (auto& player : initial.observer->players) player.ai = std::find(initial.observer->human_observers.begin(),
                initial.observer->human_observers.end(), player.player) == initial.observer->human_observers.end();
            for (auto& player : initial.victory->context.players) {
                player.human = std::find(initial.observer->human_observers.begin(), initial.observer->human_observers.end(), player.player)
                    != initial.observer->human_observers.end(); player.ai = !player.human;
            }
            initial.seat_control.emplace();
            initial.seat_control->teams = {{1, {1}, false}, {2, {2}, false}};
            for (const auto& player : initial.players) {
                const bool human = std::find(initial.observer->human_observers.begin(), initial.observer->human_observers.end(), player.player_id)
                    != initial.observer->human_observers.end();
                initial.seat_control->controllers.push_back({player.player_id,
                    human ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
            }
        }
        Pair pair(initial, {1, 4}, LiveGameSession::Pacing::driven, 3000, 0);
        const auto services = child_services(initial, scenario == Case::land, true, 450, human_ai);
        const auto configure = [services](auto& options) { options.services = services; };
        pair.start(0, configure); pair.start(1, configure);
        expect(pair.run_to(10), "MP arbitration reaches the pending boundary");
        const bool instant = scenario == Case::land || scenario == Case::no_human;
        if (instant) {
            for (auto& live : pair.lives) expect(!live->frame().pending_conflict && live->frame().auto_resolve_outcome,
                "land and no-human MP conflicts auto-resolve without a vote");
            expect(pair.lives[0]->record().commands.empty(), "instant resolution needs no local choice");
            const auto involved = pair.lives[0]->frame(pair.humans[0]);
            const auto other = pair.lives[1]->frame(pair.humans[1]);
            expect(bool(involved.auto_resolve_outcome) == (scenario == Case::land), "WAR-68 only an involved seat receives the result notice");
            expect(bool(other.auto_resolve_outcome) == (scenario == Case::land), "WAR-68 excludes the uninvolved seat");
            eawr::viewer::galactic::LiveBattleDialogNames names;
            names.planet = [](auto) { return std::string("FixturePlanet"); };
            names.side = [](auto) { return eawr::viewer::galactic::BattleDialogSide{}; };
            const auto notice = eawr::viewer::galactic::live_battle_dialog_view(involved, pair.humans[0], 1, {}, names);
            expect(scenario == Case::land ? notice.phase == eawr::viewer::galactic::BattleDialogPhase::summary && notice.auto_resolved
                : notice.phase == eawr::viewer::galactic::BattleDialogPhase::hidden, "WAR-68 result UI is involved-seat only");
        } else if (human_ai) {
            // Owner update 10-21: a human fighting the AI opens the same Begin / Auto-Resolve vote; only the human side votes.
            const auto pending = pair.lives[0]->frame().pending_conflict;
            expect(pending && pair.lives[1]->frame().pending_conflict && pending->arbitration.route == eawr::campaign::ConflictRoute::vote
                && !pair.lives[0]->frame().battle, "human-versus-AI space opens the session vote on both peers");
            if (!pending) continue;
            const auto conflict = pending->conflict.id;
            const auto frozen = pair.galaxy_frame(0);
            const auto view = pair.lives[0]->frame(pair.humans[0]).pending_conflict;
            expect(view && view->alert && view->alert->visible && view->alert->begin_admitted && view->alert->resolve_admitted
                && !view->alert->waiting_for_opponent && view->alert->timeout_ms == 15000,
                "the lone human side sees the full Begin / Auto-Resolve prompt, not an opponent wait");
            // #8353: the human outside the conflict (player 3, the second live peer) sees the same prompt without buttons:
            // an alert with the same timer that admits no answer, and a passive dialog view that answers nothing.
            const auto bystander_frame = pair.lives[1]->frame(pair.humans[1]);
            const auto uninvolved = bystander_frame.pending_conflict;
            expect(uninvolved && uninvolved->alert && uninvolved->alert->local == 3 && uninvolved->alert->visible
                && uninvolved->alert->timeout_ms == view->alert->timeout_ms && !uninvolved->alert->begin_admitted
                && !uninvolved->alert->resolve_admitted && !uninvolved->alert->timeout_due,
                "a human outside the conflict gets the passive alert: same timer, no answer admitted");
            {
                eawr::viewer::galactic::LiveBattleDialogNames bystander_names;
                bystander_names.planet = [](auto) { return std::string("FixturePlanet"); };
                bystander_names.side = [](auto) { return eawr::viewer::galactic::BattleDialogSide{}; };
                bystander_names.force = [](auto) { return std::string("Fixture"); };
                const auto prompt = eawr::viewer::galactic::live_battle_dialog_view(bystander_frame, pair.humans[1], 3, {}, bystander_names);
                const auto fighter_prompt = eawr::viewer::galactic::live_battle_dialog_view(
                    pair.lives[0]->frame(pair.humans[0]), pair.humans[0], 1, {}, bystander_names);
                expect(prompt.phase == eawr::viewer::galactic::BattleDialogPhase::choice && prompt.passive && !prompt.involved
                    && prompt.conflict == fighter_prompt.conflict && prompt.planet == fighter_prompt.planet
                    && !prompt.choice_ready && !prompt.fight_allowed && !prompt.auto_allowed && !prompt.retreat_allowed
                    && fighter_prompt.fight_allowed && !fighter_prompt.passive,
                    "the third human's client shows the same pending prompt of the fight, view only; the fighting side keeps its buttons");
                expect(eawr::viewer::galactic::pending_battle_radar_planet(bystander_frame, 3) == 0,
                    "the passive prompt adds no radar flash");
            }
            if (scenario == Case::ai_timeout) {
                expect(pair.run_to(452), "session ticks continue through timeout equality");
                expect(pair.lives[0]->frame().pending_conflict != nullptr, "450 elapsed ticks do not fire the strict timeout");
                expect(pair.run_to(460), "agreed timeout defaults the human side to Begin");
                expect(pair.lives[0]->record().commands.empty(), "the AI-fight timeout default needs no peer-local vote");
            } else {
                // The third human tries to answer both ways: neither counts as a vote, the fight still waits for the fighting human.
                pair.order(1, galactic::BattleChoice{conflict, true}); pair.order(1, galactic::BattleChoice{conflict, false});
                expect(pair.run_to(20) && pair.lives[0]->frame().pending_conflict && pair.galaxy_frame(0) == frozen,
                    "the vote holds the campaign clock until the human chooses, whatever the third human sends");
                expect(!pair.lives[1]->rejected_orders().empty(), "the third human's choices are refused");
                pair.order(0, galactic::BattleChoice{conflict, scenario == Case::ai_begin});
                expect(pair.run_to(30), "the single human side's choice settles without waiting for the AI");
            }
            if (scenario == Case::ai_resolve) {
                expect(!pair.lives[0]->frame().battle && !pair.lives[1]->frame().battle && !pair.lives[0]->frame().pending_conflict,
                    "Auto-Resolve against the AI resolves instantly on both peers");
                expect(pair.lives[0]->frame(pair.humans[0]).auto_resolve_outcome && !pair.lives[1]->frame(pair.humans[1]).auto_resolve_outcome,
                    "WAR-68 the involved human gets the result notice, the uninvolved human does not");
                expect(pair.run_to(60) && pair.galaxy_frame(0) > frozen, "the campaign clock resumes after the instant result");
            } else {
                const auto frame = pair.lives[0]->frame();
                expect(frame.battle && pair.lives[1]->frame().battle && frame.conflict && !frame.pending_conflict,
                    "Begin or the timeout default launches the tactical child on both peers");
                // D11 / #9635: the uninvolved human already stays out; it may still join a side until the fighter's view is loaded.
                expect(frame.latest->seat_control() && frame.latest->seat_control()->battle
                    && frame.latest->seat_control()->battle->resolved && !frame.latest->seat_control()->battle->ready_resolved
                    && frame.latest->seat_control()->battle->joins.size() == 1
                    && frame.latest->seat_control()->battle->joins.front().seat == pair.humans[1]
                    && frame.latest->seat_control()->battle->joins.front().side == galactic::BattleJoinSide::stay_out
                    && frame.latest->seat_control()->battle->deadline_tick - frame.latest->seat_control()->battle->started_tick == 450,
                    "D11 the uninvolved human stays out from the start and can still join a side while the gate is open");
                if (frame.conflict) {
                    hold_ready_reports(pair, frame.conflict->id);
                    pair.order(1, galactic::JoinBattleSide{frame.conflict->id, galactic::BattleJoinSide::first});
                    expect(pair.run_to(frame.session_tick + 20), "the join is agreed while the fighter's view still loads");
                    send_ready_reports(pair, frame.conflict->id);
                }
                if (frame.conflict) {
                    const auto feed = pair.lives[0]->battle_feed(frame.conflict->id, pair.humans[0]);
                    const auto inside = pair.galaxy_frame(0);
                    bool ai_attack{};
                    for (std::uint64_t tick = frame.session_tick + 1; tick <= frame.session_tick + 60; ++tick) {
                        expect(pair.run_to(tick), "D10 child AI and return advance through agreed ticks");
                        if (feed) for (const auto& command : feed->record().commands)
                            ai_attack = ai_attack || (command.key.player_id == 2
                                && std::holds_alternative<eawr::sim::tactical::AttackPayload>(command.payload));
                        if (!pair.lives[0]->frame().conflict) break;
                        expect(pair.galaxy_frame(0) == inside, "the campaign clock stays frozen while the child runs");
                    }
                    const auto result = pair.lives[0]->frame();
                    expect(ai_attack, "D10 AI-side freestore issued an actual tactical Attack order");
                    expect(!result.conflict && result.result && result.result->winner == 2,
                        "D10 tactical AI fought and won without peer-local or human AI-side orders");
                }
            }
        } else {
            const auto pending = pair.lives[0]->frame().pending_conflict;
            expect(pending && pending->arbitration.route == eawr::campaign::ConflictRoute::vote, "two-human space conflict opens session vote");
            if (!pending) continue;
            const auto conflict = pending->conflict.id;
            const auto frozen = pair.galaxy_frame(0);
            const auto view = pair.lives[0]->frame(pair.humans[0]).pending_conflict;
            expect(view && view->alert && view->alert->visible && view->alert->timeout_ms == 15000
                && !view->alert->timeout_due, "vote UI reads the injected timer without a local timeout order");
            if (scenario == Case::timeout) {
                expect(pair.run_to(452), "session ticks continue through timeout equality");
                expect(pair.lives[0]->frame().pending_conflict != nullptr, "450 elapsed ticks do not fire the strict timeout");
                expect(pair.run_to(460), "agreed timeout selects Begin");
                expect(pair.lives[0]->record().commands.empty(), "timeout is canonical session progress without peer-local votes");
            } else {
                if (scenario == Case::refusal) pair.order(0, galactic::BattleChoice{conflict + 100, true});
                if (scenario == Case::one_no) {
                    // Owner rule 2026-11-28 (Fight trumps Auto-Resolve): one Auto-Resolve waits for the other human side.
                    pair.order(0, galactic::BattleChoice{conflict, false});
                    expect(pair.run_to(20), "one Auto-Resolve waits for the other side");
                    const auto waiting = pair.lives[0]->frame(pair.humans[0]).pending_conflict;
                    expect(waiting && waiting->alert && waiting->alert->waiting_for_opponent && pair.lives[1]->frame().pending_conflict
                        && !pair.lives[0]->frame().battle && pair.galaxy_frame(0) == frozen,
                        "the voting seat sees the waiting state and the campaign clock stays held");
                    // #8834: the side has answered. Its own later Begin is a refusal with a reason, not a changed vote.
                    pair.order(0, galactic::BattleChoice{conflict, true});
                    expect(pair.run_to(25), "a second choice of the waiting side is agreed by both peers");
                    const auto refused = pair.lives[0]->rejected_orders();
                    expect(std::any_of(refused.begin(), refused.end(), [](const auto& row) {
                        return row.message.find("waiting for the opponent") != std::string::npos; }),
                        "Begin after the same side's Auto-Resolve is refused by name");
                    for (const auto& live : pair.lives)
                        expect(live->frame().pending_conflict && !live->frame().battle && !live->frame().auto_resolve_outcome,
                            "the refused Begin starts no battle and keeps the prompt open on both peers");
                    pair.order(1, galactic::BattleChoice{conflict, false}); // every voting side chose Auto-Resolve
                    expect(pair.run_to(30), "the second Auto-Resolve settles on the agreed frontier");
                    expect(pair.galaxy_frame(0) > frozen, "GCMP-10 regression: strategic time advances past human-versus-human conflict");
                } else {
                    pair.order(0, galactic::BattleChoice{conflict, true});
                    expect(pair.run_to(20), "the first Begin starts the battle at once, without the opponent's vote");
                    expect(pair.lives[0]->frame().battle && pair.lives[1]->frame().battle && !pair.lives[0]->frame().pending_conflict,
                        "one Begin opens the child on both peers while the opponent is silent");
                    // Later choices of a settled conflict are agreed refusals (a duplicate side vote, a late opponent vote).
                    pair.order(0, galactic::BattleChoice{conflict, false});
                    pair.order(1, galactic::BattleChoice{conflict, false});
                    expect(pair.run_to(30), "late votes settle on the agreed frontier");
                }
            }
            if (scenario == Case::one_no) {
                expect(!pair.lives[0]->frame().battle && pair.lives[0]->frame().auto_resolve_outcome,
                    "two Auto-Resolves deterministically auto-resolve");
            } else expect(pair.lives[0]->frame().battle && pair.lives[1]->frame().battle, "a Begin vote or the timeout opens the child on both peers");
            if (scenario == Case::refusal) expect(!pair.lives[0]->rejected_orders().empty(), "stale conflict and duplicate votes are refused");
            if (scenario == Case::both_yes || scenario == Case::timeout) {
                const auto frame = pair.lives[0]->frame();
                const auto feed = pair.lives[0]->battle_feed(conflict, pair.humans[0]);
                expect(frame.conflict && feed, "voted child exposes its authenticated tactical feed");
                if (frame.conflict && feed) {
                    const auto own = std::find_if(frame.conflict->forces.begin(), frame.conflict->forces.end(),
                        [](const auto& row) { return row.owner == 1; })->id;
                    const auto target = std::find_if(frame.conflict->forces.begin(), frame.conflict->forces.end(),
                        [](const auto& row) { return row.owner == 2; })->id;
                    feed->submit({1, {own}, eawr::sim::tactical::AttackPayload{target}, {}});
                    expect(pair.run_to(frame.session_tick + 60), "voted child fights and returns through agreed ticks");
                    expect(!pair.lives[0]->frame().conflict && !pair.lives[1]->frame().conflict
                        && pair.galaxy_frame(0) > frozen && pair.galaxy_frame(0) == pair.galaxy_frame(1),
                        "GCMP-10 regression: strategic clock resumes after the human-versus-human battle");
                }
            }
        }
        for (auto& live : pair.lives) live->stop();
        expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), "arbitration never fails the network session");
        expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "arbitration and refusals have equal digests every tick");
    }
    // A nonstock injected timeout, an already sealed yes vote and its start tick
    // survive direct checkpoint import. Restore must not restart the countdown.
    const auto setup = multiplayer_child_setup();
    const auto services = child_services(setup, false, true, 19);
    auto original = require(eawr::campaign::GameSession::create(setup));
    require(services->configure(original));
    const eawr::platform::ThreadWorkerAdapter single(1), parallel(4);
    for (unsigned tick = 0; tick < 10; ++tick) require(original.step(single));
    const auto conflict = original.pending_conflict()->id;
    // An Auto-Resolve vote is the one that stays pending (a Begin vote would start the battle at once, owner rule 2026-11-28).
    require(original.submit({{10, {1}, 1}, galactic::BattleChoice{conflict, false}}));
    require(original.step(single));
    const auto owner = require(original.save_checkpoint_state());
    const auto recording = original.recording();
    auto restored = require(eawr::campaign::GameSession::from_recording(recording, services->restore.content, {},
        eawr::campaign::ScriptRequirement::none));
    require(restored.load_checkpoint_state(owner));
    expect(original.state_sha256() == restored.state_sha256(), "pending vote checkpoint preserves the exact barrier digest");
    const auto identities = eawr::checkpoint::game_identities(setup);
    const auto saved = require(eawr::checkpoint::save_game_checkpoint(original, identities));
    auto load = services->restore; load.script_requirement = eawr::campaign::ScriptRequirement::none;
    auto imported = require(eawr::checkpoint::load_game_checkpoint(saved, identities, load, parallel));
    expect(imported.session.state_sha256() == original.state_sha256(), "public checkpoint restores the vote policy without a legacy callback");
    for (unsigned tick = 11; tick < 30; ++tick) {
        const auto first = require(original.step(single));
        const auto second = require(restored.step(parallel));
        const auto third = require(imported.session.step(parallel));
        expect(first.state_hash.get() == second.state_hash.get(), "restored vote and nonstock timeout match every tick at 1/4 workers");
        expect(first.state_hash.get() == third.state_hash.get(), "public checkpoint preserves the pending vote deadline at every tick");
    }
    expect(original.battle() && restored.battle(), "restored timeout defaults only the missing side to Begin, and that Begin wins over the recorded Auto-Resolve");
}

// Owner rule 2026-11-28 ("Fight trumps Auto-Resolve") over two live human sides: the first Begin of either side starts the
// battle at once; Auto-Resolve happens only when every voting side chose it; a side that stays silent defaults to Begin at the
// timeout. The click order never changes the outcome, and the two peers (different worker counts: 1 vs 2, 4 vs 8) end on
// equal digests every tick.
// #10517: a side with only a station is offered the prompt Retreat; taking it forfeits the station and ends the conflict for it,
// with the opponent holding the planet. Two live peers (different worker counts), every shared digest equal.
void multiplayer_prompt_forfeit() {
    enum class Other { silent, begin, resolve };
    struct Script { const char* name; Other other; };
    const std::array<Script, 3> scripts{{{"other human silent", Other::silent}, {"other human chose Begin first", Other::begin},
        {"other human chose Auto-Resolve first", Other::resolve}}};
    for (const auto& workers : {std::array<std::size_t, 2>{1, 2}, std::array<std::size_t, 2>{4, 8}}) for (const auto& script : scripts) {
        const auto label = std::string(script.name) + " (workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + "): ";
        auto initial = multiplayer_child_setup(3);
        initial.pending_retreat_allowed = true;
        // Side 1 holds only its station at the planet: its fleet is somewhere else, so nothing of it can depart from there.
        for (auto& fleet : initial.fleets) if (fleet.owner == 1) fleet.orbit = initial.planets.back().id;
        Pair pair(initial, workers, LiveGameSession::Pacing::driven, 3000, 0);
        const auto services = child_services(initial, false, true, 450, false, false, false, false, true);
        const auto configure = [services](auto& options) { options.services = services; };
        pair.start(0, configure); pair.start(1, configure);
        expect(pair.run_to(10), label + "the peers reach the pending vote");
        const auto pending = pair.lives[0]->frame().pending_conflict;
        if (!pending || !pair.lives[1]->frame().pending_conflict) { expect(false, label + "the conflict is pending on both peers"); continue; }
        const auto conflict = pending->conflict.id;
        const auto offered = pair.lives[0]->frame(pair.humans[0]).pending_conflict;
        expect(offered && offered->retreat.offered, label + "the station-only side is offered the Retreat");
        const auto other = pair.lives[1]->frame(pair.humans[1]).pending_conflict;
        expect(other && other->retreat.offered, label + "the other human (a unit of its own) is offered it too");
        if (script.other != Other::silent) {
            pair.order(1, galactic::BattleChoice{conflict, script.other == Other::begin});
            expect(pair.run_to(20), label + "the other human's choice settles");
            expect(pair.lives[0]->frame().pending_conflict && !pair.lives[0]->frame().battle,
                label + "the room's vote still waits for the station-only side");
        }
        const auto frozen = pair.galaxy_frame(0);
        pair.order(0, galactic::PendingBattleRetreat{conflict});
        const bool settled = pair.run_to(40);
        expect(settled, label + "the retreat settles on the agreed frontier");
        if (!settled) for (std::size_t peer = 0; peer < 2; ++peer) {
            const auto failure = pair.lives[peer]->failure();
            std::printf("forfeit %speer %zu failure: %s; rejected orders %zu\n", label.c_str(), peer,
                failure ? failure->message.c_str() : "none", pair.lives[peer]->rejected_orders().size());
        }
        for (std::size_t peer = 0; peer < 2; ++peer) {
            const auto frame = pair.lives[peer]->frame();
            // The prompt retreat loads no battle and publishes no summary (DEV-43), so the frame holds no result; the forfeit's own
            // result (winner, station level, forces) is asserted in galactic_pending_retreat on the same rule.
            expect(!frame.battle && !frame.pending_conflict && !frame.auto_resolve_outcome,
                label + "peer " + std::to_string(peer) + ": no battle, no auto-resolve, the prompt is closed");
            const auto commands = pair.lives[peer]->record().commands;
            expect(std::any_of(commands.begin(), commands.end(), [](const auto& command) {
                return std::holds_alternative<galactic::PendingBattleRetreat>(command.payload);
            }), label + "peer " + std::to_string(peer) + ": the retreat is a recorded agreed command");
        }
        expect(pair.galaxy_frame(0) > frozen, label + "the galaxy continues");
        std::printf("forfeit %sgalaxy frame %llu -> %llu, conflict closed on both peers\n", label.c_str(),
            static_cast<unsigned long long>(frozen), static_cast<unsigned long long>(pair.galaxy_frame(0)));
        for (auto& live : pair.lives) live->stop();
        expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), label + "the forfeit never fails the network session");
        expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), label + "equal digests on both peers every tick");
    }
}

void multiplayer_fight_trumps() {
    enum class Click { a_first, d_first, together };
    struct Script { const char* name; std::optional<bool> a, d; Click click; };
    const std::array<Script, 11> scripts{{
        {"A Begin + D Auto, A first", true, false, Click::a_first},
        {"A Begin + D Auto, D first", true, false, Click::d_first},
        {"A Begin + D Auto, same tick", true, false, Click::together},
        {"D Begin + A Auto, A first", false, true, Click::a_first},
        {"D Begin + A Auto, D first", false, true, Click::d_first},
        {"D Begin + A Auto, same tick", false, true, Click::together},
        {"both Auto, A first", false, false, Click::a_first},
        {"both Auto, D first", false, false, Click::d_first},
        {"both Begin, same tick", true, true, Click::together},
        {"A Auto, D silent until the timeout", false, std::nullopt, Click::a_first},
        {"D Auto, A silent until the timeout", std::nullopt, false, Click::d_first}}};
    for (const auto& workers : {std::array<std::size_t, 2>{1, 2}, std::array<std::size_t, 2>{4, 8}}) {
        for (const auto& script : scripts) {
            const auto label = std::string(script.name) + " (workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + "): ";
            const auto initial = multiplayer_child_setup(3);
            Pair pair(initial, workers, LiveGameSession::Pacing::driven, 3000, 0);
            const auto services = child_services(initial, false, true, 450);
            const auto configure = [services](auto& options) { options.services = services; };
            pair.start(0, configure); pair.start(1, configure);
            expect(pair.run_to(10), label + "the peers reach the pending vote");
            const auto pending = pair.lives[0]->frame().pending_conflict;
            if (!pending || !pair.lives[1]->frame().pending_conflict) { expect(false, label + "the conflict is pending on both peers"); continue; }
            const auto conflict = pending->conflict.id;
            const auto frozen = pair.galaxy_frame(0);
            const std::array<std::optional<bool>, 2> vote{script.a, script.d};
            const bool any_begin = (script.a && *script.a) || (script.d && *script.d);
            const bool silent = !script.a || !script.d;
            const net::PeerIndex first = script.click == Click::d_first ? 1 : 0, second = 1 - first;
            if (vote[first]) pair.order(first, galactic::BattleChoice{conflict, *vote[first]});
            if (script.click != Click::together) {
                expect(pair.run_to(20), label + "the first vote settles on the agreed frontier");
                if (vote[first] && *vote[first]) {
                    expect(pair.lives[0]->frame().battle && pair.lives[1]->frame().battle && !pair.lives[0]->frame().pending_conflict,
                        label + "the first Begin starts the battle at once, before the opponent chose");
                } else {
                    const auto waiting = pair.lives[first]->frame(pair.humans[first]).pending_conflict;
                    expect(pair.lives[0]->frame().pending_conflict && pair.lives[1]->frame().pending_conflict && !pair.lives[0]->frame().battle
                        && pair.galaxy_frame(0) == frozen && waiting && waiting->alert && waiting->alert->waiting_for_opponent,
                        label + "a first Auto-Resolve waits for the opponent with the campaign clock held");
                }
            }
            if (vote[second]) pair.order(second, galactic::BattleChoice{conflict, *vote[second]});
            expect(pair.run_to(30), label + "the votes settle on the agreed frontier");
            if (silent) {
                expect(pair.lives[0]->frame().pending_conflict && !pair.lives[0]->frame().battle,
                    label + "a silent opponent keeps the first Auto-Resolve waiting");
                expect(pair.run_to(452) && pair.lives[0]->frame().pending_conflict != nullptr, label + "450 elapsed ticks do not fire the strict timeout");
                expect(pair.run_to(460), label + "the agreed timeout defaults the silent side to Begin");
            }
            const bool battle = any_begin || silent;
            if (battle) expect(pair.lives[0]->frame().battle && pair.lives[1]->frame().battle && !pair.lives[0]->frame().pending_conflict,
                label + "the battle opens on both peers");
            else expect(!pair.lives[0]->frame().battle && !pair.lives[1]->frame().battle && !pair.lives[0]->frame().pending_conflict
                    && pair.lives[0]->frame().auto_resolve_outcome && pair.galaxy_frame(0) > frozen,
                label + "only two Auto-Resolves auto-resolve, and the campaign clock resumes");
            for (auto& live : pair.lives) live->stop();
            expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), label + "the vote never fails the network session");
            // The peers run different worker counts, so this is also the determinism-across-workers check (no cross-run compare:
            // Pair::order() submits at the current frontier tick, so two separate runs get different input ticks).
            expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), label + "equal digests on both peers every tick");
        }
    }
}

// GCMP-06 review: only multiplayer filters the result notice per seat. A solo session keeps the
// notice for an auto-resolved conflict its human seats are not part of.
void solo_keeps_every_auto_resolve_notice() {
    auto initial = multiplayer_child_setup(3);
    initial.victory->context.multiplayer = false;
    for (auto& seat : initial.seats) {
        if (seat.seat_id.value == 2) seat.player = 3;
        else if (seat.seat_id.value == 3) seat.player = 2;
    }
    initial.observer->human_observers = {1, 3};
    for (auto& player : initial.observer->players) player.ai = std::find(initial.observer->human_observers.begin(),
        initial.observer->human_observers.end(), player.player) == initial.observer->human_observers.end();
    for (auto& player : initial.victory->context.players) {
        player.human = std::find(initial.observer->human_observers.begin(), initial.observer->human_observers.end(), player.player)
            != initial.observer->human_observers.end(); player.ai = !player.human;
    }
    const auto services = child_services(initial, true);
    LiveGameSession::Options options;
    options.workers = 1; options.pacing = LiveGameSession::Pacing::driven; options.services = services;
    auto live = require(LiveGameSession::start(initial, std::move(options)));
    live->advance_to(10);
    expect(live->wait_for(10, 30s) && !live->failure(), "solo auto-resolve fixture advances");
    for (const auto seat : human_seats(initial)) {
        const auto frame = live->frame(seat);
        expect(bool(frame.auto_resolve_outcome), "solo keeps the auto-resolve result notice for every human seat, involved or not");
    }
    live->stop();
}

void multiplayer_vote_departure() {
    namespace cp = eawr::campaign;
    namespace tactical = eawr::sim::tactical;
    auto initial = multiplayer_child_setup();
    const auto controls = policy_setup();
    initial.seats = controls.seats; initial.seat_control = controls.seat_control;
    {
        Pair pair(initial, {1, 4}, LiveGameSession::Pacing::driven, 3000, 0);
        const auto services = child_services(initial, false, true, 450, true);
        const auto configure = [services](auto& options) { options.services = services; };
        pair.start(0, configure); pair.start(1, configure);
        expect(pair.run_to(10), "departure peers reach an unresolved two-human vote");
        expect(pair.lives[0]->frame().pending_conflict && pair.lives[1]->frame().pending_conflict,
            "both peers are waiting before the departure");
        const auto frozen = pair.galaxy_frame(0);
        const auto vote = pair.lives[0]->frame().pending_conflict->conflict.id;
        pair.order(1, galactic::SeatLeave{});
        for (auto& live : pair.lives) live->advance_to(32);
        expect(pair.lives[0]->wait_for(32, 30s), "the survivor advances after the agreed mid-vote departure");
        expect(until([&] { return pair.matches[1]->view().reason == viewer::GalacticLanReason::local_left; }),
            "the departing peer completes the same transition frontier before stopping");
        const auto waiting = pair.lives[0]->frame();
        expect(!waiting.battle && waiting.pending_conflict && waiting.latest->seat_control()
            && waiting.latest->seat_control()->control.controllers[1].kind == galactic::FactionControl::ai,
            "the departure turns the conflict into a human-versus-AI vote that the surviving human still decides");
        expect(pair.galaxy_frame(0) == frozen, "the campaign clock stays frozen while the survivor decides");
        pair.order(0, galactic::BattleChoice{vote, true});
        pair.lives[0]->advance_to(40);
        expect(pair.lives[0]->wait_for(40, 30s), "the survivor's Begin settles the human-versus-AI vote alone");
        const auto frame = pair.lives[0]->frame();
        expect(frame.battle && frame.conflict && !frame.pending_conflict,
            "D10 the survivor's Begin selects the human-versus-AI child using the post-SeatLeave controller state");
        if (frame.conflict) {
            const auto seats = frame.latest->seats();
            expect(std::all_of(frame.conflict->seats.begin(), frame.conflict->seats.end(), [&](const auto& binding) {
                return std::any_of(seats.begin(), seats.end(), [&](const auto& seat) {
                    return seat.seat_id == binding.seat && seat.active;
                });
            }), "the selected child has no inactive seat binding");
            expect(std::any_of(frame.conflict->seats.begin(), frame.conflict->seats.end(), [](const auto& binding) {
                return binding.seat.value == 5 && binding.player == 2;
            }), "the actual active fallback seat binds the AI side");
            const auto feed = pair.lives[0]->battle_feed(frame.conflict->id, pair.humans[0]);
            bool ai_attack{};
            bool advanced_before_deadline{}, survivor_ready_sent{};
            const auto deadline = frame.latest->seat_control()->battle->ready_deadline_tick;
            const auto& ready_rows = frame.latest->seat_control()->battle->ready;
            expect(std::none_of(ready_rows.begin(), ready_rows.end(), [&](const auto& row) { return row.seat == pair.humans[1]; }),
                "the departed human has no readiness row after AI takes over");
            for (std::uint64_t tick = 41; tick <= 100; ++tick) {
                const auto current = pair.lives[0]->frame();
                if (!survivor_ready_sent) if (auto order = eawr::platform::battle_ready_order(current, pair.humans[0], frame.conflict->id)) {
                    pair.lives[0]->submit(std::move(*order));
                    survivor_ready_sent = true;
                }
                pair.lives[0]->advance_to(tick);
                expect(pair.lives[0]->wait_for(tick, 30s), "the departed opponent's tactical AI continues alone");
                const auto stepped = pair.lives[0]->frame();
                advanced_before_deadline = advanced_before_deadline || (tick < deadline && stepped.battle && stepped.battle->completed_tick() > 0);
                if (feed) for (const auto& command : feed->record().commands)
                    ai_attack = ai_attack || (command.key.player_id == 2 && std::holds_alternative<tactical::AttackPayload>(command.payload));
            }
            expect(advanced_before_deadline, "the child advances before the deadline without the departed human's readiness report");
            const auto returned = pair.lives[0]->frame();
            expect(ai_attack && !returned.conflict && returned.result && returned.result->winner == 2
                && pair.galaxy_frame(0) > frozen, "the fallback AI fights, returns and releases strategic time");
        }
        for (auto& live : pair.lives) live->stop();
        const auto first = pair.lives[0]->tick_hashes(), second = pair.lives[1]->tick_hashes();
        const auto commands = pair.lives[0]->record().commands;
        const auto leave = std::find_if(commands.begin(), commands.end(), [](const auto& command) {
            return std::holds_alternative<galactic::SeatLeave>(command.payload);
        });
        expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), "mid-vote departure never aborts a peer");
        expect(leave != commands.end() && second.size() == leave->key.tick + 1 && first.size() >= second.size()
            && std::equal(second.begin(), second.end(), first.begin()),
            "every shared digest matches through the agreed departure and tactical selection frontier");
        expect(std::count_if(commands.begin(), commands.end(), [](const auto& command) {
            return std::holds_alternative<galactic::BattleChoice>(command.payload);
        }) == 1, "the live seat state, not a stale voter set, decided who still votes");
    }
    // Rejoin is disabled by the LAN transport. These small sealed-input cases
    // cover its simulation rule before vote resolution, and the zero-human tail.
    for (const bool rejoin : {true, false}) {
        const auto services = child_services(initial, false, true);
        std::array<cp::GameSession, 2> owners{require(cp::GameSession::create(initial)), require(cp::GameSession::create(initial))};
        const eawr::platform::ThreadWorkerAdapter single(1), parallel(4);
        for (auto& owner : owners) require(services->configure(owner));
        for (unsigned tick = 0; tick < 10; ++tick) { require(owners[0].step(single)); require(owners[1].step(parallel)); }
        for (auto& owner : owners) {
            const auto id = owner.pending_conflict()->id;
            if (rejoin) {
                require(owner.submit({{10, {1}, 1}, galactic::BattleChoice{id, true}}));
                require(owner.submit({{10, {2}, 1}, galactic::SeatLeave{}}));
                require(owner.submit({{10, {2}, 2}, galactic::SeatRejoin{}}));
                require(owner.submit({{10, {2}, 3}, galactic::BattleChoice{id, true}}));
            } else {
                require(owner.submit({{10, {1}, 1}, galactic::SeatLeave{}}));
                require(owner.submit({{10, {2}, 1}, galactic::SeatLeave{}}));
            }
        }
        for (unsigned tick = 10; tick < 20; ++tick) {
            const auto a = require(owners[0].step(single)), b = require(owners[1].step(parallel));
            expect(a.state_hash.get() == b.state_hash.get(), "rejoin and no-human resolution match every tick at 1/4 workers");
        }
        if (rejoin) {
            const auto* child = owners[0].conflict();
            expect(child && std::any_of(child->seats.begin(), child->seats.end(), [](const auto& binding) {
                return binding.seat.value == 2 && binding.player == 2;
            }), "a rejoin before resolution restores the human binding from current session seats");
        } else expect(!owners[0].battle() && !owners[0].pending_conflict() && owners[0].latest_auto_resolve_outcome(),
            "no human left in the conflict selects D10 automatic resolution");
    }
    // An initially one-human admission can wait before selection too. The
    // current controllers must decide even when its original route was tactical.
    for (const bool rejoin : {true, false}) {
        const auto services = child_services(initial, false, true);
        std::array<cp::GameSession, 2> owners{require(cp::GameSession::create(initial)), require(cp::GameSession::create(initial))};
        const eawr::platform::ThreadWorkerAdapter single(1), parallel(4);
        bool select{};
        for (auto& owner : owners) {
            require(services->configure(owner));
            owner.set_conflict_gate([&](const auto&) { return select; });
            require(owner.submit({{0, {2}, 1}, galactic::SeatLeave{}}));
        }
        for (unsigned tick = 0; tick < 10; ++tick) {
            const auto a = require(owners[0].step(single)), b = require(owners[1].step(parallel));
            expect(a.state_hash.get() == b.state_hash.get(), "delayed one-human admission matches at 1/4 workers");
        }
        expect(owners[0].pending_conflict() && !owners[0].battle(), "one-human admission is held before selection");
        for (auto& owner : owners) {
            if (rejoin) require(owner.submit({{10, {2}, 2}, galactic::SeatRejoin{}}));
            else require(owner.submit({{10, {1}, 1}, galactic::SeatLeave{}}));
        }
        select = true;
        for (unsigned tick = 10; tick < 20; ++tick) {
            const auto a = require(owners[0].step(single)), b = require(owners[1].step(parallel));
            expect(a.state_hash.get() == b.state_hash.get(), "delayed admission selects from current seats with equal digests");
        }
        if (rejoin) expect(owners[0].pending_conflict() && !owners[0].battle() && !owners[0].latest_auto_resolve_outcome(),
            "a second human joining before selection converts the tactical admission to a vote");
        else expect(!owners[0].pending_conflict() && !owners[0].battle() && owners[0].latest_auto_resolve_outcome(),
            "the last human leaving before selection converts the tactical admission to automatic resolution");
    }
}

// Co-op: two seats of one human side hold player 1 against the AI factions (roster rule: one faction per side).
galactic::GalacticSetup coop_child_setup() {
    auto setup = multiplayer_child_setup(3);
    for (auto& seat : setup.seats) if (seat.seat_id.value == 2) { seat.kind = eawr::sim::SeatKind::ai; seat.human_side_id = 0; }
    setup.seats.push_back({{4}, 1, eawr::sim::SeatKind::human, 3, true, 1});
    setup.seats.push_back({{5}, 1, eawr::sim::SeatKind::ai, 0, false, 0}); // the side's fallback issuer
    std::sort(setup.seats.begin(), setup.seats.end(), [](const auto& a, const auto& b) { return a.seat_id < b.seat_id; });
    setup.observer->human_observers = {1};
    for (auto& player : setup.observer->players) player.ai = player.player != 1;
    for (auto& player : setup.victory->context.players) { player.human = player.player == 1; player.ai = !player.human; }
    setup.seat_control.emplace();
    setup.seat_control->teams = {{1, {1}, false}};
    for (const auto& player : setup.players)
        setup.seat_control->controllers.push_back({player.player_id,
            player.player_id == 1 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    return setup;
}

// GCMP co-op, campaign side (owner update 10-21): a conflict between the co-op side and an AI faction opens the same
// Begin / Auto-Resolve vote as human-versus-human. Only the human side votes and the first choice of any of its seats is
// the side's vote (a teammate's later choice is refused). Begin opens the tactical child with every
// co-op seat bound to the side's tactical player (a seat leaving keeps the other bound); Auto-Resolve resolves instantly.
// Owner deviation 2026-10-30: a co-op prompt has no deadline (retail's 15 s applies only when humans oppose each other),
// so `wait` votes after ten minutes of ticks and nothing is selected for the side before that.
// The strategic clock never advances on a tick that begins inside the vote or the battle.
enum class CoopVote { begin, resolve, wait };
void multiplayer_coop_side_vote(const CoopVote mode) {
    namespace cp = eawr::campaign;
    const auto initial = coop_child_setup();
    const auto services = child_services(initial, false, true, 450, true);
    std::array<cp::GameSession, 2> owners{require(cp::GameSession::create(initial)), require(cp::GameSession::create(initial))};
    const eawr::platform::ThreadWorkerAdapter single(1), parallel(4);
    for (auto& owner : owners) require(services->configure(owner));
    const auto frame_of = [](const cp::GameSession& owner) { return owner.galaxy().snapshot()->clock().galactic_frame; };
    const auto bound = [](const cp::GameSession& owner, const std::uint32_t seat, const std::uint32_t player) {
        const auto* child = owner.conflict();
        return child && std::any_of(child->seats.begin(), child->seats.end(), [&](const auto& binding) {
            return binding.seat.value == seat && binding.player == player;
        });
    };
    bool prompted{}, voted{}, checked_responses{}, opened{}, left{}, returned{};
    unsigned prompt_ticks{};
    std::uint64_t frozen{};
    std::uint64_t previous = frame_of(owners[0]);
    bool previous_inside{};
    constexpr unsigned ten_minutes = 10U * 60U * galactic::galactic_frames_per_second;
    const unsigned vote_after = mode == CoopVote::wait ? ten_minutes + 100 : 5;
    for (unsigned tick = 0; tick < vote_after + 700 && !returned; ++tick) {
        const auto a = require(owners[0].step(single)), b = require(owners[1].step(parallel));
        expect(a.state_hash.get() == b.state_hash.get(), "co-op campaign matches at 1/4 workers every tick");
        const auto frame = frame_of(owners[0]);
        // The Auto-Resolve tick itself releases the vote's pause, so the galaxy steps once that tick.
        const bool resolving = mode == CoopVote::resolve && voted && !checked_responses;
        if (previous_inside && !resolving) expect(frame == previous, "the strategic clock never advances on a tick that began inside the vote or battle (mode "
            + std::to_string(static_cast<int>(mode)) + ", tick " + std::to_string(tick) + ")");
        previous = frame;
        previous_inside = owners[0].battle() || owners[0].galaxy().snapshot()->clock().pause_depth > 0;
        if (voted && !checked_responses) {
            checked_responses = true;
            const auto refused = [&](const std::uint32_t seat) {
                return std::any_of(a.battle_choice_responses.begin(), a.battle_choice_responses.end(),
                    [&](const auto& response) { return response.seat.value == seat && !response.refusal.empty(); });
            };
            expect(mode != CoopVote::resolve ? refused(4) && !refused(1) : !refused(4),
                "the first teammate's choice is the side's vote and a later teammate choice is refused");
        }
        if (!prompted) {
            const auto view = owners[0].pending_conflict_view({1});
            if (view && view->choice_ready) {
                prompted = true; frozen = frame;
                expect(view->arbitration.route == cp::ConflictRoute::vote && !owners[0].battle() && owners[1].pending_conflict(),
                    "co-op side versus AI opens the Begin / Auto-Resolve vote on both peers");
                for (const std::uint32_t seat : {1U, 4U}) {
                    const auto mate = owners[0].pending_conflict_view({seat});
                    expect(mate && mate->alert && mate->alert->visible && mate->alert->begin_admitted && mate->alert->resolve_admitted
                        && !mate->alert->waiting_for_opponent && mate->alert->untimed && !mate->alert->timeout_due,
                        "each co-op teammate sees the full prompt, with no opponent wait on the AI side and no deadline");
                }
            }
        } else if (!voted && ++prompt_ticks == vote_after) {
            expect(frame_of(owners[0]) == frozen && owners[0].pending_conflict() && !owners[0].battle(),
                "the vote holds the campaign clock while the teammates decide");
            voted = true;
            for (auto& owner : owners) {
                const auto id = owner.pending_conflict()->id;
                if (mode != CoopVote::resolve) {
                    require(owner.submit({{owner.completed_tick(), {1}, 1}, galactic::BattleChoice{id, true}}));
                    require(owner.submit({{owner.completed_tick(), {4}, 1}, galactic::BattleChoice{id, false}}));
                } else require(owner.submit({{owner.completed_tick(), {4}, 1}, galactic::BattleChoice{id, false}}));
            }
        }
        if (mode == CoopVote::wait && prompted && !voted) {
            // The retail deadline (450 ticks) and every later tick leave the prompt open and the clock held.
            const auto view = owners[0].pending_conflict_view({1});
            if (!(owners[0].pending_conflict() && owners[1].pending_conflict() && !owners[0].battle() && frame == frozen
                && view && view->alert && view->alert->untimed && !view->alert->timeout_due && view->alert->begin_admitted))
                expect(false, "co-op: the prompt never auto-selects and stays open for the choice (tick " + std::to_string(tick) + ")");
        }
        if (mode == CoopVote::resolve) {
            if (voted && checked_responses) {
                expect(!owners[0].battle() && !owners[0].pending_conflict() && owners[0].latest_auto_resolve_outcome()
                    && !owners[1].battle(), "a teammate's Auto-Resolve resolves the co-op conflict instantly");
                returned = true;
            }
            continue;
        }
        if (owners[0].battle() && !opened) {
            opened = true; frozen = frame;
            expect(!owners[0].pending_conflict() && owners[1].battle(), "Begin or the default vote opens the tactical child on both peers");
            if (mode == CoopVote::wait) expect(owners[0].completed_tick() > ten_minutes, "nothing opened the battle before the side voted");
            expect(bound(owners[0], 1, 1) && bound(owners[0], 4, 1),
                "both co-op seats are bound to the side's tactical player");
            expect(bound(owners[0], 2, 2) && !bound(owners[0], 3, 3) && !bound(owners[0], 3, 0),
                "the AI defender is bound and the uninvolved AI faction is not");
            const auto& role = owners[0].galaxy().seat_control()->battle;
            expect(role && role->joins.empty(), "a co-op side has no teammate waiting on or spectating a role");
            for (const std::uint32_t seat : {1U, 4U}) {
                const auto view = owners[0].battle_view({seat});
                expect(view && view.value().commandable && view.value().perspective == 1,
                    "each co-op seat commands the side's tactical player");
            }
            expect(owners[0].battle_controller(1) == galactic::FactionControl::human,
                "the co-op faction is human-controlled in the battle");
            for (auto& owner : owners) {
                const auto conflict = owner.conflict()->id;
                require(owner.submit({{owner.completed_tick(), {1}, 2}, galactic::BattleViewReady{conflict}}));
                require(owner.submit({{owner.completed_tick(), {4}, 2}, galactic::BattleViewReady{conflict}}));
                require(owner.submit({{owner.completed_tick(), {4}, 3}, galactic::SeatLeave{}}));
            }
        } else if (opened && !left && !owners[0].galaxy().seats().empty() && !owners[0].galaxy().seats()[3].active) {
            left = true;
            expect(owners[0].battle() && bound(owners[0], 1, 1) && !bound(owners[0], 4, 1),
                "a co-op seat leaving keeps its teammate bound and the battle running");
            expect(owners[0].battle_controller(1) == galactic::FactionControl::human, "the remaining teammate keeps control");
            expect(frame_of(owners[0]) == frozen, "the campaign still waits for the remaining teammate");
        }
        if (opened && !owners[0].battle()) returned = true;
    }
    expect(prompted && returned && (mode == CoopVote::resolve || (opened && left)),
        "the co-op conflict voted, then fought (losing a seat) or resolved and returned to the campaign");
    for (unsigned tick = 0; tick < 30; ++tick) { require(owners[0].step(single)); require(owners[1].step(parallel)); }
    expect(frame_of(owners[0]) > frozen && (mode == CoopVote::resolve ? owners[0].latest_auto_resolve_outcome() != nullptr
        : owners[0].latest_tactical_result() != nullptr), "the campaign resumes after the co-op conflict resolves");
}
// #10368: a co-op pair and one opponent. The opponent leaves, its faction goes to the AI (a held faction has no AI seat of its
// own), and the pair attacks it: the ordinary prompt opens and Fight opens the battle, identically at 1 and 4 workers. A
// rejoining opponent gets its vote back; a human of a third faction may take the departed side.
enum class Departed { stays_away, rejoins, third_human_takes_its_side };
void multiplayer_departed_faction_fought(const Departed mode) {
    const bool rejoins = mode == Departed::rejoins, joins = mode == Departed::third_human_takes_its_side;
    namespace cp = eawr::campaign;
    auto initial = coop_child_setup();
    for (auto& seat : initial.seats) if (seat.seat_id.value == 2) { seat.kind = eawr::sim::SeatKind::human; seat.human_side_id = 2; }
    if (joins) {
        for (auto& seat : initial.seats) if (seat.seat_id.value == 3) { seat.kind = eawr::sim::SeatKind::human; seat.human_side_id = 3; }
    }
    initial.observer->human_observers = {1, 2};
    for (auto& player : initial.observer->players) player.ai = player.player == 3;
    for (auto& player : initial.victory->context.players) { player.human = player.player != 3; player.ai = !player.human; }
    initial.seat_control->teams = {{1, {1}, false}, {2, {2}, false}};
    for (auto& controller : initial.seat_control->controllers) if (controller.player == 2) controller.kind = galactic::FactionControl::human;
    if (joins) {
        initial.observer->human_observers = {1, 2, 3};
        for (auto& player : initial.observer->players) player.ai = false;
        for (auto& player : initial.victory->context.players) { player.human = true; player.ai = false; }
        initial.seat_control->teams.push_back({3, {3}, false});
        for (auto& controller : initial.seat_control->controllers) controller.kind = galactic::FactionControl::human;
    }
    const auto services = child_services(initial, false, true, 450, true);
    std::array<cp::GameSession, 2> owners{require(cp::GameSession::create(initial)), require(cp::GameSession::create(initial))};
    const eawr::platform::ThreadWorkerAdapter single(1), parallel(4);
    for (auto& owner : owners) require(services->configure(owner));
    std::uint64_t sequence{};
    const auto order = [&](const std::uint32_t seat, const galactic::CommandPayload& payload) {
        ++sequence;
        for (auto& owner : owners) require(owner.submit({{owner.completed_tick(), {seat}, sequence}, payload}));
    };
    std::string diagnostics;
    const auto step = [&] {
        const auto a = require(owners[0].step(single)), b = require(owners[1].step(parallel));
        expect(a.state_hash.get() == b.state_hash.get(), "#10368 both peers agree every tick");
        for (const auto& note : a.diagnostics) diagnostics += note.code + ": " + note.message + "\n";
    };
    order(2, galactic::SeatLeave{});
    for (int i = 0; i < 40; ++i) step();
    const auto view = owners[0].pending_conflict_view({1});
    expect(view && view->arbitration.route == cp::ConflictRoute::vote && view->alert && view->alert->begin_admitted
        && view->alert->resolve_admitted, "#10368 the attacker of a departed faction gets the Fight / Auto-resolve choice");
    if (!view) return;
    const auto conflict = view->conflict.id;
    if (rejoins) {
        order(2, galactic::SeatRejoin{});
        step(); step();
        const auto back = owners[0].pending_conflict_view({2});
        expect(back && back->alert && back->alert->begin_admitted, "#10368 a rejoined seat gets its vote back");
        order(2, galactic::BattleChoice{conflict, false});
        step(); step();
        expect(owners[0].pending_conflict() && !owners[0].battle(), "#10368 the rejoined side's vote waits for the other side");
    }
    order(1, galactic::BattleChoice{conflict, true});
    for (int i = 0; i < 40; ++i) step();
    expect(owners[0].battle() && owners[1].battle(), "#10368 Fight opens the battle against the departed faction");
    if (joins) {
        order(3, galactic::JoinBattleSide{conflict, galactic::BattleJoinSide::second});
        for (int i = 0; i < 10; ++i) step();
        const auto joined = owners[0].battle_view({3});
        expect(joined && joined.value().commandable && joined.value().perspective == 2,
            "#10368 a third human takes the departed faction's side");
    }
    expect(owners[0].battle_controller(2) == (rejoins || joins ? galactic::FactionControl::human : galactic::FactionControl::ai),
        "#10368 the departed faction is AI-controlled, the rejoined one human-controlled");
    std::cout << "#10368 departed mode " << static_cast<int>(mode) << ": battle " << bool(owners[0].battle()) << '\n' << diagnostics;
}

// The co-op predicate (GameSession::Impl::untimed_votes): the agreed roster has at most one human side. Runs the prompt
// of the co-op faction against the AI for 470 ticks (the authored deadline is 450) and reports whether the 15 s default
// opened the battle. `mate`: a second human seat on the same side; `opponent`: a human of another faction on its own side.
bool prompt_defaults_at_deadline(const bool mate, const bool opponent) {
    namespace cp = eawr::campaign;
    auto initial = coop_child_setup();
    if (!mate) std::erase_if(initial.seats, [](const auto& seat) { return seat.seat_id.value == 4; });
    if (opponent) {
        initial.seats.push_back({{6}, 3, eawr::sim::SeatKind::human, 4, true, 2});
        // The opposing faction's own AI seat becomes its inactive fallback issuer (human factions reserve one).
        for (auto& seat : initial.seats) if (seat.seat_id.value == 3) seat.active = false;
        std::sort(initial.seats.begin(), initial.seats.end(), [](const auto& a, const auto& b) { return a.seat_id < b.seat_id; });
        initial.observer->human_observers = {1, 3};
        for (auto& player : initial.observer->players) player.ai = player.player != 1 && player.player != 3;
        for (auto& player : initial.victory->context.players) { player.human = player.player == 1 || player.player == 3; player.ai = !player.human; }
        initial.seat_control->teams = {{1, {1}, false}, {2, {6}, false}};
        for (auto& controller : initial.seat_control->controllers) if (controller.player == 3) controller.kind = galactic::FactionControl::human;
    }
    const auto services = child_services(initial, false, true, 450, true);
    auto owner = require(cp::GameSession::create(initial));
    require(services->configure(owner));
    const eawr::platform::ThreadWorkerAdapter single(1);
    unsigned waited{};
    bool prompted{};
    for (unsigned tick = 0; tick < 1200 && waited < 470; ++tick) {
        require(owner.step(single));
        if (!prompted) { const auto view = owner.pending_conflict_view({1}); prompted = view && view->choice_ready; }
        else ++waited;
    }
    expect(prompted && waited == 470, "the co-op predicate probe reaches the pending prompt");
    return owner.battle() != nullptr;
}
void multiplayer_coop_predicate() {
    expect(!prompt_defaults_at_deadline(true, false), "(a) two humans on one team against the AI: no deadline");
    expect(prompt_defaults_at_deadline(false, true), "(b) humans on different teams: the retail deadline applies");
    expect(prompt_defaults_at_deadline(true, true), "(c) three humans, two allied and one opposed: the retail deadline applies");
    expect(!prompt_defaults_at_deadline(false, false), "(d) one human with the AI: no deadline");
}
void multiplayer_coop_side_fights_the_ai() {
    multiplayer_coop_predicate();
    for (const auto mode : {CoopVote::begin, CoopVote::resolve, CoopVote::wait}) multiplayer_coop_side_vote(mode);
}

void child_battle_uses_the_agreed_frontier(const std::array<std::size_t, 2> workers) {
    namespace tactical = eawr::sim::tactical;
    const auto initial = multiplayer_child_setup();
    // This pacing/checkpoint regression deliberately queues rapid toggles. The default budget is covered separately.
    Pair pair(initial, workers, LiveGameSession::Pacing::driven, 3000, 0, net::max_session_ticks,
        net::GalacticClockPolicy::unrestricted);
    const auto services = child_services(initial, false);
    const auto configure = [services](LiveGameSession::Options& options) { options.services = services; };
    pair.start(0, configure); pair.start(1, configure);
    const auto label = "child workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
    expect(pair.run_to(10), label + "shared conflict admission waits for the vote");
    const auto pending = pair.lives[0]->frame().pending_conflict;
    expect(pending && pair.lives[1]->frame().pending_conflict, label + "both peers publish the pending conflict");
    if (!pending) return;
    const auto conflict = pending->conflict.id;
    pair.order(0, galactic::BattleChoice{conflict, true});
    pair.order(1, galactic::BattleChoice{conflict, true});
    std::optional<std::uint64_t> begin;
    for (std::uint64_t tick = 11; tick <= 20; ++tick) {
        expect(pair.run_to(tick), label + "vote and Begin tick complete");
        const auto a = pair.lives[0]->frame(); const auto b = pair.lives[1]->frame();
        expect(bool(a.conflict) == bool(b.conflict), label + "view switches at the same agreed Begin tick");
        if (!begin && a.conflict) {
            begin = tick;
            expect(a.conflict->id == conflict && b.conflict->id == conflict && a.battle && b.battle
                && a.battle->completed_tick() == 0 && b.battle->completed_tick() == 0,
                label + "Begin key is the shared tick and conflict ID, with child tick zero");
        }
    }
    expect(begin.has_value(), label + "the fought space battle opened");
    if (!begin) return;
    const auto frame = pair.lives[0]->frame();
    const auto frozen_galaxy = pair.galaxy_frame(0);
    std::array<std::shared_ptr<eawr::platform::TacticalFeed>, 2> feeds;
    for (net::PeerIndex peer = 0; peer < 2; ++peer) feeds[peer] = pair.lives[peer]->battle_feed(conflict, pair.humans[peer]);
    expect(feeds[0] && feeds[1], label + "both human seats have the published tactical feed");
    if (!feeds[0] || !feeds[1]) return;
    const auto first_peer_executions = std::make_shared<std::atomic<std::uint64_t>>(0);
    feeds[0]->set_execution_observer([first_peer_executions](const std::uint64_t, const std::uint64_t) {
        first_peer_executions->fetch_add(1);
    });
    // A truncated nested replay key is refused before routing/publication can read its producer sequence.
    pair.order(0, galactic::TacticalLayerCommand{conflict, 5, std::vector<std::uint8_t>(19)});
    expect(feeds[0]->agreed_pacing() && feeds[1]->agreed_pacing(), label + "only the shared child publishes agreed pacing");
    namespace ui = eawr::presentation::ui;
    auto scheduler = std::make_shared<ui::CommandScheduler>(2, 0, 0, [feed = std::weak_ptr(feeds[1])] {
        const auto source = feed.lock(); return source ? source->completed_tick() : 0U;
    });
    scheduler->present_snapshot(feeds[1]->completed_tick());
    auto acknowledged = std::make_shared<std::atomic<std::uint64_t>>(std::numeric_limits<std::uint64_t>::max());
    auto execution_tick = std::make_shared<std::atomic<std::uint64_t>>(0);
    feeds[1]->set_execution_observer([producer = std::weak_ptr(scheduler), acknowledged, execution_tick](
        const std::uint64_t sequence, const std::uint64_t tick) {
        if (const auto sink = producer.lock()) sink->note_execution(sequence, tick);
        execution_tick->store(tick); acknowledged->store(sequence);
    });
    feeds[1]->command_source([scheduler](const std::uint64_t tick) { return scheduler->take(tick); });
    const auto second_own = std::find_if(frame.conflict->forces.begin(), frame.conflict->forces.end(),
        [](const auto& row) { return row.owner == 2; })->id;
    const auto issue_stop = [&] {
        ui::TacticalIntent intent; intent.verb = ui::TacticalVerb::stop; intent.units = {second_own};
        const auto issued = scheduler->issue(intent);
        if (!issued) throw std::runtime_error(issued.error().message);
    };
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto force = std::find_if(frame.conflict->forces.begin(), frame.conflict->forces.end(),
            [peer](const auto& row) { return row.owner == peer + 1; });
        if (peer == 0) feeds[peer]->submit({peer + 1, {force->id}, tactical::StopPayload{}, {}});
        else issue_stop();
    }
    feeds[1]->set_paused(true);
    feeds[1]->set_paused(false); // a local menu may close before its pause has reached the agreed frontier
    feeds[1]->set_paused(true);
    expect(pair.run_to(35), label + "battle pause is agreed input");
    expect(feeds[0]->paused() && feeds[1]->paused(), label + "both feeds read the agreed pause");
    const std::array child_pause_revisions{pair.matches[0]->pause_notice_revision(), pair.matches[1]->pause_notice_revision()};
    for (const auto& match : pair.matches)
        expect(match->view().clock_paused && match->pause_notice_revision() > 0,
            label + "the agreed child pause publishes its notice state");
    const auto paused_tick = pair.lives[0]->frame().battle->completed_tick();
    const auto paused_hash_count = feeds[0]->tick_hashes().size();
    // Deliberately send an order while paused: it must survive until the child resumes.
    const auto own = std::find_if(frame.conflict->forces.begin(), frame.conflict->forces.end(),
        [](const auto& row) { return row.owner == 1; })->id;
    // A repair reserves a UI action even when the synthetic ship has no repairable hardpoint.
    // Its execution refusal must retire that reservation only after the shared child tick.
    ui::TacticalIntent repair; repair.verb = ui::TacticalVerb::repair_hardpoint; repair.units = {second_own}; repair.hardpoint = 0;
    const auto issued_repair = scheduler->issue(repair);
    if (!issued_repair) throw std::runtime_error(issued_repair.error().message);
    feeds[1]->set_target_rate(60);
    expect(pair.run_to(45), label + "session ticks continue to carry controls while child is paused");
    for (auto& live : pair.lives) {
        expect(live->frame().battle && live->frame().battle->completed_tick() == paused_tick,
            label + "agreed pause freezes child simulation and scripts");
        expect(live->frame().latest->clock().tactical_speed == double_speed, label + "tactical speed reaches both peers");
    }
    expect(feeds[0]->tick_hashes().size() == paused_hash_count && feeds[1]->tick_hashes().size() == paused_hash_count,
        label + "paused session ticks do not duplicate tactical history or effects");
    expect(scheduler->pending() == 0, label + "the real viewer scheduler drains while the child tick is frozen");
    const auto pending_input = scheduler->reservations();
    expect(pending_input.size() == 1 && !pending_input.front().execution_tick && acknowledged->load() != 1,
        label + "draining a paused intent does not acknowledge its execution");
    const auto agreed = feeds[0]->agreed_pacing();
    expect(agreed && agreed->paused && agreed->target_rate == 60,
        label + "presentation observes the agreed pause and rate without controlling them");
    feeds[1]->set_paused(false);
    expect(pair.run_to(60), label + "agreed resume releases the child");
    expect(!feeds[0]->paused() && !feeds[1]->paused()
        && pair.lives[0]->frame().battle->completed_tick() > paused_tick, label + "child resumes on both peers");
    for (std::size_t peer = 0; peer < 2; ++peer)
        expect(!pair.matches[peer]->view().clock_paused && pair.matches[peer]->pause_notice_revision() > child_pause_revisions[peer],
            label + "the agreed child resume invalidates its notice cache");
    expect(acknowledged->load() == 1 && execution_tick->load() >= paused_tick,
        label + "the authenticated producer receives its actual shared execution tick");
    // This seat has issued only one valid Stop; the malformed producer key must not add an acknowledgement.
    expect(first_peer_executions->load() == 1,
        label + "a short nested producer key is refused safely without execution acknowledgement");
    scheduler->present_snapshot(feeds[1]->completed_tick());
    expect(scheduler->reservations().empty(), label + "presenting the executed child tick retires pending UI input");
    expect(pair.galaxy_frame(0) == frozen_galaxy && pair.galaxy_frame(1) == frozen_galaxy,
        label + "no galaxy frame advances while the child runs");
    expect(!pair.lives[0]->battle_is_ready(conflict) && !pair.lives[1]->battle_is_ready(conflict),
        label + "no local viewer-ready signal gates the shared child");
    const auto defender = std::find_if(frame.conflict->forces.begin(), frame.conflict->forces.end(),
        [](const auto& row) { return row.owner == 2; })->id;
    // Engine effects are refused even without seat_control; an authenticated attack settles the battle.
    feeds[0]->submit({1, {defender}, tactical::DamagePayload{math::Fixed::from_integer(1000).value()}, {}});
    feeds[0]->submit({1, {own}, tactical::AttackPayload{defender}, {}});
    std::optional<std::uint64_t> returned;
    for (std::uint64_t tick = 61; tick <= 85; ++tick) {
        expect(pair.run_to(tick), label + "battle and return ticks complete");
        const auto a = pair.lives[0]->frame(); const auto b = pair.lives[1]->frame();
        expect(bool(a.conflict) == bool(b.conflict), label + "both views return at the agreed tick");
        if (!returned && !a.conflict) {
            returned = tick;
            expect(a.result && b.result && a.result == b.result && a.result->conflict == conflict,
                label + "both peers reconcile the same result exactly at return");
        }
    }
    if (!returned) {
        const auto last = pair.lives[0]->frame();
        std::cerr << "child still active at " << last.session_tick << ", tactical tick "
            << (last.battle ? last.battle->completed_tick() : 0) << ", tactical commands " << feeds[0]->record().commands.size()
            << ", latest combat events " << (last.battle ? last.battle->combat_events().size() : 0) << '\n';
        for (const auto& error : pair.lives[0]->rejected_orders()) std::cerr << error.code << ": " << error.message << '\n';
    }
    expect(returned.has_value(), label + "the child returns to the galaxy");
    for (const auto peer : {0U, 1U}) {
        const auto view = pair.lives[peer]->frame(pair.humans[peer]);
        expect(view.latest && view.latest->view_player() == peer + 1, label + "child return retains this peer's human view");
        if (view.latest) for (const auto& row : view.latest->observations())
            expect(row.player == peer + 1, label + "child return does not publish the other human's observer rows");
    }
    // An input can be validly framed and authenticated after its conflict closes. Execution refuses it identically.
    galactic::TacticalLayerCommand stale{conflict, 5, {}};
    pair.order(0, stale);
    expect(pair.run_to(95), label + "a closed-conflict order does not terminate the match");
    for (auto& live : pair.lives) live->stop();
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), label + "whole-game digests agree through Begin, battle and return");
    expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), label + "no lockstep failure");
    const auto rejected_a = pair.lives[0]->rejected_orders();
    const auto rejected_b = pair.lives[1]->rejected_orders();
    expect(rejected_a.size() == rejected_b.size() && !rejected_a.empty()
        && rejected_a.back().code == rejected_b.back().code && rejected_a.back().message == rejected_b.back().message,
        label + "closed-conflict input is refused identically at execution");
    expect(std::any_of(rejected_a.begin(), rejected_a.end(), [](const auto& row) {
        return row.message.find("engine-only") != std::string::npos;
    }), label + "a human cannot inject engine tactical effects in a policy-free multiplayer setup");
    const auto malformed_body = [](const auto& row) { return row.code == tactical::diagnostic_codes::malformed; };
    expect(std::count_if(rejected_a.begin(), rejected_a.end(), malformed_body) == 1
        && std::count_if(rejected_b.begin(), rejected_b.end(), malformed_body) == 1,
        label + "both peers retain exactly one malformed-body refusal for the short nested producer key");
    const auto recorded = pair.lives[0]->record().commands;
    expect(std::count_if(recorded.begin(), recorded.end(), [](const auto& row) {
        return std::holds_alternative<galactic::TacticalLayerCommand>(row.payload);
    }) >= 4, label + "both seats and the paused order reached the tactical command stream");
    if (workers[0] == 1) for (const auto count : {1U, 2U, 4U, 8U}) {
        namespace checkpoint = eawr::checkpoint;
        auto oracle = require(eawr::campaign::GameSession::create(initial));
        const auto configured = services->configure(oracle);
        if (!configured) throw std::runtime_error(configured.error().message);
        const eawr::platform::ThreadWorkerAdapter executor(count);
        const eawr::platform::ThreadWorkerAdapter restore_executor(count == 1 ? 8 : 1);
        const auto identities = checkpoint::game_identities(initial);
        auto load = services->restore;
        load.script_requirement = eawr::campaign::ScriptRequirement::none;
        load.vote_progress = child_vote_progress();
        std::array<std::optional<checkpoint::GameRestore>, 2> restored;
        std::array<std::size_t, 2> restored_next{};
        std::vector<std::string> hashes;
        std::size_t next = 0;
        for (std::uint64_t tick = 0; tick < 95; ++tick) {
            while (next < recorded.size() && recorded[next].key.tick == tick) {
                const auto submitted = oracle.submit(recorded[next++]);
                if (!submitted) throw std::runtime_error(submitted.error().message);
            }
            const auto stepped = require(oracle.step(executor));
            hashes.push_back(stepped.state_sha256.empty() ? stepped.state_hash.get() : stepped.state_sha256);
            for (std::size_t saved_index = 0; saved_index < restored.size(); ++saved_index) if (restored[saved_index]) {
                while (restored_next[saved_index] < recorded.size() && recorded[restored_next[saved_index]].key.tick == tick) {
                    const auto submitted = restored[saved_index]->session.submit(recorded[restored_next[saved_index]++]);
                    if (!submitted) throw std::runtime_error(submitted.error().message);
                }
                const auto resumed = require(restored[saved_index]->session.step(restore_executor));
                expect(resumed.state_hash.get() == hashes.back(), label + "mid-pause restore continues with the same whole-game digest");
            }
            if (tick == 44 || tick == 45) {
                const auto saved_index = static_cast<std::size_t>(tick - 44);
                expect(oracle.child_paused(), label + "checkpoint is captured with an agreed paused child");
                const auto saved = require(checkpoint::save_game_checkpoint(oracle, identities));
                restored[saved_index].emplace(require(checkpoint::load_game_checkpoint(saved, identities, load, restore_executor)));
                restored_next[saved_index] = next;
                expect(restored[saved_index]->session.state_sha256() == oracle.state_sha256(), label + "saved multiplayer setup restores the paused digest");
                expect(require(checkpoint::save_game_checkpoint(restored[saved_index]->session, identities)) == saved,
                    label + "two consecutive paused saves each restore byte-identically on another worker count");
                const auto window = require(oracle.checkpoint_recording());
                expect(window.commands.commands.size() + window.commands.native_effects.size() <= galactic::galactic_max_commands
                    && require(galactic::write_replay(window.commands)).size() <= galactic::galactic_replay_max_bytes,
                    label + "retained paused history remains within the existing command and encoded byte caps");
            }
        }
        expect(hashes == pair.lives[0]->tick_hashes(), label + "the same stream reproduces every whole-game digest at "
            + std::to_string(count) + " workers");
        for (const auto& saved : restored) {
            expect(saved && saved->session.galaxy().canonical_state_bytes() == oracle.galaxy().canonical_state_bytes()
                && saved->session.battle_record() == oracle.battle_record(),
                label + "both restored galaxies and complete tactical recordings end equal");
            expect(saved && require(checkpoint::save_game_checkpoint(saved->session, identities))
                == require(checkpoint::save_game_checkpoint(oracle, identities)),
                label + "both paused restores end in byte-identical complete checkpoint state");
        }
        // Deferred commands retain their original stamps. Export restores canonical per-seat sequence order
        // even when a resume executed before an older held order physically reached the child.
        const auto journal = oracle.record().commands;
        expect(std::is_sorted(journal.begin(), journal.end(), [](const auto& a, const auto& b) { return a.key < b.key; }),
            label + "held input keeps canonical per-seat order in the executed journal");
        auto replay = require(eawr::campaign::GameSession::from_recording(oracle.recording(), load.content, {},
            eawr::campaign::ScriptRequirement::none));
        replay.set_vote_progress(child_vote_progress());
        for (std::size_t tick = 0; tick < hashes.size(); ++tick)
            expect(require(replay.step(executor)).state_hash.get() == hashes[tick],
                label + "recording replay derives pacing from saved setup without a caller flag");
    }
}

void child_and_strategic_clock_share_one_limit(const std::array<std::size_t, 2> workers) {
    const auto initial = multiplayer_child_setup();
    Pair pair(initial, workers, LiveGameSession::Pacing::driven, 3000, 0);
    const auto services = child_services(initial, false);
    const auto configure = [services](LiveGameSession::Options& options) { options.services = services; };
    pair.start(0, configure); pair.start(1, configure);
    expect(pair.run_to(10), "limited clock fixture reaches the pending conflict");
    const auto pending = pair.lives[0]->frame().pending_conflict;
    if (!pending) throw std::runtime_error("missing conflict in shared clock budget fixture");
    const auto conflict = pending->conflict.id;
    pair.order(0, galactic::SetSpeed{false, math::Fixed::from_raw(math::Fixed::scale / 2)});
    expect(pair.run_to(15), "strategic speed uses the first shared budget slot");
    expect(pair.speed(0).raw() == math::Fixed::scale / 2 && pair.speed(1).raw() == math::Fixed::scale / 2,
        "strategic speed reaches both peers before the child begins");
    for (net::PeerIndex peer = 0; peer < 2; ++peer) pair.order(peer, galactic::BattleChoice{conflict, true});
    expect(pair.run_to(25), "limited clock fixture opens the child");
    std::array<std::shared_ptr<eawr::platform::TacticalFeed>, 2> feeds;
    for (net::PeerIndex peer = 0; peer < 2; ++peer) feeds[peer] = pair.lives[peer]->battle_feed(conflict, pair.humans[peer]);
    if (!feeds[0] || !feeds[1]) throw std::runtime_error("missing child feed in shared clock budget fixture");
    // #4574: pause and resume never spend the speed budget; only the 1 s debounce applies, so spaced toggles are never refused.
    std::uint64_t at = 25;
    for (int round = 0; round < 4; ++round) {
        feeds[round % 2]->set_paused(true);
        at += 40;
        expect(pair.run_to(at) && feeds[0]->paused() && feeds[1]->paused(), "a spaced child pause is never refused");
        feeds[(round + 1) % 2]->set_paused(false);
        at += 40;
        expect(pair.run_to(at) && !feeds[0]->paused() && !feeds[1]->paused(), "another human may always resume");
    }
    // #7973: a pause refused by the per-seat 1 s debounce is not left in flight. The seat that was refused can pause again
    // once the debounce has passed without another seat having to flip the agreed state first.
    feeds[0]->set_paused(true);
    at += 12;
    expect(pair.run_to(at) && feeds[0]->paused() && feeds[1]->paused(), "the seat's own pause applies");
    feeds[0]->set_paused(false);
    at += 12;
    expect(pair.run_to(at) && !feeds[0]->paused() && !feeds[1]->paused(), "the seat resumes its own pause at once");
    feeds[0]->set_paused(true);
    at += 12;
    expect(pair.run_to(at) && !feeds[0]->paused() && !feeds[1]->paused(), "a pause repeated within the debounce is refused on both peers");
    at += 40;
    expect(pair.run_to(at), "the debounce passes");
    feeds[0]->set_paused(true);
    at += 12;
    expect(pair.run_to(at) && feeds[0]->paused() && feeds[1]->paused(),
        "the refused seat pauses again without the other seat flipping the agreed state first");
    feeds[1]->set_paused(false);
    at += 12;
    expect(pair.run_to(at) && !feeds[0]->paused() && !feeds[1]->paused(), "either seat resumes");
    at += 40;
    expect(pair.run_to(at), "the debounce of the resume passes");
    // The pause rounds above outlast one speed window, so the strategic slot has expired; the tactical rate changes
    // spend a fresh per-seat budget (#5355: 2 per 10 session seconds), ending at 60 ticks a second.
    static_assert(net::ClockThrottle::speed_changes_per_window == 2 && net::ClockThrottle::window_ticks < 320);
    const std::array<std::uint32_t, 2> rates{20, 60};
    for (const auto rate : rates) {
        feeds[0]->set_target_rate(rate);
        at += 10;
        expect(pair.run_to(at), "a speed change within the budget keeps the session running");
    }
    for (net::PeerIndex peer = 0; peer < 2; ++peer)
        expect(pair.lives[peer]->frame().latest->clock().tactical_speed == double_speed,
            "every speed change within the budget applied on both peers");
    feeds[0]->set_target_rate(20); // One more speed change from this seat inside the same window.
    at += 10;
    expect(pair.run_to(at), "rate refusal keeps the shared session running");
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto frame = pair.lives[peer]->frame();
        expect(frame.latest->clock().tactical_speed == double_speed, "the change past the budget cannot change tactical speed on either peer");
        const auto errors = pair.lives[peer]->rejected_orders();
        expect(std::count_if(errors.begin(), errors.end(), [](const auto& error) {
            return error.message.find("Shared clock limit: speed changes") != std::string::npos
                && error.message.find("the next is allowed in") != std::string::npos;
        }) == 1, "both peers publish exactly one identical speed refusal naming the limit and the wait");
        const auto view = pair.matches[peer]->view();
        using Request = decltype(view.clock_refusals.front().request);
        expect(view.clock_refusals.size() == 2 && view.clock_refusals[0].seat == pair.humans[0]
                && view.clock_refusals[0].request == Request::pause && view.clock_refusals[1].seat == pair.humans[0]
                && view.clock_refusals[1].request == Request::speed
                && view.clock_refusals[0].completed_tick < view.clock_refusals[1].completed_tick,
            "HUD keeps the refused pause and the refused speed change of a seat apart, across skipped frames (#7992)");
    }
    // Owner online test 2026-11-17: the change back to 1x is never refused, even with this seat's budget spent, so the
    // seat that asked for fast forward can always end it. It is agreed state, equal on both peers.
    feeds[0]->set_target_rate(30);
    at += 10;
    expect(pair.run_to(at), "the 1x change keeps the session running");
    for (net::PeerIndex peer = 0; peer < 2; ++peer)
        expect(pair.lives[peer]->frame().latest->clock().tactical_speed == math::Fixed::from_raw(math::Fixed::scale),
            "the requester's 1x applies on both peers inside its spent speed window");
    expect(pair.run_to(1400), "the shared clock window expires while session ticks continue");
    feeds[0]->set_target_rate(20);
    expect(pair.run_to(1410), "the expired window admits another speed change");
    for (auto& live : pair.lives) live->stop();
    expect(pair.lives[0]->frame().latest->clock().tactical_speed != double_speed
        && pair.lives[0]->frame().latest->clock().tactical_speed == pair.lives[1]->frame().latest->clock().tactical_speed,
        "a permitted tactical speed applies equally to both peers");
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(),
        "strategic/child clock budget acceptance and refusal keep equal digests at every worker count");
}

void auto_resolve_uses_the_agreed_step(const std::array<std::size_t, 2> workers) {
    const auto initial = multiplayer_child_setup();
    Pair pair(initial, workers, LiveGameSession::Pacing::driven, 3000, 0);
    const auto services = child_services(initial, true);
    const auto configure = [services](LiveGameSession::Options& options) { options.services = services; };
    pair.start(0, configure); pair.start(1, configure);
    expect(pair.run_to(20), "auto-resolve completes inside the shared step");
    const auto a = pair.lives[0]->frame(); const auto b = pair.lives[1]->frame();
    expect(a.result && b.result && a.result == b.result && a.result->winner == 2,
        "both peers publish the same auto-resolved land result");
    expect(!a.conflict && !b.conflict && !a.battle && !b.battle, "land auto-resolve never creates a tactical child");
    for (auto& live : pair.lives) live->stop();
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "auto-resolve whole-game tick digests agree");
    static std::optional<std::vector<std::string>> reference_hashes;
    if (!reference_hashes) reference_hashes = pair.lives[0]->tick_hashes();
    else expect(pair.lives[0]->tick_hashes() == *reference_hashes, "auto-resolve digests equal the 1-worker run");
}

void child_requires_saved_multiplayer_setup() {
    const auto initial = versus_setup();
    Pair pair(initial, {1, 1}, LiveGameSession::Pacing::driven, 3000, 0);
    const auto services = child_services(initial, false);
    const auto configure = [services](LiveGameSession::Options& options) { options.services = services; };
    pair.start(0, configure); pair.start(1, configure);
    expect(pair.run_to(10), "a galaxy-only setup can still drive the galaxy");
    const auto pending = pair.lives[0]->frame().pending_conflict;
    if (!pending) throw std::runtime_error("missing pending conflict for setup refusal");
    for (net::PeerIndex peer = 0; peer < 2; ++peer)
        pair.order(peer, galactic::BattleChoice{pending->conflict.id, true});
    for (auto& live : pair.lives) live->advance_to(30);
    expect(until([&] { return pair.lives[0]->failure() && pair.lives[1]->failure(); }),
        "a child without persisted multiplayer mode fails on both peers");
    for (auto& live : pair.lives) {
        const auto failure = live->failure();
        expect(failure && failure->message.find("saved multiplayer") != std::string::npos,
            "the refusal names the missing saved setup mode");
    }
}

void conflicting_options_are_refused() {
    namespace cp = eawr::campaign;
    const auto initial = versus_setup();
    Pipes pipes(2);
    PipeTransport transport(pipes, 0);
    viewer::GalacticLanOptions lan;
    lan.seats = {{human_seats(initial)[0], true}, {human_seats(initial)[1], true}};
    viewer::GalacticLanMatch match(transport, lan);
    LiveGameSession::Options options;
    options.step_driver = match.driver();
    cp::ConflictRecord entry;
    entry.id = 77;
    options.entries.push_back({3, entry, {}, cp::ScriptRequirement::none});
    const auto started = LiveGameSession::start(initial, std::move(options));
    expect(!started && started.error().code == "EAWR-PLATFORM-0600", "local conflict entries cannot combine with a lockstep driver");
}

void presentation_barrier_is_refused() {
    Pair pair(versus_setup(), {1, 1}, LiveGameSession::Pacing::driven, 3000, 0);
    LiveGameSession::Options options;
    options.step_driver = pair.matches[0]->driver();
    options.await_presentation = true;
    const auto started = LiveGameSession::start(pair.setup, std::move(options));
    expect(!started && started.error().code == "EAWR-PLATFORM-0600"
        && started.error().message.find("presentation") != std::string::npos,
        "a lockstep presentation barrier is refused before starting a thread");
}

// #7853: any human seat saves, and a campaign whose host departed can still be saved by a survivor.
void load_and_continue(const galactic::GalacticSetup& setup, const std::filesystem::path& directory, const std::string& name,
    const std::string& label) {
    std::ifstream input(directory / (name + ".eawrsave"), std::ios::binary);
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    expect(!bytes.empty(), label + "the save file exists");
    if (bytes.empty()) return;
    const auto saved = require(eawr::checkpoint::parse_checkpoint(bytes));
    const auto resume = require(eawr::checkpoint::inspect_game_resume(saved));
    const eawr::platform::ThreadWorkerAdapter executor(1);
    auto restored = require(eawr::checkpoint::load_game_checkpoint(bytes, eawr::checkpoint::game_identities(setup), {}, executor));
    net::GalacticAdapterOptions options; options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter adapter(restored.session, executor, options);
    require(adapter.restore_network_state(resume.network_state));
    for (int step = 0; step < 3; ++step) {
        require(adapter.install(std::vector<net::SeatInput>{}));
        require(adapter.step());
    }
    expect(adapter.completed_tick() == resume.completed_tick + 3, label + "the loaded save continues");
}

void guest_saves_with_the_host_present() {
    auto setup = policy_setup(); galactic_test::mark_multiplayer(setup);
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-guest-save-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    Pair pair(setup, {2, 2}, LiveGameSession::Pacing::driven, 3000, 0);
    std::filesystem::create_directories(directory);
    pair.start(0, [&](auto& options) { options.saves.directory = (directory / "host").string(); });
    pair.start(1, [&](auto& options) { options.saves.directory = (directory / "guest").string(); });
    expect(pair.run_to(5), "guest save fixture starts");
    pair.order(0, galactic::DebugSetPlanetOwner{setup.planets[3].id, 1});
    eawr::platform::LiveSaveRequest request; request.seat = pair.humans[1]; request.name = "guest";
    const auto token = pair.lives[1]->request_save(request);
    expect(token != 0 && pair.lives[1]->save_outcomes().back().phase != eawr::platform::LiveSavePhase::rejected,
        "a guest seat may request a save");
    expect(pair.run_to(60), "the save barrier releases and both peers continue");
    expect(pair.lives[1]->wait_save(token, 10s), "the guest's disk job settles");
    const auto outcomes = pair.lives[1]->save_outcomes();
    expect(outcomes.size() == 1 && outcomes.front().phase == eawr::platform::LiveSavePhase::completed,
        "the guest publishes its own save");
    expect(pair.lives[0]->save_outcomes().empty() && !std::filesystem::exists(directory / "host" / "guest.eawrsave"),
        "the host publishes nothing for a guest's request");
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "a guest save keeps both peers in digest agreement");
    expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), "a guest save fails neither peer");
    // The host saves afterwards the same way.
    request.seat = pair.humans[0]; request.name = "host";
    const auto host_token = pair.lives[0]->request_save(request);
    expect(pair.run_to(110) && pair.lives[0]->wait_save(host_token, 10s), "host and guest saves both work in one match");
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "two saves keep both peers in digest agreement");
    load_and_continue(setup, directory / "guest", "guest", "guest save: ");
    load_and_continue(setup, directory / "host", "host", "host save: ");
}

void guest_saves_after_the_host_drops() {
    auto setup = policy_setup(); galactic_test::mark_multiplayer(setup);
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-orphan-save-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    Pair pair(setup, {2, 2}, LiveGameSession::Pacing::driven, 3000, 0);
    std::filesystem::create_directories(directory);
    pair.start(0);
    pair.start(1, [&](auto& options) { options.saves.directory = (directory / "guest").string(); });
    expect(pair.run_to(20), "host-drop fixture runs");
    pair.lives[0]->stop();
    {
        const std::lock_guard lock(pair.pipes.mutex);
        pair.pipes.open_[0] = false;
    }
    pair.lives[1]->advance_to(70);
    guest_continues_alone(pair);
    expect(pair.lives[1]->wait_for(70, 30s) && !pair.lives[1]->failure(), "the guest survives the host's departure");
    eawr::platform::LiveSaveRequest request; request.seat = pair.humans[1]; request.name = "orphan";
    const auto token = pair.lives[1]->request_save(request);
    expect(token != 0 && pair.lives[1]->save_outcomes().back().phase != eawr::platform::LiveSavePhase::rejected,
        "the surviving guest may request a save");
    pair.lives[1]->advance_to(120);
    expect(pair.lives[1]->wait_for(120, 30s) && !pair.lives[1]->failure(), "the guest keeps running through the save barrier");
    expect(pair.lives[1]->wait_save(token, 10s), "the survivor's disk job settles");
    const auto outcomes = pair.lives[1]->save_outcomes();
    expect(outcomes.size() == 1 && outcomes.front().phase == eawr::platform::LiveSavePhase::completed,
        "a survivor saves the campaign after the host dropped");
    load_and_continue(setup, directory / "guest", "orphan", "survivor save: ");
}

void saves_are_agreed() {
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool disk_failure : {false, true}) {
        auto setup = policy_setup(); galactic_test::mark_multiplayer(setup);
        // A directory of its own per run (#6640): a fixed /tmp name collides with a stale file of another user or run.
        // It is declared before the pair so it is removed after both peers have stopped writing.
        const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-agreed-save-" + std::to_string(workers)
            + (disk_failure ? "-failure-" : "-success-") + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        struct RemoveAtExit {
            std::filesystem::path path;
            ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
        } remove_directory{directory};
        // #8828: each peer's per-save log lines, read after both peers stop.
        std::mutex save_log_mutex; std::array<std::vector<std::string>, 2> save_lines;
        Pair pair(setup, {workers, workers}, LiveGameSession::Pacing::driven, 3000, 0, net::max_session_ticks,
            net::GalacticClockPolicy::limited, [&](viewer::GalacticLanOptions& options, const net::PeerIndex peer) {
                options.diagnostic_sink = [&, peer](const std::string_view line) {
                    if (line.rfind("EAWR-SAVE-", 0) != 0) return;
                    const std::lock_guard lock(save_log_mutex);
                    save_lines[peer].emplace_back(line);
                };
            });
        std::filesystem::create_directories(directory);
        const auto output = disk_failure ? directory / "regular-file" : directory;
        if (disk_failure) { std::ofstream block(output); block << "this is not a directory"; }
        else std::filesystem::remove(output / "agreed.eawrsave");
        eawr::mods::ModDescription host_mods{true, {{eawr::mods::DescriptionKeyKind::workshop, "workshop:1", "Host", {}, {}}}};
        const auto captured_host_mods = host_mods;
        const eawr::mods::ModDescription joiner_mods{true, {{eawr::mods::DescriptionKeyKind::mods_folder, "mods:Other", "Other", {}, {}}}};
        pair.start(0, [&](auto& options) { options.saves.directory = output.string(); options.saves.mounted_mods = host_mods; });
        pair.start(1, [&](auto& options) { options.saves.directory = (directory / "joiner").string(); options.saves.mounted_mods = joiner_mods; });
        host_mods.entries.clear();
        expect(pair.run_to(5), "save agreement fixture starts");
        // Both seats already own future input; no accepted command may be lost
        // or serialized as the host's private queue while capture drains it.
        pair.order(0, galactic::DebugSetPlanetOwner{setup.planets[3].id, 1});
        pair.order(1, galactic::DebugSetPlanetOwner{setup.planets[4].id, 2});
        pair.order(0, galactic::SetSpeed{false, double_speed});
        pair.order(0, galactic::PauseGalaxy{});
        eawr::platform::LiveSaveRequest request; request.seat = pair.humans[0]; request.name = "agreed";
        const auto work_before = eawr::core::work::Snapshot::take();
        const auto token = pair.lives[0]->request_save(request);
        expect(pair.run_to(60), "save barrier releases and both peers continue");
        expect(pair.lives[0]->wait_save(token, 10s), "asynchronous host disk job settles");
        {   // #8828: one agreed save is one capture, one boundary, one commitment and one container write per peer, plus the
            // writer's file write; nothing is parsed again (it was 3 parses, 4 boundaries and 4 commitments for two peers).
            using Work = eawr::core::work::Kind;
            const auto work_after = eawr::core::work::Snapshot::take();
            expect(work_after.since(work_before, Work::game_capture) == 2 && work_after.since(work_before, Work::history_frontier) == 2
                && work_after.since(work_before, Work::capture_commitment) == 2 && work_after.since(work_before, Work::checkpoint_parse) == 0
                && work_after.since(work_before, Work::checkpoint_write) == 3,
                "an agreed save does its capture, boundary and commitment once per peer and parses nothing (workers "
                    + std::to_string(workers) + ")");
        }
        const auto outcomes = pair.lives[0]->save_outcomes();
        expect(outcomes.size() == 1 && outcomes.front().phase == (disk_failure ? eawr::platform::LiveSavePhase::failed
            : eawr::platform::LiveSavePhase::completed), "disk failure reports failure independently of canonical capture");
        expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "save and disk failure preserve two-peer digest agreement");
        if (!disk_failure) {
            std::ifstream input(output / "agreed.eawrsave", std::ios::binary);
            std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
            const auto saved = require(eawr::checkpoint::parse_checkpoint(bytes));
            expect(require(eawr::checkpoint::inspect_game_mods(saved)) == captured_host_mods,
                "host publication retains its mounted snapshot despite later source changes and different joiner metadata");
            const auto resume = require(eawr::checkpoint::inspect_game_resume(saved));
            expect(resume.completed_tick == outcomes.front().completed_tick && resume.completed_tick > 5,
                "host publishes the agreed drained barrier, after all admitted future input");
            expect(!std::any_of(saved.sections.begin(), saved.sections.end(), [](const auto& section) { return section.id == 0x8001; }),
                "multiplayer save never serializes a private inbox");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto restored = require(eawr::checkpoint::load_game_checkpoint(bytes, eawr::checkpoint::game_identities(setup), {}, executor));
            expect(restored.work.resimulated_ticks == 0, "agreed player file restores the exact owner without history simulation");
            net::GalacticAdapterOptions options; options.clock_policy = net::GalacticClockPolicy::limited;
            net::GalacticSessionAdapter adapter(restored.session, executor, options);
            require(adapter.restore_network_state(resume.network_state));
            static constexpr char digits[] = "0123456789abcdef";
            std::string monitor_hash;
            for (const auto byte : resume.monitor_digest) { monitor_hash += digits[byte >> 4U]; monitor_hash += digits[byte & 15U]; }
            expect(adapter.state_hash() == monitor_hash, "initial network hash retains saved speed/debounce history and pause actor");
        }
        pair.order(0, galactic::DebugSetPlanetOwner{setup.planets[5].id, 1});
        expect(pair.run_to(80), "ordinary admission resumes after successful and failed disk publication");
        const auto recovery_anchor = pair.matches[0]->view().recovery_anchor;
        expect(recovery_anchor.has_value(), "agreed capture opens recovery independently of player disk success");
        if (recovery_anchor) {
            auto query = pair.matches[0]->recovery_package(1, {*recovery_anchor, pair.humans[1]});
            expect(query.wait_for(5s) == std::future_status::ready, "live owner answers a checkpoint recovery query without a gameplay tick");
            if (query.wait_for(0s) == std::future_status::ready) {
                auto package = require(query.get());
                expect(package.bytes && !package.bytes->empty() && package.session_frontier && !package.session_frontier->future.empty()
                    && package.checkpoint.completed_tick < 80
                    && package.frontier.completed_tick == 80 && package.ticks.size() == 80 - package.checkpoint.completed_tick,
                    "source retains the agreed checkpoint and every completed sealed row after it");
                {   // Hot join PR S (G3): a returner whose own anchor is older than this agreed base is still served.
                    auto older = *recovery_anchor;
                    older.completed_tick = package.checkpoint.completed_tick > 0 ? package.checkpoint.completed_tick - 1 : 0;
                    auto older_query = pair.matches[0]->recovery_package(1, {older, pair.humans[1]});
                    expect(older_query.wait_for(5s) == std::future_status::ready, "the live source answers an older anchor");
                    if (older_query.wait_for(0s) == std::future_status::ready) {
                        const auto served = older_query.get();
                        expect(served && served.value().checkpoint.completed_tick == package.checkpoint.completed_tick,
                            "an anchor older than the agreed base of the same lineage and epoch is served from the agreed base");
                    }
                }
                if (workers == 1 && !disk_failure) {
                    // Let each producer finish its already reachable sealed
                    // horizon before proving a publication frontier.
                    for (unsigned attempt = 0; attempt < 100; ++attempt) {
                        const auto through = package.frontier.completed_tick + package.session_frontier->input_delay + 1;
                        if (std::all_of(package.session_frontier->peers.begin(), package.session_frontier->peers.end(),
                            [through](const auto& row) { return row.next_seal >= through; })) break;
                        auto next = pair.matches[0]->recovery_package(1, {*recovery_anchor, pair.humans[1]});
                        expect(next.wait_for(5s) == std::future_status::ready, "source settles the final sealed horizon query");
                        package = require(next.get());
                    }
                    const net::GalacticRecoveryWorker::Restore restore = [identities = eawr::checkpoint::game_identities(setup)](const auto& offered)
                        -> eawr::core::Result<std::unique_ptr<net::SessionAdapter>> {
                        const eawr::sim::InlineExecutor inline_executor;
                        eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none;
                        auto restored = eawr::checkpoint::load_game_checkpoint(*offered.bytes, identities, load, inline_executor);
                        if (!restored) return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::failure(restored.error());
                        auto game = std::make_shared<eawr::campaign::GameSession>(std::move(restored).value().session);
                        auto executor = std::make_shared<eawr::platform::ThreadWorkerAdapter>(1);
                        net::GalacticAdapterOptions options; options.clock_policy = net::GalacticClockPolicy::limited;
                        auto adapter = net::GalacticSessionAdapter::owned(std::move(game), std::move(executor), options);
                        if (!adapter) return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::failure(adapter.error());
                        return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::move(adapter).value());
                    };
                    const auto log_bytes = require(net::encode_galactic_recovery_log(package));
                    const auto digest = eawr::core::sha256(log_bytes);
                    const std::vector<net::GalacticRecoveryProof> proofs{{0, package.frontier, digest}, {1, package.frontier, digest}};
                    net::GalacticRecoveryWorker refused_worker;
                    expect(refused_worker.start(package, restore) == net::GalacticRecoveryRefusal::none, "private publication candidate starts");
                    std::optional<net::GalacticRecoveryWorker::Result> refused_candidate;
                    expect(until([&] { refused_candidate = refused_worker.take(package.frontier); return refused_candidate.has_value(); }),
                        "private publication candidate catches up");
                    if (!refused_candidate) throw std::runtime_error("missing recovery candidate");
                    auto refused_publication = pair.matches[0]->publish_recovery(package, std::move(*refused_candidate), {proofs.front()});
                    expect(refused_publication.wait_for(5s) == std::future_status::ready
                        && refused_publication.get() == net::GalacticRecoveryRefusal::seat_binding,
                        "missing all-peer proof refuses before changing either live owner");
                    std::array<net::GalacticRecoveryWorker, 2> catchup;
                    std::array<std::optional<net::GalacticRecoveryWorker::Result>, 2> candidates;
                    for (std::size_t peer = 0; peer < 2; ++peer)
                        expect(catchup[peer].start(package, restore) == net::GalacticRecoveryRefusal::none, "each peer stages a private exact owner");
                    expect(until([&] {
                        for (std::size_t peer = 0; peer < 2; ++peer) if (!candidates[peer]) candidates[peer] = catchup[peer].take(package.frontier);
                        return candidates[0].has_value() && candidates[1].has_value();
                    }), "both private owners reach the independently proved frontier");
                    std::array<std::future<net::GalacticRecoveryRefusal>, 2> decisions;
                    for (std::size_t peer = 0; peer < 2; ++peer) {
                        if (!candidates[peer]) throw std::runtime_error("missing peer recovery candidate");
                        decisions[peer] = pair.matches[peer]->publish_recovery(package, std::move(*candidates[peer]), proofs);
                    }
                    for (auto& decision : decisions)
                        expect(decision.wait_for(5s) == std::future_status::ready && decision.get() == net::GalacticRecoveryRefusal::none,
                            "the owner and corresponding lockstep frontier publish atomically after every proof");
                    expect(pair.run_to(90), "both recovered live owners continue from N to N+k with accepted future input intact");
                }
            }
            auto wrong = pair.matches[0]->recovery_package(1, {*recovery_anchor, pair.humans[0]});
            expect(wrong.wait_for(5s) == std::future_status::ready, "wrong-seat recovery query settles");
            if (wrong.wait_for(0s) == std::future_status::ready) {
                const auto refused_query = wrong.get();
                expect(!refused_query && refused_query.error().message == "authenticated_seat_mismatch",
                    "source refuses a different saved seat without aborting the live match");
            }
        }
        for (auto& live : pair.lives) live->stop();
        expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "post-save input retains peer equality");
        expect(!std::filesystem::exists(directory / "joiner" / "agreed.eawrsave"), "joiner never publishes the host player file");
        {   // #8828: every peer logs exactly one line for the save, with every phase; only the writer's carries the disk write.
            const std::lock_guard lock(save_log_mutex);
            for (std::size_t peer = 0; peer < 2; ++peer) {
                expect(save_lines[peer].size() == 1, "peer " + std::to_string(peer) + " logs one save line (workers " + std::to_string(workers) + ")");
                if (save_lines[peer].size() != 1) continue;
                const auto& line = save_lines[peer].front();
                if (workers == 1 && !disk_failure) std::cerr << "save line, peer " << peer << " (2-seat loopback): " << line << std::endl;
                expect(line.rfind(std::string(eawr::platform::save_log::agreed) + " ", 0) == 0, "the line carries the registered save code");
                for (const char* field : {"seat=", "tick=", "epoch=", "attempt=1", "leader=0", "voters=2", "bytes=", "begin_to_cutoff_ms=",
                        "cutoff_to_limit_ms=", "capture_ms=", "recording_ms=", "replay_ms=", "sections_ms=", "frontier_ms=", "hash_ms=",
                        "scripts_ms=", "ai_ms=", "owner_ms=", "resume_ms=", "serialise_ms=", "proof_wait_ms=", "release_wait_ms=",
                        "commit_ms=", "total_ms=", "slowest_peer=", "slowest_proof_ms=", "frames_out_per_peer=", "frames_in=", "peers=0:", ",1:"})
                    expect(line.find(field) != std::string::npos, "the save line of peer " + std::to_string(peer) + " carries " + field);
                const bool writer = peer == 0;
                expect(line.find(" requester=" + std::to_string(request.seat.value) + " ") != std::string::npos,
                    "both peers name the requesting seat");
                expect(line.find(writer ? " file=\"agreed.eawrsave\" " : " file=none ") != std::string::npos,
                    "only the requester has a local manual filename, even on write failure");
                expect((line.find("role=writer") != std::string::npos) == writer, "only the requesting peer is the writer");
                expect((line.find("publish_ms=none") == std::string::npos) == (writer && !disk_failure),
                    "only the line of a written file carries the publish and disk times");
                expect((line.find(" write_failed=\"EAWR-SAVE-0101: ") != std::string::npos) == (writer && disk_failure),
                    "a file that could not be written is named in the writer's line");
            }
        }
    }
}

// #8806: reads one "Auto Save" of a peer's own directory, waiting for its disk thread. A copy has no save outcome to wait on.
std::vector<std::uint8_t> autosave_state(const std::filesystem::path& directory, const std::string& who) {
    const auto file = directory / "Auto Save.eawrsave";
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!std::filesystem::exists(file) && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
    const auto bytes = eawr::platform::read_saved_game_bytes(directory.string(), "Auto Save");
    expect(static_cast<bool>(bytes), who + " holds an autosave that reads back");
    if (!bytes) return {};
    const auto container = eawr::checkpoint::parse_checkpoint(bytes.value());
    expect(container && eawr::checkpoint::inspect_game_resume(container.value()), who + "'s autosave carries resumable multiplayer state");
    if (!container) return {};
    // Everything but the peer's own optional sections (mounted mods, hints, campaign and seating rows) must be the agreed state.
    std::vector<std::uint8_t> agreed;
    for (const auto& section : container.value().sections) {
        if (!section.required || section.id == static_cast<std::uint16_t>(eawr::checkpoint::SectionId::mod_list)) continue;
        agreed.push_back(static_cast<std::uint8_t>(section.id));
        agreed.insert(agreed.end(), section.bytes.begin(), section.bytes.end());
    }
    return agreed;
}

// The lowest active human seat writes the reserved autosave when the conflict prompt opens. The request is a lockstep seat
// order issued from the lockstep loop (the single-player producer never runs under a step driver), so both peers agree on the
// capture tick. `choose_at_once` makes both seats choose Begin the moment the prompt opens: the save must still come first.
void multiplayer_prebattle_autosave(const bool choose_at_once) {
    const auto initial = multiplayer_child_setup();
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-prebattle-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    Pair pair(initial, {1, 1}, LiveGameSession::Pacing::driven, 3000, 0, net::max_session_ticks,
        net::GalacticClockPolicy::unrestricted);
    std::filesystem::create_directories(directory);
    const auto services = child_services(initial, false);
    eawr::checkpoint::NameRecord record;
    record.planets = {{1, "Mod_World"}}; record.factions = {{1, 1, "Mod_Faction"}};
    services->save_names = std::make_shared<const eawr::platform::SaveNames>(record);
    pair.start(0, [&](auto& options) { options.services = services; options.saves.directory = directory.string(); });
    pair.start(1, [&](auto& options) { options.services = services; options.saves.directory = (directory / "joiner").string(); });
    expect(pair.run_to(10), "autosave fixture reaches the shared conflict prompt");
    const auto pending = pair.lives[0]->frame().pending_conflict;
    expect(pending && pair.lives[1]->frame().pending_conflict, "both peers publish the pending conflict");
    if (!pending) return;
    const auto outcomes = [&] { return pair.lives[0]->save_outcomes(); };
    const auto report = [&](const char* where) {
        std::cerr << "autosave " << (choose_at_once ? "same-tick" : "later-choice") << " " << where << ": host tick "
            << pair.lives[0]->completed_tick() << " guest tick " << pair.lives[1]->completed_tick() << " outcomes " << outcomes().size();
        for (const auto& row : outcomes()) std::cerr << " [" << row.name << " phase " << static_cast<int>(row.phase) << " tick "
            << row.completed_tick << (row.diagnostic ? " " + row.diagnostic->code + ": " + row.diagnostic->message : std::string{}) << "]";
        for (const auto& error : pair.lives[0]->rejected_orders()) std::cerr << " rejected " << error.code << ": " << error.message;
        std::cerr << " file " << std::filesystem::exists(directory / "Auto Save.eawrsave") << std::endl;
    };
    const auto choose = [&] {
        pair.order(0, galactic::BattleChoice{pending->conflict.id, true});
        pair.order(1, galactic::BattleChoice{pending->conflict.id, true});
    };
    if (choose_at_once) {
        choose();
        expect(pair.run_to(40), "the battle begins and both peers continue after the autosave");
    } else {
        // Ticks pass with the prompt open: the save is requested and completes without any choice.
        expect(pair.run_to(40) && pair.lives[0]->frame().pending_conflict, "the prompt stays open while the autosave runs");
    }
    const auto requested = outcomes();
    const bool settled = requested.size() == 1 && pair.lives[0]->wait_save(requested.front().token, 10s);
    expect(settled, "the host requests one prebattle autosave");
    const auto written_outcomes = outcomes();
    const bool on_disk = !written_outcomes.empty() && written_outcomes.front().phase == eawr::platform::LiveSavePhase::completed
        && std::filesystem::exists(directory / "Auto Save.eawrsave");
    expect(on_disk, "the autosave reaches disk");
    if (!settled || !on_disk) report("autosave not written");
    expect(pair.lives[1]->save_outcomes().empty(), "a guest requests no autosave of its own");
    // The file written by this code reads back as a resumable multiplayer checkpoint (the lobby's restore path).
    const auto written = eawr::platform::read_saved_game_bytes(directory.string(), "Auto Save");
    expect(static_cast<bool>(written), "the autosave file reads back");
    if (written) {
        const auto slot = eawr::platform::read_save_slot(directory.string(), "Auto Save");
        const auto on_disk = std::filesystem::file_size(directory / "Auto Save.eawrsave");
        expect(slot && slot.value().bytes == written.value().size() && on_disk < written.value().size(),
            "MP save transfer advertises exactly the decoded bytes sent, independently of the smaller disk file");
        const auto container = eawr::checkpoint::parse_checkpoint(written.value());
        expect(static_cast<bool>(container) && static_cast<bool>(eawr::checkpoint::inspect_game_resume(container.value())),
            "the autosave parses and carries resumable multiplayer state");
    }
    if (choose_at_once) expect(static_cast<bool>(pair.lives[0]->frame().battle), "the battle began after the autosave");
    else {
        choose();
        expect(pair.run_to(50), "the battle begins and both peers continue after the autosave");
    }
    expect(outcomes().size() == 1, "one autosave per conflict");
    // #8806: the guest keeps its own file of the same agreed state, so the campaign can go on without the host's machine.
    const auto host_state = autosave_state(directory, "the host"), guest_state = autosave_state(directory / "joiner", "the guest");
    expect(!host_state.empty() && host_state == guest_state, "host and guest hold the same agreed autosave");
    const auto copy_bytes = eawr::platform::read_saved_game_bytes((directory / "joiner").string(), "Auto Save");
    const auto copy = copy_bytes ? eawr::checkpoint::parse_checkpoint(copy_bytes.value())
                                 : eawr::core::Result<eawr::checkpoint::Checkpoint>::failure(copy_bytes.error());
    expect(copy && copy.value().find(eawr::checkpoint::SectionId::name_record), "the guest's copy carries the name record");
    expect(pair.lives[1]->save_outcomes().empty() && pair.lives[1]->rejected_orders().empty(),
        "the guest's copy shows no save outcome and no refusal");
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "the autosave barrier keeps two-peer digest agreement");
    for (auto& live : pair.lives) live->stop();
}

// #8806: a peer whose disk refuses its autosave copy names the error in its save log line; the requester's file and the match are untouched.
void prebattle_autosave_copy_failure_stays_local() {
    const auto initial = multiplayer_child_setup();
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-prebattle-copy-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::array<std::vector<std::string>, 2> lines; // each written by its peer's session thread, read after stop()
    Pair pair(initial, {1, 1}, LiveGameSession::Pacing::driven, 3000, 0, net::max_session_ticks,
        net::GalacticClockPolicy::unrestricted, [&](auto& options, const net::PeerIndex peer) {
            options.diagnostic_sink = [&, peer](const std::string_view line) {
                if (line.rfind("EAWR-SAVE-", 0) == 0) lines[peer].emplace_back(line);
            };
        });
    std::filesystem::create_directories(directory);
    { std::ofstream block(directory / "regular-file"); block << "this is not a directory"; }
    const auto services = child_services(initial, false);
    pair.start(0, [&](auto& options) { options.services = services; options.saves.directory = (directory / "host").string(); });
    pair.start(1, [&](auto& options) { options.services = services; options.saves.directory = (directory / "regular-file").string(); });
    expect(pair.run_to(40) && pair.lives[0]->frame().pending_conflict, "the prompt stays open while the autosave runs");
    expect(!autosave_state(directory / "host", "the host").empty(), "the host's autosave is written");
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (pair.lives[1]->rejected_orders().empty() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
    expect(pair.lives[1]->rejected_orders().size() == 1 && pair.lives[1]->save_outcomes().empty(),
        "the guest reports its failed copy once and shows no save of its own");
    pair.order(0, galactic::BattleChoice{pair.lives[0]->frame().pending_conflict->conflict.id, true});
    pair.order(1, galactic::BattleChoice{pair.lives[0]->frame().pending_conflict->conflict.id, true});
    expect(pair.run_to(60) && !pair.lives[0]->failure() && !pair.lives[1]->failure(), "the battle begins on both peers");
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "a failed copy keeps two-peer digest agreement");
    for (auto& live : pair.lives) live->stop();
    for (const auto& peer : lines)
        expect(peer.size() == 1 && peer.front().find(" requester=" + std::to_string(pair.humans[0].value)
            + " file=\"Auto Save.eawrsave\" ") != std::string::npos, "each copy names the requesting seat and reserved filename");
    expect(lines[0].size() == 1 && lines[0].front().find("write_failed") == std::string::npos
        && lines[0].front().find("disk_ms=none") == std::string::npos, "the host's line shows its disk write");
    expect(lines[1].size() == 1 && lines[1].front().find("publish_ms=none disk_ms=none write_failed=\"EAWR-SAVE-0101: ") != std::string::npos,
        "the guest's one line names the failed copy and shows no times: " + (lines[1].empty() ? std::string("no line") : lines[1].front()));
}

// One reserved autosave per prompt holds across a writer departure: the guest becomes the lowest active human seat, but the
// executed autosave (from any seat, on every peer) already covers the open prompt, so the guest writes none of its own.
void prebattle_autosave_is_not_repeated_after_the_writer_leaves() {
    auto initial = multiplayer_child_setup();
    // A departure needs a configured seat-control fallback (WGS-P04): the leaving human side becomes AI.
    initial.seat_control.emplace();
    initial.seat_control->teams.push_back({1, {1}, false});
    initial.seat_control->teams.push_back({2, {2}, false});
    for (std::uint32_t player = 1; player <= 3; ++player)
        initial.seat_control->controllers.push_back({player,
            player <= 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-prebattle-leave-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    Pair pair(initial, {1, 1}, LiveGameSession::Pacing::driven, 3000, 0, net::max_session_ticks,
        net::GalacticClockPolicy::unrestricted);
    std::filesystem::create_directories(directory);
    const auto services = child_services(initial, false);
    pair.start(0, [&](auto& options) { options.services = services; options.saves.directory = directory.string(); });
    pair.start(1, [&](auto& options) { options.services = services; options.saves.directory = (directory / "joiner").string(); });
    expect(pair.run_to(40) && pair.lives[0]->frame().pending_conflict && pair.lives[1]->frame().pending_conflict,
        "the prompt is open on both peers while the writer's autosave runs");
    const auto written = pair.lives[0]->save_outcomes();
    expect(written.size() == 1 && pair.lives[0]->wait_save(written.front().token, 10s), "the writer saved the prompt once");
    pair.lives[0]->stop();
    {
        const std::lock_guard lock(pair.pipes.mutex);
        pair.pipes.open_[0] = false;
    }
    pair.lives[1]->advance_to(160);
    guest_continues_alone(pair);
    const bool survived = pair.lives[1]->wait_for(160, 30s) && !pair.lives[1]->failure();
    expect(survived, "the guest survives the writer's departure" + (pair.lives[1]->failure()
        ? std::string(": ") + pair.lives[1]->failure()->message : std::string(": no failure, tick stalled")));
    expect(static_cast<bool>(pair.lives[1]->frame().pending_conflict), "the prompt is still open after the departure");
    expect(pair.lives[1]->save_outcomes().empty(), "the next writer does not save the same prompt again");
    expect(!autosave_state(directory / "joiner", "the remaining peer").empty(), "the remaining peer can resume from its own autosave");
    pair.lives[1]->stop();
}

// A save request the lockstep driver refuses before it reaches the sealed input settles as rejected. Left as requested it
// would hold every later save of this peer as already in progress (manual saves included).
void refused_lockstep_save_does_not_block_later_saves() {
    class Driver final : public eawr::platform::LiveGameStepDriver {
    public:
        std::atomic_bool refuse_saves{true};
        [[nodiscard]] bool may_save(eawr::sim::SeatId) const noexcept override { return true; }
        eawr::core::Result<std::optional<eawr::campaign::GameTick>> step(
            eawr::platform::LiveGameStepContext& context, std::span<const eawr::platform::LiveGameOrder> orders, std::uint64_t) override {
            using Result = eawr::core::Result<std::optional<eawr::campaign::GameTick>>;
            for (const auto& order : orders)
                if (refuse_saves.load() && std::holds_alternative<galactic::SaveRequest>(order.payload))
                    context.refuse(order, eawr::core::Diagnostic{"EAWR-PLATFORM-0600", eawr::core::Severity::error, "seat departed or agreement pending", {}, {}, {}, {}});
            if (!context.advance_allowed) return Result::success({});
            auto tick = context.game.step(context.executor);
            if (!tick) return Result::failure(tick.error());
            return Result::success(std::move(tick).value());
        }
    };
    const auto setup = policy_setup();
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-refused-save-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::filesystem::create_directories(directory);
    auto driver = std::make_shared<Driver>();
    LiveGameSession::Options options; options.workers = 1; options.pacing = LiveGameSession::Pacing::driven;
    options.step_driver = driver; options.saves.directory = directory.string();
    auto live = require(LiveGameSession::start(setup, std::move(options)));
    eawr::platform::LiveSaveRequest request; request.seat = human_seats(setup).front(); request.name = "manual";
    const auto first = live->request_save(request);
    expect(first != 0 && live->wait_save(first, 10s), "a save refused before the sealed input settles");
    const auto settled = live->save_outcomes();
    expect(settled.size() == 1 && settled.front().phase == eawr::platform::LiveSavePhase::rejected,
        "the refused lockstep save request is rejected, not left requested");
    driver->refuse_saves = false;
    const auto second = live->request_save(request);
    const auto outcomes = live->save_outcomes();
    const auto row = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& outcome) { return outcome.token == second; });
    expect(second != first && row != outcomes.end() && row->phase == eawr::platform::LiveSavePhase::requested,
        "a later save is not refused as already in progress");
    live->stop();
}

// #7852: a prebattle autosave the session refuses (the prompt is not open: Begin already staged the battle, or no conflict)
// ends rejected and does not hold later saves; and a prebattle autosave told to retry is dropped once its prompt is gone,
// while an ordinary save asked to retry stays requested.
class SaveSeamDriver final : public eawr::platform::LiveGameStepDriver {
public:
    std::atomic_bool forward_to_sim{false}, answer_retry{false};
    [[nodiscard]] bool may_save(eawr::sim::SeatId) const noexcept override { return true; }
    std::optional<eawr::platform::AgreedGameSave> take_agreed_save() override {
        if (!answer_retry.load() || !asked) return {};
        answer_retry = false;
        eawr::platform::AgreedGameSave saved;
        saved.event.producer = seat; saved.event.value = slot;
        saved.failure = eawr::core::Diagnostic{"EAWR-NET-1700", eawr::core::Severity::error, "Save failed: overlaps capture", {}, {}, {}, {}};
        saved.retry = true;
        return saved;
    }
    eawr::core::Result<std::optional<eawr::campaign::GameTick>> step(
        eawr::platform::LiveGameStepContext& context, std::span<const eawr::platform::LiveGameOrder> orders, std::uint64_t) override {
        using Result = eawr::core::Result<std::optional<eawr::campaign::GameTick>>;
        for (const auto& order : orders) {
            const auto* save = std::get_if<galactic::SaveRequest>(&order.payload);
            if (!save) continue;
            seat = order.seat; slot = static_cast<std::uint64_t>(save->slot); asked = true;
            if (forward_to_sim.load()) {
                auto sent = context.game.submit({{context.game.completed_tick() + 1, order.seat, ++sequence}, order.payload});
                if (!sent) return Result::failure(sent.error());
            }
        }
        if (!context.advance_allowed) return Result::success({});
        auto tick = context.game.step(context.executor);
        if (!tick) return Result::failure(tick.error());
        return Result::success(std::move(tick).value());
    }
    eawr::sim::SeatId seat{};
    std::uint64_t slot{}, sequence{};
    std::atomic_bool asked{false};
};

void sim_refused_prebattle_autosave_is_rejected_and_frees_later_saves() {
    const auto setup = policy_setup();
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-sim-refused-save-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::filesystem::create_directories(directory);
    auto driver = std::make_shared<SaveSeamDriver>();
    driver->forward_to_sim = true;
    LiveGameSession::Options options; options.workers = 1; options.pacing = LiveGameSession::Pacing::driven;
    options.step_driver = driver; options.saves.directory = directory.string();
    auto live = require(LiveGameSession::start(setup, std::move(options)));
    eawr::platform::LiveSaveRequest request; request.seat = human_seats(setup).front(); request.name = "Auto Save";
    request.autosave = true; request.prebattle = true;
    const auto first = live->request_save(request);
    live->advance_to(5);
    expect(first != 0 && live->wait_save(first, 10s), "the session-refused prebattle autosave settles");
    const auto settled = live->save_outcomes();
    expect(settled.size() == 1 && settled.front().phase == eawr::platform::LiveSavePhase::rejected,
        "a prebattle autosave refused by the session (no open prompt) ends rejected, not requested");
    request.autosave = false; request.prebattle = false; request.name = "manual";
    const auto second = live->request_save(request);
    const auto outcomes = live->save_outcomes();
    const auto row = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& outcome) { return outcome.token == second; });
    expect(row != outcomes.end() && row->phase == eawr::platform::LiveSavePhase::requested,
        "a later save is not refused as already in progress");
    live->stop();
}

void prebattle_autosave_retry_is_dropped_when_its_prompt_is_gone() {
    const auto setup = policy_setup();
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-retry-save-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::filesystem::create_directories(directory);
    for (const bool prebattle : {true, false}) {
        auto driver = std::make_shared<SaveSeamDriver>();
        LiveGameSession::Options options; options.workers = 1; options.pacing = LiveGameSession::Pacing::driven;
        options.step_driver = driver; options.saves.directory = directory.string();
        auto live = require(LiveGameSession::start(setup, std::move(options)));
        eawr::platform::LiveSaveRequest request; request.seat = human_seats(setup).front(); request.name = "retry";
        request.autosave = prebattle; request.prebattle = prebattle;
        const auto token = live->request_save(request);
        live->advance_to(3);
        for (unsigned wait = 0; wait < 1000 && !driver->asked; ++wait) std::this_thread::sleep_for(5ms);
        expect(driver->asked, "the driver saw the save request");
        driver->answer_retry = true;
        live->advance_to(8);
        expect(live->wait_for(8, 10s), "the live session keeps running through the retry answer");
        const auto outcomes = live->save_outcomes();
        const auto row = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& outcome) { return outcome.token == token; });
        expect(row != outcomes.end(), "the save row exists");
        if (row != outcomes.end())
            expect(row->phase == (prebattle ? eawr::platform::LiveSavePhase::rejected : eawr::platform::LiveSavePhase::requested),
                prebattle ? "a retried prebattle autosave is dropped once its prompt is gone"
                          : "an ordinary save asked to retry stays requested");
        live->stop();
    }
}

void recovered_owner_publishes_at_boundary() {
    class Driver final : public eawr::platform::LiveGameStepDriver {
    public:
        std::shared_ptr<eawr::campaign::GameSession> replacement;
        std::atomic_bool published{}, refused_wrong_boundary{};
        eawr::core::Result<std::optional<eawr::campaign::GameTick>> step(
            eawr::platform::LiveGameStepContext& context, std::span<const eawr::platform::LiveGameOrder>, std::uint64_t) override {
            using Result = eawr::core::Result<std::optional<eawr::campaign::GameTick>>;
            if (!context.advance_allowed) return Result::success({});
            if (!published.load() && context.game.completed_tick() == 5) {
                const auto wrong = context.adopt_recovered_owner({replacement, {}, 8});
                refused_wrong_boundary = !wrong && context.game.completed_tick() == 5;
                auto accepted = context.adopt_recovered_owner({replacement, {}, 9});
                if (!accepted) return Result::failure(accepted.error());
                published = true;
                // The old context belongs to the previous owner. Only the next
                // call may read or step the newly published game.
                return Result::success({});
            }
            auto tick = context.game.step(context.executor);
            if (!tick) return Result::failure(tick.error());
            return Result::success(std::move(tick).value());
        }
    };
    const auto setup = policy_setup();
    const eawr::sim::InlineExecutor executor;
    auto staged = require(eawr::campaign::GameSession::create(setup));
    auto oracle = require(eawr::campaign::GameSession::create(setup));
    for (unsigned tick = 0; tick < 9; ++tick) require(staged.step(executor));
    for (unsigned tick = 0; tick < 12; ++tick) require(oracle.step(executor));
    auto driver = std::make_shared<Driver>();
    driver->replacement = std::make_shared<eawr::campaign::GameSession>(std::move(staged));
    LiveGameSession::Options options; options.workers = 1; options.pacing = LiveGameSession::Pacing::driven; options.step_driver = driver;
    auto live = require(LiveGameSession::start(setup, std::move(options)));
    live->advance_to(12);
    expect(live->wait_for(12, 10s), "the live owner continues after private catch-up publishes at its boundary");
    live->stop();
    const auto hashes = live->tick_hashes();
    expect(driver->published && driver->refused_wrong_boundary && !live->failure()
        && !hashes.empty() && hashes.back() == oracle.state_sha256(),
        "owner publication rejects a wrong boundary atomically and resumes the private owner without a load prologue");
}

// A save request queued when the recovered owner is published ends with that publication (the live session refuses queued
// local input there). It settles as rejected and does not hold later saves of the peer as already in progress.
void recovered_owner_publication_settles_queued_saves() {
    class Driver final : public eawr::platform::LiveGameStepDriver {
    public:
        std::shared_ptr<eawr::campaign::GameSession> replacement;
        LiveGameSession* live{};
        eawr::platform::LiveSaveRequest request;
        std::atomic_bool published{};
        std::atomic<std::uint64_t> token{};
        [[nodiscard]] bool may_save(eawr::sim::SeatId) const noexcept override { return true; }
        eawr::core::Result<std::optional<eawr::campaign::GameTick>> step(
            eawr::platform::LiveGameStepContext& context, std::span<const eawr::platform::LiveGameOrder>, std::uint64_t) override {
            using Result = eawr::core::Result<std::optional<eawr::campaign::GameTick>>;
            if (!context.advance_allowed) return Result::success({});
            if (!published.load() && context.game.completed_tick() == 5) {
                token = live->request_save(request); // queued as local input, not yet in the sealed frontier
                auto accepted = context.adopt_recovered_owner({replacement, {}, 9});
                if (!accepted) return Result::failure(accepted.error());
                published = true;
                return Result::success({});
            }
            auto tick = context.game.step(context.executor);
            if (!tick) return Result::failure(tick.error());
            return Result::success(std::move(tick).value());
        }
    };
    const auto setup = policy_setup();
    const eawr::sim::InlineExecutor executor;
    auto staged = require(eawr::campaign::GameSession::create(setup));
    for (unsigned tick = 0; tick < 9; ++tick) require(staged.step(executor));
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-recovered-save-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::filesystem::create_directories(directory);
    auto driver = std::make_shared<Driver>();
    driver->replacement = std::make_shared<eawr::campaign::GameSession>(std::move(staged));
    driver->request.seat = human_seats(setup).front(); driver->request.name = "queued";
    LiveGameSession::Options options; options.workers = 1; options.pacing = LiveGameSession::Pacing::driven;
    options.step_driver = driver; options.saves.directory = directory.string();
    auto live = require(LiveGameSession::start(setup, std::move(options)));
    driver->live = live.get();
    live->advance_to(12);
    expect(live->wait_for(12, 10s) && driver->published && !live->failure(), "the recovered owner is published at its boundary");
    const auto token = driver->token.load();
    expect(token != 0 && live->wait_save(token, 10s), "the queued save request settles at the publication");
    auto outcomes = live->save_outcomes();
    const auto queued = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& row) { return row.token == token; });
    expect(queued != outcomes.end() && queued->phase == eawr::platform::LiveSavePhase::rejected,
        "the queued save request is rejected, not left requested");
    const auto later = live->request_save(driver->request);
    outcomes = live->save_outcomes();
    const auto row = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& outcome) { return outcome.token == later; });
    expect(later != token && row != outcomes.end() && row->phase == eawr::platform::LiveSavePhase::requested,
        "a later save is not refused as already in progress");
    live->stop();
}

// #7872: the same for a save request the step already holds in its hands when it publishes the recovered owner. This driver says
// nothing about the order itself, so only the publication can settle it.
void recovered_owner_publication_settles_a_save_of_its_own_step() {
    class Driver final : public eawr::platform::LiveGameStepDriver {
    public:
        std::shared_ptr<eawr::campaign::GameSession> replacement;
        std::atomic_bool published{};
        [[nodiscard]] bool may_save(eawr::sim::SeatId) const noexcept override { return true; }
        eawr::core::Result<std::optional<eawr::campaign::GameTick>> step(
            eawr::platform::LiveGameStepContext& context, std::span<const LiveGameOrder> orders, std::uint64_t) override {
            using Result = eawr::core::Result<std::optional<eawr::campaign::GameTick>>;
            const bool saving = std::any_of(orders.begin(), orders.end(), [](const auto& order) {
                return std::holds_alternative<galactic::SaveRequest>(order.payload); });
            if (!published.load() && saving) {
                published = true; // before the save settles: the waiting test reads it
                auto accepted = context.adopt_recovered_owner({replacement, {}, 9});
                if (!accepted) return Result::failure(accepted.error());
                return Result::success({});
            }
            if (!context.advance_allowed) return Result::success({});
            auto tick = context.game.step(context.executor);
            if (!tick) return Result::failure(tick.error());
            return Result::success(std::move(tick).value());
        }
    };
    const auto setup = policy_setup();
    const eawr::sim::InlineExecutor executor;
    auto staged = require(eawr::campaign::GameSession::create(setup));
    for (unsigned tick = 0; tick < 9; ++tick) require(staged.step(executor));
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-recovered-step-save-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::filesystem::create_directories(directory);
    auto driver = std::make_shared<Driver>();
    driver->replacement = std::make_shared<eawr::campaign::GameSession>(std::move(staged));
    LiveGameSession::Options options; options.workers = 1; options.pacing = LiveGameSession::Pacing::driven;
    options.step_driver = driver; options.saves.directory = directory.string();
    auto live = require(LiveGameSession::start(setup, std::move(options)));
    live->advance_to(5);
    expect(live->wait_for(5, 10s), "the live owner runs to the tick before the publication");
    eawr::platform::LiveSaveRequest request; request.seat = human_seats(setup).front(); request.name = "in step";
    const auto token = live->request_save(request);
    expect(token != 0 && live->wait_save(token, 10s) && driver->published && !live->failure(),
        "a save request in the publishing step settles at the publication");
    const auto phase = [&](const std::uint64_t wanted) -> std::optional<eawr::platform::LiveSavePhase> {
        for (const auto& row : live->save_outcomes()) if (row.token == wanted) return row.phase;
        return std::nullopt;
    };
    expect(phase(token) == eawr::platform::LiveSavePhase::rejected, "the save request of the publishing step is rejected, not left requested");
    const auto later = live->request_save(request);
    expect(later != token && phase(later) == eawr::platform::LiveSavePhase::requested, "a later save is not refused as already in progress");
    live->stop();
}

void driver_cannot_outlive_its_session() {
    Pair pair(versus_setup(), {1, 1});
    expect(pair.run_to(5), "driver lifetime fixture runs");
    for (auto& live : pair.lives) live->stop();
    pair.lives[0].reset(); // the adapter's original session and executor no longer exist
    pair.start(0);
    pair.lives[0]->advance_to(10);
    expect(until([&] { return pair.lives[0]->failure().has_value(); }, 5s), "a reused driver refuses to drive");
    const auto failure = pair.lives[0]->failure();
    expect(failure && failure->code == "EAWR-PLATFORM-0600"
        && failure->message.find("session ended") != std::string::npos
        && pair.lives[0]->completed_tick() == 0, "reuse fails before touching the old session references");
}

void completed_match_idles_until_session_end() {
    constexpr std::uint64_t final_tick = 20;
    Pair pair(versus_setup(), {1, 4}, LiveGameSession::Pacing::driven, 3000, 2, final_tick);
    expect(pair.run_to(final_tick), "both peers reach the final tick");
    expect(until([&] {
        return pair.matches[0]->view().reason == viewer::GalacticLanReason::completed
            && pair.matches[1]->view().reason == viewer::GalacticLanReason::completed;
    }, 5s), "both peers agree on normal completion");
    // An order forces another drive after completion and provides an observable idle-path acknowledgement.
    for (net::PeerIndex peer = 0; peer < 2; ++peer) pair.order(peer, galactic::PauseGalaxy{});
    expect(until([&] {
        return !pair.lives[0]->rejected_orders().empty() && !pair.lives[1]->rejected_orders().empty();
    }, 5s), "completed matches reject further orders while still servicing the driver");
    for (auto& live : pair.lives) live->stop();
    for (const auto& live : pair.lives)
        expect(!live->failure() && live->completed_tick() == final_tick,
            "normal completion idles successfully without another tick");
    pair.lives[0].reset();
    pair.start(0);
    pair.lives[0]->advance_to(1);
    expect(until([&] { return pair.lives[0]->failure().has_value(); }, 5s),
        "a completed match driver cannot be reused after its live session ends");
    const auto failure = pair.lives[0]->failure();
    expect(failure && failure->message.find("session ended") != std::string::npos
        && pair.lives[0]->completed_tick() == 0, "completed driver reuse fails before stepping");
}

void completed_match_waits_for_final_output() {
    constexpr std::uint64_t final_tick = 20;
    std::array<std::atomic<bool>, 2> drained{};
    std::array<std::atomic<bool>, 2> queried{};
    Pair pair(versus_setup(), {1, 4}, LiveGameSession::Pacing::driven, 3000, 2, final_tick,
        net::GalacticClockPolicy::limited, [&](auto& options, auto peer) {
            options.final_output_drained = [&, peer] {
                queried[peer].store(true);
                return drained[peer].load();
            };
        });
    expect(pair.run_to(final_tick), "queued final output does not prevent the final simulation tick");
    expect(until([&] { return queried[0].load() && queried[1].load(); }, 5s),
        "both peers check queued output after their final hash agreement");
    for (net::PeerIndex peer = 0; peer < 2; ++peer)
        expect(pair.matches[peer]->view().reason != viewer::GalacticLanReason::completed
            && !pair.lives[peer]->failure() && pair.lives[peer]->completed_tick() == final_tick,
            "a viewer cannot close while its final hash output is queued");
    for (auto& ready : drained) ready.store(true);
    expect(until([&] {
        return pair.matches[0]->view().reason == viewer::GalacticLanReason::completed
            && pair.matches[1]->view().reason == viewer::GalacticLanReason::completed;
    }, 5s), "draining final output releases both viewers without another simulation tick");
    for (auto& live : pair.lives) live->stop();
    expect(pair.lives[0]->completed_tick() == final_tick && pair.lives[1]->completed_tick() == final_tick
        && pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "final drain retains the identical tick prefix");
}

void final_output_drain_has_a_deadline() {
    constexpr std::uint64_t final_tick = 20;
    Pair pair(versus_setup(), {1, 4}, LiveGameSession::Pacing::driven, 3000, 2, final_tick,
        net::GalacticClockPolicy::limited, [](auto& options, auto) {
            options.completeness_timeout_ms = 5000;
            options.final_output_drained = [] { return false; };
        });
    expect(pair.run_to(final_tick), "stalled final output begins after the final simulation tick");
    expect(until([&] { return pair.lives[0]->failure() && pair.lives[1]->failure(); }, 15s),
        "a stalled final output drain fails within its configured deadline");
    for (auto& live : pair.lives) {
        live->stop();
        expect(live->completed_tick() == final_tick
            && live->failure() && live->failure()->message.find("Final campaign hash output did not drain") != std::string::npos,
            "the final drain timeout is explicit and adds no simulation tick");
    }
}

void acceptance_recorder_observes_without_changing_ticks() {
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-lan-acceptance-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    constexpr std::uint64_t final_tick = 20;
    Pair recorded(versus_setup(), {1, 4}, LiveGameSession::Pacing::driven, 3000, 0, final_tick);
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        recorded.matches[peer]->configure_acceptance(directory / std::to_string(peer), "synthetic-contract", false, "Hard_Default", "hard");
        recorded.start(peer);
    }
    expect(recorded.run_to(final_tick), "recorded peers reach the ordinary final tick");
    expect(until([&] {
        return recorded.matches[0]->view().reason == viewer::GalacticLanReason::completed
            && recorded.matches[1]->view().reason == viewer::GalacticLanReason::completed;
    }, 5s), "qualification retains the ordinary final-hash barrier");
    for (auto& live : recorded.lives) live->stop();
    Pair ordinary(versus_setup(), {1, 4}, LiveGameSession::Pacing::driven, 3000, 2, final_tick);
    expect(ordinary.run_to(final_tick), "unrecorded reference reaches the same tick");
    for (auto& live : ordinary.lives) live->stop();
    const auto read = [](const std::filesystem::path& path) {
        std::ifstream stream(path);
        return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    };
    expect(recorded.lives[0]->tick_hashes() == ordinary.lives[0]->tick_hashes(),
        "read-only recording preserves every hooks-off digest before scripted orders");
    expect(recorded.lives[0]->record() == ordinary.lives[0]->record(), "read-only recording preserves replay bytes");
    const auto hashes = read(directory / "0/hashes.csv");
    expect(hashes == read(directory / "1/hashes.csv"), "recorder writes equal complete peer hash streams");
    expect(static_cast<std::uint64_t>(std::count(hashes.begin(), hashes.end(), '\n')) == final_tick + 1,
        "recorder writes one row per tick plus header");
    expect(read(directory / "0/gc.json").find("\"agreed_end\":true") != std::string::npos,
        "receipt proves the agreed barrier, rather than a forced stop");
    for (const char* peer : {"0", "1"})
        expect(read(directory / peer / "gc.json").find("\"difficulty\":\"Hard_Default\",\"difficulty_level\":\"hard\"") != std::string::npos,
            "each peer's receipt reports the agreed AI difficulty and its level (#8071)");
    const auto costs = read(directory / "0/costs.csv");
    expect(static_cast<std::uint64_t>(std::count(costs.begin(), costs.end(), '\n')) == final_tick + 1,
        "costs cover every completed tick");
    std::filesystem::remove_all(directory);
}

void acceptance_script_changes_each_humans_speed() {
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-lan-clock-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    constexpr std::uint64_t final_tick = 2000;
    Pair pair(versus_setup(), {1, 4}, LiveGameSession::Pacing::driven, 3000, 0, final_tick);
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        pair.matches[peer]->configure_acceptance(directory / std::to_string(peer), "synthetic-contract", false);
        pair.start(peer);
    }
    for (auto& live : pair.lives) live->advance_to(final_tick);
    expect(until([&] {
        return pair.matches[0]->view().reason == viewer::GalacticLanReason::completed
            && pair.matches[1]->view().reason == viewer::GalacticLanReason::completed;
    }, 120s), "scripted shared clock reaches the agreed final barrier within its tick-scaled deadline");
    for (auto& live : pair.lives) live->stop();
    std::ifstream stream(directory / "0/gc.json");
    const std::string receipt{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    expect(receipt.find("\"barrier_tick\":2000,") != std::string::npos,
        "clock-script receipt covers all requested session ticks");
    expect(pair.lives[0]->tick_hashes().size() == final_tick
        && pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(),
        "scripted clock peers complete every tick with equal digests");
    const auto changes = receipt.substr(receipt.find("\"clock_changes\":"));
    for (const auto seat : pair.humans) {
        bool changed = false;
        const auto prefix = "{\"seat\":" + std::to_string(seat.value) + ",";
        for (auto at = changes.find(prefix); at != std::string::npos; at = changes.find(prefix, at + 1)) {
            const auto row = changes.substr(at, changes.find('}', at) - at);
            changed = changed || row.find("\"kind\":\"speed\"") != std::string::npos;
        }
        expect(changed, "each human publishes an actual speed change, including the second human");
    }
    expect(receipt.find("EAWR-NET") == std::string::npos, "clock script respects LAN admission limits");
    stream.close();
    std::filesystem::remove_all(directory);
}

void desync_remains_a_failure() {
    Pair pair(versus_setup(), {1, 4}, LiveGameSession::Pacing::driven, 3000, 0);
    // A deliberately inconsistent engine source changes only one peer after setup agreement.
    pair.start(0, [&](LiveGameSession::Options& options) {
        options.command_source = [&](const std::uint64_t tick) {
            std::vector<galactic::GameCommand> commands;
            if (tick == 5) commands.push_back({{tick, {3}, 9000},
                galactic::DebugSetPlanetOwner{pair.setup.planets[5].id, 3}});
            return commands;
        };
    });
    pair.start(1);
    for (auto& live : pair.lives) live->advance_to(30);
    expect(until([&] { return pair.lives[0]->failure() && pair.lives[1]->failure(); }, 10s),
        "both live sessions fail when their match states diverge");
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto view = pair.matches[peer]->view();
        const auto failure = pair.lives[peer]->failure();
        expect(view.phase == viewer::GalacticLanPhase::ended && view.reason == viewer::GalacticLanReason::desync,
            "the ended match identifies desync");
        expect(failure && failure->code == "EAWR-PLATFORM-0600" && failure->message == view.message
            && failure->message.find("diverged") != std::string::npos,
            "the failure preserves the desync explanation");
    }
}

void engine_commands_run_on_each_peer() {
    std::array<std::vector<std::uint64_t>, 2> calls;
    Pair pair(versus_setup(), {1, 4}, LiveGameSession::Pacing::driven, 3000, 0);
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        pair.start(peer, [&, peer](LiveGameSession::Options& options) {
            options.command_source = [&, peer](const std::uint64_t tick) {
                calls[peer].push_back(tick);
                std::vector<galactic::GameCommand> commands;
                if (tick == 5) commands.push_back({{tick, {3}, 9000}, galactic::DebugSetPlanetOwner{pair.setup.planets[5].id, 3}});
                return commands;
            };
        });
    }
    expect(pair.run_to(20), "engine command sources run under lockstep");
    for (auto& live : pair.lives) live->stop();
    expect(calls[0].size() == 20 && calls[0] == calls[1], "each peer sources exactly the executed ticks");
    expect(pair.lives[0]->record().commands.size() == 1 && pair.lives[1]->record().commands.size() == 1
        && pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "engine commands apply equally on both peers");
}

// Co-op over two live peers (owner update 10-21): both humans share faction 1 against the AI faction 2. The side is human,
// so the conflict opens the same Begin / Auto-Resolve vote on both peers and holds the strategic clock; one teammate's Begin
// opens the tactical child with both seats bound to the one tactical player; the campaign resumes when both are back.
void controller_wire_and_peer_gates() {
    namespace tactical = eawr::sim::tactical;
    namespace campaign = eawr::campaign;
    for (const auto humans : {2U, 3U, 4U})
      for (const auto counts : {std::array<std::size_t, 2>{1, 8}, std::array<std::size_t, 2>{2, 4}}) {
        auto initial = multiplayer_child_setup(3);
        for (auto& seat : initial.seats) {
            if (seat.seat_id.value == 2) { seat.player = 1; seat.human_side_id = 1; }
            if (seat.seat_id.value == 3) seat.player = 2;
        }
        for (std::uint32_t seat = 4; seat <= humans + 1; ++seat) {
            galactic::Seat teammate;
            teammate.seat_id = {seat}; teammate.player = 1;
            teammate.kind = eawr::sim::SeatKind::human; teammate.active = true;
            teammate.lobby_slot = seat - 2; teammate.human_side_id = 1;
            initial.seats.push_back(teammate);
        }
        initial.observer->human_observers = {1};
        for (auto& player : initial.observer->players) player.ai = player.player != 1;
        for (auto& player : initial.victory->context.players) { player.human = player.player == 1; player.ai = !player.human; }
        initial.seat_control.emplace(); initial.seat_control->teams = {{1, {1}, false}};
        for (const auto& player : initial.players) initial.seat_control->controllers.push_back({player.player_id,
            player.player_id == 1 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
        campaign::ConflictRecord record;
        auto first = require(campaign::GameSession::create(initial));
        record.id = first.galaxy().next_entity_id(); record.planet = initial.planets.front().id;
        record.invader = 1; record.defender = 2; record.tactical.first_free_entity_id = record.id + 1;
        record.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
        record.tactical.content_identity = initial.content_identity;
        for (const auto& fleet : initial.fleets) if (fleet.owner == 1 || fleet.owner == 2) {
            const auto member = fleet.members.front();
            record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
            record.tactical.units.push_back({member.id, member.type, fleet.owner});
        }
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        std::sort(record.tactical.units.begin(), record.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
        record.tactical.campaign.emplace(); record.tactical.controllers.emplace();
        const auto reserve_fleet = std::find_if(initial.fleets.begin(), initial.fleets.end(), [](const auto& fleet) { return fleet.owner == 1; });
        expect(reserve_fleet != initial.fleets.end() && reserve_fleet->members.size() >= 3,
            "P3: live fixture supplies a separate persistent reserve");
        if (reserve_fleet == initial.fleets.end() || reserve_fleet->members.size() < 3) continue;
        const auto reserve = reserve_fleet->members[1];
        const auto second_reserve = reserve_fleet->members[2];
        record.forces.push_back({reserve.id, reserve.type, 1, reserve_fleet->id, campaign::ForceRole::reinforcement});
        record.forces.push_back({second_reserve.id, second_reserve.type, 1, reserve_fleet->id, campaign::ForceRole::reinforcement});
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        record.tactical.campaign->reserves = {{reserve.id, reserve.type, 1, false, 0, {}},
            {second_reserve.id, second_reserve.type, 1, false, 0, {}}};
        for (const auto owner : {1U, 2U}) {
            tactical::EconomyPlayer account; account.player = owner; account.credit_cap = math::Fixed{};
            account.population_cap = 20;
            account.ai = owner == 2;
            record.tactical.campaign->players.push_back(account);
            record.tactical.controllers->factions.push_back({owner,
                owner == 1 ? tactical::FactionController::humans : tactical::FactionController::ai});
        }
        for (const auto& seat : initial.seats) if (seat.active && seat.player <= 2) {
            record.seats.push_back({seat.seat_id, seat.player});
            record.tactical.controllers->seats.push_back({seat.seat_id, seat.player, seat.kind, true});
        }
        tactical::TacticalContent content;
        content.economy.campaign = true; content.economy.players = record.tactical.campaign->players;
        content.economy.campaign_population = {{reserve.type, 1}};
        if (second_reserve.type != reserve.type) content.economy.campaign_population.push_back({second_reserve.type, 1});
        std::sort(content.economy.campaign_population.begin(), content.economy.campaign_population.end());
        auto second = require(campaign::GameSession::create(initial));
        eawr::platform::ThreadWorkerAdapter a_executor(counts[0]), b_executor(counts[1]);
        require(first.stage_battle(record, content, campaign::ScriptRequirement::none));
        require(second.stage_battle(record, content, campaign::ScriptRequirement::none));
        (void)require(first.step(a_executor)); (void)require(second.step(b_executor));
        net::GalacticSessionAdapter a(first, a_executor), b(second, b_executor);
        const auto& setup = first.battle()->initial_setup();
        const auto root = std::find_if(setup.units.begin(), setup.units.end(), [](const auto& row) { return row.owner == 1; });
        expect(root != setup.units.end() && root->controller_seat.value == 1, "two-peer setup gives the first root to the first human");
        if (root == setup.units.end()) continue;
        std::vector<net::SeatInput> inputs;
        const auto packet = [&](const std::uint32_t outer_seat, const std::uint64_t sequence, tactical::PlayerCommand command) {
            const auto body = require(tactical::encode_command_body(command, setup));
            galactic::TacticalLayerCommand nested{record.id, tactical::command_body_opcode(command), body};
            const eawr::sim::SeatCommandKey key{first.completed_tick(), {outer_seat}, sequence};
            inputs.push_back({key, require(net::encode_galactic_input(key, nested))});
        };
        tactical::PlayerCommand own{{0, 1, 1}, {root->entity_id}, tactical::StopPayload{}};
        own.origin = tactical::CommandOrigin::seat; own.issuing_seat = {1}; packet(1, 1, own);
        auto forged = own; forged.issuing_seat = {2}; packet(2, 1, forged);
        packet(2, 2, own); // authenticated seat mismatch
        auto engine = own; engine.origin = tactical::CommandOrigin::engine; engine.issuing_seat = {}; packet(2, 3, engine);
        auto special = forged; special.payload = tactical::SpecialFirePayload{root->entity_id, tactical::SpecialFireAdmission::ai_object}; packet(2, 4, special);
        auto prepaid = forged; prepaid.payload = tactical::BuyPayload{root->type_id, true}; packet(2, 5, prepaid);
        auto damage = forged; damage.payload = tactical::DamagePayload{math::Fixed::from_integer(1).value()}; packet(2, 6, damage);
        tactical::PlayerCommand call{{0, 1, 7}, {}, tactical::ReinforcePayload{reserve.type, {}, reserve.id}};
        call.origin = tactical::CommandOrigin::seat; call.issuing_seat = {2}; packet(2, 7, call);
        call.issuing_seat = {1}; packet(1, 8, call);
        auto gift = own; gift.payload = tactical::GiftPayload{{2}}; packet(1, 9, gift);
        packet(1, 10, own); // ordered after gifting: source control has already moved
        gift.issuing_seat = {2}; gift.payload = tactical::GiftPayload{{1}}; packet(2, 8, gift);
        auto control = own; control.origin = tactical::CommandOrigin::engine; control.issuing_seat = {}; control.units.clear();
        tactical::BattleControlPayload departure; departure.departed = {1};
        for (const auto& row : setup.controllers->seats) if (row.player == 1) departure.policy.seats.push_back(row);
        departure.policy.factions.push_back({1, tactical::FactionController::humans});
        control.payload = departure; packet(2, 9, control);
        for (const auto& input : inputs) expect(a.validate(input) && b.validate(input),
            "static transport admission does not consult a local child publication");
        // The adapter consumes a sealed batch, after transport arrival order is canonicalized.
        std::sort(inputs.begin(), inputs.end(), [](const auto& x, const auto& y) { return x.key < y.key; });
        expect(bool(a.install(inputs)) && bool(b.install(inputs)), "#10793: both peers admit the agreed inputs");
        std::reverse(inputs.begin(), inputs.end());
        std::sort(inputs.begin(), inputs.end(), [](const auto& x, const auto& y) { return x.key < y.key; });
        const auto a_tick = require(a.step()), b_tick = require(b.step());
        expect(a_tick.state_sha256 == b_tick.state_sha256 && a.canonical_state() == b.canonical_state()
            && require(a.canonical_input()) == require(b.canonical_input()),
            "two peers agree on all digests and sealed bytes despite input arrival order and worker count");
        const auto tick = a.take_tick();
        expect(tick && tick->battle && std::any_of(tick->battle->events().begin(), tick->battle->events().end(), [](const auto& row) {
            return row.kind == tactical::EventKind::order_accepted;
        }) && std::any_of(tick->battle->events().begin(), tick->battle->events().end(), [](const auto& row) {
            return row.reason == tactical::RejectReason::unit_not_controlled;
        }), "own seat executes while the same-faction forged seat is refused by the child");
        expect(a.refused().size() == 6 && b.refused().size() == 6,
            "both peers reject mismatched provenance, engine origin, AI special-fire, prepaid, damage and departure wire routes");
        const auto replay = first.battle_record();
        expect(replay && replay->commands.size() == 7, "forged wire authority never enters the child command stream, authenticated gifts do");
        expect(tick && tick->battle && std::count_if(tick->battle->events().begin(), tick->battle->events().end(), [](const auto& row) {
            return row.kind == tactical::EventKind::controller_changed;
        }) == 2, "two peers apply both authenticated gifts in outer seat/sequence order");
        const auto born = first.battle()->units();
        const auto admitted = std::find_if(born.begin(), born.end(), [&](const auto& unit) { return unit.entity_id == reserve.id; });
        // The authenticated outer-seat ordering is canonical: seat 1 wins the shared token.
        expect(admitted != born.end() && admitted->controller_seat.value == 1
            && admitted->control == tactical::UnitControl::mobile,
            "P3: both peers attribute a contested persistent reserve to its canonical authenticated caller");
        if (replay) {
            auto standalone = require(tactical::TacticalSession::from_replay(*replay, content));
            while (standalone.completed_tick() < replay->final_tick_count) (void)require(standalone.step(a_executor));
            expect(standalone.state_sha256() == first.battle()->state_sha256(),
                "standalone child replay enforces the same authenticated controller gates");
        }
        // P7: continue the same authenticated adapter pair across a distinct caller,
        // transfer and departure, then resume a public checkpoint on the other executor.
        const auto advance = [&] {
            require(a.install(inputs)); require(b.install(inputs));
            const auto left = require(a.step()), right = require(b.step());
            expect(left.state_sha256 == right.state_sha256 && a.canonical_state() == b.canonical_state()
                && require(a.canonical_input()) == require(b.canonical_input()),
                "P7 live peers retain state/input digest equality through calls, gifts and departure");
            inputs.clear();
        };
        inputs.clear();
        call.issuing_seat = {2}; call.payload = tactical::ReinforcePayload{second_reserve.type, {}, second_reserve.id};
        packet(2, 11, call); advance();
        const auto arrivals = first.battle()->units();
        expect(std::any_of(arrivals.begin(), arrivals.end(), [&](const auto& unit) {
            return unit.entity_id == second_reserve.id && unit.controller_seat.value == 2;
        }), "P7 second live caller receives its own distinct persistent reserve");
        gift.units = {second_reserve.id}; gift.issuing_seat = {2}; gift.payload = tactical::GiftPayload{{1}};
        packet(2, 12, gift); advance();
        const auto gifted = first.battle()->units();
        expect(std::any_of(gifted.begin(), gifted.end(), [&](const auto& unit) {
            return unit.entity_id == second_reserve.id && unit.owner == 1 && unit.controller_seat.value == 1;
        }), "P7 live gift changes called-in controller before the departing seat leaves");
        const eawr::sim::SeatCommandKey leave_key{first.completed_tick(), {1}, 13};
        inputs.push_back({leave_key, require(net::encode_galactic_input(leave_key, galactic::SeatLeave{}))});
        advance();
        const auto departed = first.battle()->units();
        expect(std::all_of(departed.begin(), departed.end(), [](const auto& unit) {
            return unit.owner != 1 || (unit.controller_seat.value >= 2 && unit.controller_seat.value != 3);
        }), "P7 departure redistributes all live roots among remaining human teammates");
        namespace checkpoint = eawr::checkpoint;
        const auto identities = checkpoint::game_identities(initial);
        const auto saved = require(checkpoint::save_game_checkpoint(first, identities));
        checkpoint::GameLoadOptions load; load.script_requirement = campaign::ScriptRequirement::none;
        load.content = [content](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(content); };
        auto restored = require(checkpoint::load_game_checkpoint(saved, identities, load, b_executor));
        expect(require(checkpoint::save_game_checkpoint(restored.session, identities)) == saved,
            "P7 live adapter checkpoint retains the consolidated controller roster canonically");
        for (int i = 0; i < 3; ++i) {
            advance();
            expect(require(restored.session.step(b_executor)).state_hash.get() == first.state_sha256(),
                "P7 checkpoint continuation equals both live peers at every tick");
        }
        auto replayed = require(campaign::GameSession::from_recording(first.recording(), load.content, {}, campaign::ScriptRequirement::none));
        while (replayed.completed_tick() < first.completed_tick()) (void)require(replayed.step(b_executor));
        expect(replayed.state_sha256() == first.state_sha256(), "P7 GC replay reproduces the live adapter lifecycle");
        const auto completed_child = require(tactical::parse_replay(require(tactical::write_replay(*first.battle_record()))));
        auto standalone = require(tactical::TacticalSession::from_replay(completed_child, content));
        while (standalone.completed_tick() < completed_child.final_tick_count) (void)require(standalone.step(b_executor));
        expect(standalone.state_sha256() == first.battle()->state_sha256(), "P7 standalone child reproduces the final live controller state");
    }
}

// #9969: console commands (debug commands) in a multiplayer campaign battle. With the room's cheat flag on, a seat's money and spawn
// reach the child on every peer on the agreed tick; with it off every peer refuses them, and each refusal names the console command
// and its seat so the issuing console can show the reason. A forged seat is refused either way; engine-origin creation stays closed.
void controller_console_commands(const bool cheats) {
    namespace tactical = eawr::sim::tactical;
    namespace campaign = eawr::campaign;
    for (const auto counts : {std::array<std::size_t, 2>{1, 8}, std::array<std::size_t, 2>{2, 4},
                              std::array<std::size_t, 2>{4, 1}, std::array<std::size_t, 2>{8, 2}}) {
        auto initial = multiplayer_child_setup(3);
        initial.debug_commands = cheats; // the room's one cheat flag (#8374); the battle takes it from the agreed setup
        for (auto& seat : initial.seats) {
            if (seat.seat_id.value == 2) { seat.player = 1; seat.human_side_id = 1; }
            if (seat.seat_id.value == 3) seat.player = 2;
        }
        initial.observer->human_observers = {1};
        for (auto& player : initial.observer->players) player.ai = player.player != 1;
        for (auto& player : initial.victory->context.players) { player.human = player.player == 1; player.ai = !player.human; }
        initial.seat_control.emplace(); initial.seat_control->teams = {{1, {1}, false}};
        for (const auto& player : initial.players) initial.seat_control->controllers.push_back({player.player_id,
            player.player_id == 1 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
        campaign::ConflictRecord record;
        auto first = require(campaign::GameSession::create(initial));
        record.id = first.galaxy().next_entity_id(); record.planet = initial.planets.front().id;
        record.invader = 1; record.defender = 2; record.tactical.first_free_entity_id = record.id + 1;
        record.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
        record.tactical.content_identity = initial.content_identity;
        for (const auto& fleet : initial.fleets) if (fleet.owner == 1 || fleet.owner == 2) {
            const auto member = fleet.members.front();
            record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
            record.tactical.units.push_back({member.id, member.type, fleet.owner});
        }
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        std::sort(record.tactical.units.begin(), record.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
        record.tactical.campaign.emplace(); record.tactical.controllers.emplace();
        const auto reserve_fleet = std::find_if(initial.fleets.begin(), initial.fleets.end(), [](const auto& fleet) { return fleet.owner == 1; });
        expect(reserve_fleet != initial.fleets.end() && reserve_fleet->members.size() >= 3,
            "P3: live fixture supplies a separate persistent reserve");
        if (reserve_fleet == initial.fleets.end() || reserve_fleet->members.size() < 3) continue;
        const auto reserve = reserve_fleet->members[1];
        const auto second_reserve = reserve_fleet->members[2];
        record.forces.push_back({reserve.id, reserve.type, 1, reserve_fleet->id, campaign::ForceRole::reinforcement});
        record.forces.push_back({second_reserve.id, second_reserve.type, 1, reserve_fleet->id, campaign::ForceRole::reinforcement});
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        record.tactical.campaign->reserves = {{reserve.id, reserve.type, 1, false, 0, {}},
            {second_reserve.id, second_reserve.type, 1, false, 0, {}}};
        for (const auto owner : {1U, 2U}) {
            tactical::EconomyPlayer account; account.player = owner; account.credit_cap = math::Fixed{};
            account.population_cap = 20;
            account.ai = owner == 2;
            record.tactical.campaign->players.push_back(account);
            record.tactical.controllers->factions.push_back({owner,
                owner == 1 ? tactical::FactionController::humans : tactical::FactionController::ai});
        }
        for (const auto& seat : initial.seats) if (seat.active && seat.player <= 2) {
            record.seats.push_back({seat.seat_id, seat.player});
            record.tactical.controllers->seats.push_back({seat.seat_id, seat.player, seat.kind, true});
        }
        tactical::TacticalContent content;
        content.economy.campaign = true; content.economy.players = record.tactical.campaign->players;
        content.economy.campaign_population = {{reserve.type, 1}};
        if (second_reserve.type != reserve.type) content.economy.campaign_population.push_back({second_reserve.type, 1});
        std::sort(content.economy.campaign_population.begin(), content.economy.campaign_population.end());
        auto second = require(campaign::GameSession::create(initial));
        eawr::platform::ThreadWorkerAdapter a_executor(counts[0]), b_executor(counts[1]);
        require(first.stage_battle(record, content, campaign::ScriptRequirement::none));
        require(second.stage_battle(record, content, campaign::ScriptRequirement::none));
        (void)require(first.step(a_executor)); (void)require(second.step(b_executor));
        net::GalacticSessionAdapter a(first, a_executor), b(second, b_executor);
        const auto& setup = first.battle()->initial_setup();
        expect(setup.debug_permitted == cheats, "the child's cheat permission is the agreed room setting");
        const auto root = std::find_if(setup.units.begin(), setup.units.end(), [](const auto& row) { return row.owner == 1; });
        if (root == setup.units.end()) { expect(false, "console commands: a unit of the first faction exists"); continue; }
        std::vector<net::SeatInput> inputs;
        // The wire is forged against a setup that permits cheats, so a room without them is tested against what a peer sends.
        auto wire_setup = setup; wire_setup.debug_permitted = true;
        const auto packet = [&](const std::uint32_t outer_seat, const std::uint64_t sequence, tactical::PlayerCommand command) {
            const auto body = require(tactical::encode_command_body(command, wire_setup));
            galactic::TacticalLayerCommand nested{record.id, tactical::command_body_opcode(command), body};
            const eawr::sim::SeatCommandKey key{first.completed_tick(), {outer_seat}, sequence};
            inputs.push_back({key, require(net::encode_galactic_input(key, nested))});
        };
        tactical::PlayerCommand grant{{0, 1, 1}, {}, tactical::CreditGrantPayload{math::Fixed::from_integer(50).value()}};
        grant.debug = true; grant.origin = tactical::CommandOrigin::seat; grant.issuing_seat = {1};
        tactical::ScriptCreateObjectPayload create;
        create.type = root->type_id; create.owner = 1;
        create.identity = tactical::script_creation_namespace | (std::uint64_t{7} << tactical::script_reference_member_bits);
        tactical::PlayerCommand spawn{{0, 1, 2}, {}, create};
        spawn.debug = true; spawn.origin = tactical::CommandOrigin::seat; spawn.issuing_seat = {1};
        // A script's creation (not typed) keeps refusing a seat origin: only the console command may carry one.
        auto scripted = spawn; scripted.debug = false;
        expect(!tactical::encode_command_body(scripted, wire_setup), "a non-console creation with a seat origin stays refused");
        packet(1, 1, grant);
        packet(1, 2, spawn);
        auto forged = grant; forged.issuing_seat = {2}; packet(1, 3, forged); // seat 1 sends a command that names seat 2
        // Every other console verb of the battle (#9969): kill (normal and -silent), reveal, damage, ceasefire, complete (#9996), remove.
        const auto enemy = std::find_if(setup.units.begin(), setup.units.end(), [](const auto& row) { return row.owner == 2; });
        if (enemy == setup.units.end()) { expect(false, "console commands: a unit of the second faction exists"); continue; }
        const auto console = [&](std::vector<eawr::sim::EntityId> units, tactical::CommandPayload payload) {
            tactical::PlayerCommand command{{0, 1, 0}, std::move(units), std::move(payload)};
            command.debug = true; command.origin = tactical::CommandOrigin::seat; command.issuing_seat = {1};
            return command;
        };
        std::uint64_t next_sequence = 4;
        const auto verb = [&](std::vector<eawr::sim::EntityId> units, tactical::CommandPayload payload) {
            packet(1, next_sequence++, console(std::move(units), std::move(payload)));
        };
        verb({enemy->entity_id}, tactical::DamagePayload{math::Fixed::from_integer(1).value(), 0xffffffffU});
        verb({root->entity_id}, tactical::ScriptDespawnPayload{});
        verb({}, tactical::RevealAllPayload{1, false});
        verb({}, tactical::BattleCheatPayload{tactical::BattleCheatKind::objects_damaged, 0, 0});
        verb({}, tactical::BattleCheatPayload{tactical::BattleCheatKind::cease_fire, 1, 0});
        verb({}, tactical::BattleCheatPayload{tactical::BattleCheatKind::complete, 1, 0}); // #9996
        verb({enemy->entity_id}, tactical::BattleCheatPayload{tactical::BattleCheatKind::heal, 0, 0}); // #13483: the one kind with units
        verb({}, tactical::BattleCheatPayload{tactical::BattleCheatKind::remove_type, 0, root->type_id});
        constexpr std::int64_t sent_console_commands = 2 + 8; // money and spawn above, the eight verbs here (victory and endbattle end the child)
        std::sort(inputs.begin(), inputs.end(), [](const auto& x, const auto& y) { return x.key < y.key; });
        expect(bool(a.install(inputs)) && bool(b.install(inputs)), "#10793: both peers admit the agreed inputs");
        std::reverse(inputs.begin(), inputs.end());
        std::sort(inputs.begin(), inputs.end(), [](const auto& x, const auto& y) { return x.key < y.key; });
        const auto a_tick = require(a.step()), b_tick = require(b.step());
        expect(a_tick.state_sha256 == b_tick.state_sha256 && a.canonical_state() == b.canonical_state()
            && require(a.canonical_input()) == require(b.canonical_input()),
            "console commands: two peers agree on every digest and sealed byte on 1/2/4/8 workers");
        const auto tick = a.take_tick();
        const auto replay = first.battle_record();
        const auto debug_commands = replay ? std::count_if(replay->commands.begin(), replay->commands.end(),
            [](const auto& row) { return row.debug; }) : 0;
        if (cheats) {
            expect(a.refused().size() == 1 && b.refused().size() == 1, "room cheats on: only the forged seat is refused");
            expect(debug_commands == sent_console_commands, "room cheats on: every console verb of the seat enters the child's command stream");
            expect(first.battle()->debug_use().count == static_cast<std::uint64_t>(sent_console_commands)
                && second.battle()->debug_use().count == first.battle()->debug_use().count,
                "room cheats on: both peers executed every console verb");
            expect(tick && tick->battle && std::none_of(tick->battle->events().begin(), tick->battle->events().end(), [](const auto& row) {
                return row.kind == tactical::EventKind::order_rejected && row.reason == tactical::RejectReason::unit_not_controlled;
            }), "room cheats on: no console verb is refused for seat control");
            expect(tick && tick->battle && std::none_of(tick->battle->events().begin(), tick->battle->events().end(), [](const auto& row) {
                return row.kind == tactical::EventKind::order_rejected && row.reason == tactical::RejectReason::no_economy;
            }), "room cheats on: a campaign battle's money grant has an account to land in");
            expect(tick && tick->battle && std::any_of(tick->battle->events().begin(), tick->battle->events().end(), [](const auto& row) {
                return row.kind == tactical::EventKind::order_accepted && row.player == 1;
            }), "room cheats on: the child accepts the seat's console command");
        } else {
            expect(a.refused().size() == static_cast<std::size_t>(sent_console_commands + 1) && b.refused().size() == a.refused().size(),
                "room cheats off: every peer refuses every console command and the forged one");
            expect(debug_commands == 0, "room cheats off: no console command enters the child's command stream");
            const auto named = [](const auto& rows) {
                return std::count_if(rows.begin(), rows.end(), [](const auto& row) {
                    return row.message.rfind("console command refused (seat 1): cheats are not permitted in this game", 0) == 0;
                });
            };
            expect(named(a.refused()) == sent_console_commands + 1 && named(b.refused()) == sent_console_commands + 1, "room cheats off: the refusal names the console command, its seat and the reason");
        }
    }
}

void dormant_freestore_admission() {
    namespace tactical = eawr::sim::tactical;
    namespace foc = eawr::script::foc;
    namespace auth = eawr::script::authoritative;
    using Number = eawr::script::numeric::LuaNumber;
    for (const bool passive : {false, true}) {
        std::vector<std::string> golden;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            tactical::TacticalSetup setup;
            setup.first_free_entity_id = 1;
            setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
            setup.campaign.emplace();
            for (const auto player : {1U, 2U}) {
                tactical::EconomyPlayer account; account.player = player; account.credit_cap = math::Fixed{};
                setup.campaign->players.push_back(account);
            }
            setup.controllers = tactical::BattleControllerPolicy{
                {{{1}, 1, eawr::sim::SeatKind::human, true}, {{2}, 1, eawr::sim::SeatKind::human, false},
                    {{3}, 1, eawr::sim::SeatKind::ai, false}, {{4}, 2, eawr::sim::SeatKind::ai, true}},
                {{1, tactical::FactionController::humans}, {2, tactical::FactionController::ai}}};
            tactical::EconomyRules economy; economy.campaign = true; economy.players = setup.campaign->players;
            foc::AiSetup provider;
            provider.players = {{1, "SYNTHETIC", false, true, ""}, {2, "SYNTHETIC", false, true, ""}};
            provider.player_ai_start_ticks[2] = 5;
            provider.freestore_module = "DormantProbe.lua";
            const std::map<std::string, std::string> modules{
                {"DormantProbe.lua", "function Base_Definitions() ServiceRate=0; UnitServiceRate=0; pumps=0 end\n"
                    "function main() while true do pumps=pumps+1; coroutine.yield(true) end end"},
                {"data/scripts/library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"}};
            auto world = require(tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy));
            auto session = require(foc::create_session(std::move(world), provider, modules));
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned frame = 1; frame <= 8; ++frame) {
                std::vector<tactical::PlayerCommand> inputs;
                if (frame == 3) {
                    tactical::BattleControlPayload change; change.departed = {1};
                    for (auto row : setup.controllers->seats) if (row.player == 1) {
                        row.active = row.kind == eawr::sim::SeatKind::ai; change.policy.seats.push_back(row);
                    }
                    change.policy.factions.push_back({1, passive ? tactical::FactionController::passive : tactical::FactionController::ai});
                    tactical::PlayerCommand command{{session.completed_tick(), 1, 1}, {}, std::move(change)};
                    command.origin = tactical::CommandOrigin::engine; inputs.push_back(std::move(command));
                }
                auto tick = require(session.step(executor, inputs));
                hashes.push_back(tick.state_sha256);
                auto saved = require(session.save_scripts());
                auto inspector = require(foc::prepare_session(provider, modules));
                require(inspector.scripts.load(saved.scheduler));
                for (const auto player : {1U, 2U}) {
                    const auto count = require(inspector.scripts.read_global(foc::freestore_instance(player), "pumps"));
                    const auto first = player == 1 ? 3U : 5U;
                    const auto expected = frame < first || (player == 1 && passive) ? 0U : frame - first + 1;
                    expect(count && std::get<Number>(count->data) == Number(expected),
                        "prepared freestore initializes once, stays dormant, and pumps only after its controller/admission boundary");
                }
                if (frame == 2 || frame == 4) {
                    const auto checkpoint = require(session.world().save_checkpoint_state());
                    auto rebuilt_world = require(tactical::TacticalSession::from_replay(session.world().record(),
                        {}, {}, {}, std::nullopt, {}, {}, {}, economy));
                    require(rebuilt_world.load_checkpoint_state(checkpoint));
                    auto prepared = require(foc::prepare_session(provider, modules));
                    auto rebuilt = require(auth::ScriptedTacticalSession::restore(std::move(rebuilt_world),
                        std::move(prepared.scripts), saved));
                    require(prepared.bind(rebuilt));
                    const auto restored = require(rebuilt.save_scripts());
                    expect(restored.scheduler == saved.scheduler && restored.native == saved.native,
                        "dormant and activated freestore checkpoints preserve initialized threads and admission state");
                    session = std::move(rebuilt);
                }
            }
            if (golden.empty()) golden = hashes;
            else expect(golden == hashes, "real dormant provider continuation agrees on 1/2/4/8 workers");
        }
    }
}

// #5447: exercise the borrowed viewer scheduler, rather than bypassing it with
// already-encoded adapter packets. Its seat provenance must survive body encoding.
void borrowed_controller_orders_survive() {
    namespace cp = eawr::campaign;
    namespace tactical = eawr::sim::tactical;
    namespace ui = eawr::presentation::ui;
    for (const bool coop : {true, false})
      for (const auto counts : {std::array<std::size_t, 2>{1, 8}, std::array<std::size_t, 2>{2, 4}}) {
        const auto initial = coop ? coop_child_setup() : multiplayer_child_setup(2);
        auto services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
        services->configure = [initial](cp::GameSession& game) {
            cp::ConflictRecord entry;
            entry.id = game.galaxy().next_entity_id(); entry.planet = initial.planets.front().id;
            entry.invader = 1; entry.defender = 2;
            entry.tactical.content_identity = initial.content_identity;
            entry.tactical.first_free_entity_id = entry.id + 1;
            entry.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
            entry.tactical.campaign.emplace();
            for (const auto player : {1U, 2U}) {
                tactical::EconomyPlayer account; account.player = player; account.population_cap = 20; account.credit_cap = math::Fixed{};
                entry.tactical.campaign->players.push_back(account);
                const auto fleet = std::find_if(initial.fleets.begin(), initial.fleets.end(),
                    [player](const auto& row) { return row.owner == player; });
                if (fleet == initial.fleets.end()) throw std::runtime_error("missing controller fixture fleet");
                for (const auto& member : fleet->members) {
                    entry.forces.push_back({member.id, member.type, player, fleet->id});
                    entry.tactical.units.push_back({member.id, member.type, player});
                }
            }
            for (const auto& seat : initial.seats) if (seat.active && seat.player <= 2)
                entry.seats.push_back({seat.seat_id, seat.player});
            std::sort(entry.forces.begin(), entry.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
            std::sort(entry.tactical.units.begin(), entry.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
            tactical::TacticalContent content;
            content.economy.campaign = true; content.economy.players = entry.tactical.campaign->players;
            return game.stage_battle(entry, content, cp::ScriptRequirement::none);
        };
        Pair pair(initial, counts, LiveGameSession::Pacing::driven, 3000, 0);
        const auto configure = [services](auto& options) { options.services = services; };
        pair.start(0, configure); pair.start(1, configure);
        expect(pair.run_to(2), "borrowed controller fixture publishes its child");
        const auto frame = pair.lives[0]->frame();
        expect(frame.conflict && frame.battle, "borrowed controller child exists");
        if (!frame.conflict || !frame.battle) continue;
        const auto conflict = frame.conflict->id;
        expect(frame.conflict->tactical.controllers.has_value() == coop,
            "campaign roster derives default-on co-op and leaves one-human-per-side off");
        std::array<std::shared_ptr<eawr::platform::TacticalFeed>, 2> feeds;
        std::array<std::shared_ptr<ui::CommandScheduler>, 2> schedulers;
        for (net::PeerIndex peer = 0; peer < 2; ++peer) {
            feeds[peer] = pair.lives[peer]->battle_feed(conflict, pair.humans[peer]);
            expect(bool(feeds[peer]), "each human receives its borrowed feed");
            if (!feeds[peer]) throw std::runtime_error("missing borrowed feed");
            schedulers[peer] = std::make_shared<ui::CommandScheduler>(coop ? 1U : peer + 1, 0, 0,
                std::function<std::uint64_t()>{}, coop ? pair.humans[peer] : eawr::sim::SeatId{});
            feeds[peer]->command_source([scheduler = schedulers[peer]](const auto tick) { return scheduler->take(tick); });
        }
        const auto advance = [&](const std::uint64_t tick) {
            expect(pair.run_to(tick), "borrowed input never stops either live peer");
            expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), "local refusal is not a session failure");
            expect(pair.lives[0]->frame().conflict && pair.lives[1]->frame().conflict,
                "accepted or refused orders keep the battle active");
        };
        auto own = std::find_if(frame.conflict->tactical.units.begin(), frame.conflict->tactical.units.end(),
            [](const auto& row) { return row.owner == 1; });
        if (own == frame.conflict->tactical.units.end()) throw std::runtime_error("missing own root");
        const auto root = own->entity_id;
        ui::TacticalIntent stop; stop.verb = ui::TacticalVerb::stop; stop.units = {root};
        // Reproduce the removed encoder against a valid human command. Its
        // players-only replay rejects the seat tail before network admission.
        tactical::PlayerCommand valid{{0, 1, 1}, {root}, tactical::StopPayload{}};
        if (coop) { valid.origin = tactical::CommandOrigin::seat; valid.issuing_seat = pair.humans[0]; }
        tactical::TacticalReplay scratch;
        scratch.setup.players = frame.conflict->tactical.players; scratch.final_tick_count = 1;
        scratch.commands.push_back(valid);
        bool old_threw = false;
        std::vector<std::uint8_t> old_bytes;
        try {
            const auto encoded = tactical::write_replay(scratch);
            if (!encoded) throw std::runtime_error(encoded.error().message);
            old_bytes = encoded.value();
        } catch (const std::runtime_error& error) {
            old_threw = std::string_view(error.what()) == "invalid command controller provenance";
        }
        expect(old_threw == coop, "removed scratch encoder throws on valid co-op seat provenance only");
        const auto new_body = require(tactical::encode_command_body(valid, frame.conflict->tactical));
        if (!coop) {
            const auto header = static_cast<std::size_t>(old_bytes[10]) | (static_cast<std::size_t>(old_bytes[11]) << 8U);
            const auto offset = header + scratch.setup.players.size() * 24 + 4;
            expect(std::vector<std::uint8_t>(old_bytes.begin() + static_cast<std::ptrdiff_t>(offset), old_bytes.end()) == new_body,
                "ordinary orders retain the removed encoder's byte-identical command body");
        }
        if (coop) {
            auto commands = std::make_shared<std::vector<tactical::PlayerCommand>>();
            tactical::PlayerCommand forged{{0, 1, 90}, {root}, tactical::StopPayload{}};
            forged.origin = tactical::CommandOrigin::seat; forged.issuing_seat = pair.humans[1];
            commands->push_back(forged);
            forged.key.sequence = 91; forged.origin = tactical::CommandOrigin::engine; forged.issuing_seat = {};
            commands->push_back(forged);
            feeds[0]->command_source([commands](const auto) { return std::exchange(*commands, {}); });
            advance(6);
            expect(pair.lives[0]->rejected_orders().size() >= 2, "wrong seat and engine provenance are dropped with diagnostics");
            expect(feeds[0]->record().commands.empty() && feeds[1]->record().commands.empty(),
                "forged local orders never enter either canonical child stream");
            feeds[0]->command_source([scheduler = schedulers[0]](const auto tick) { return scheduler->take(tick); });
        }
        require(schedulers[0]->issue(stop)); advance(10);
        if (coop) {
            ui::TacticalIntent gift = stop; gift.verb = ui::TacticalVerb::gift; gift.gift_recipient = pair.humans[1];
            require(schedulers[0]->issue(gift)); advance(14);
            const auto root_gifted = [&] {
                const auto snapshot = pair.lives[0]->frame().battle;
                return snapshot && std::any_of(snapshot->instances().begin(), snapshot->instances().end(), [&](const auto& unit) {
                    return unit.entity_id == root && unit.controller_seat == pair.humans[1];
                });
            };
            // Fixed delay here (adaptive timing is off in this fixture). The scheduler's order is taken by the live thread's
            // next poll and stamped max(next_seal, completed + delay): normally tick 12 for an issue at tick 10, but when
            // that poll comes a tick later (a loaded host) the stamp is 13 and the gift executes one tick later. Every peer
            // applies the same agreed stamp (the end-of-test digest equality checks that); on a loaded host about 1 run in 6
            // saw it late on the base commit too, so this is a test-timing race, not a product change.
            for (std::uint64_t tick = 15; tick <= 17 && !root_gifted(); ++tick) advance(tick);
            expect(root_gifted(), "gift transfers the root to the other human without ending the battle");
            for (std::size_t peer = 0; peer < feeds.size(); ++peer) {
                const auto journal = feeds[peer]->events_after(0, feeds[peer]->completed_tick());
                std::size_t notifications = 0;
                for (const auto& entry : journal.ticks)
                    notifications += eawr::presentation::audio::gift_notifications(entry.events, pair.humans[peer]);
                expect(notifications == 1, "GC co-op child journal notifies giver and receiver once each");
            }
            const auto gifted = feeds[0]->record();
            expect(std::any_of(gifted.commands.begin(), gifted.commands.end(), [](const auto& command) {
                return std::holds_alternative<tactical::GiftPayload>(command.payload);
            }), "scheduler gift reaches the canonical child stream");
            require(schedulers[1]->issue(stop)); advance(18);
            gift.gift_recipient = pair.humans[0]; require(schedulers[1]->issue(gift)); advance(22);
            // LiveOrder's implicit authority is supplied by the authenticated feed.
            feeds[0]->submit({1, {root}, tactical::StopPayload{}, {}}); advance(26);
        }
        for (auto& live : pair.lives) live->stop();
        expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(),
            "borrowed controller input stays deterministic on 1/2/4/8 workers");
        const auto replay = feeds[0]->record();
        expect(std::any_of(replay.commands.begin(), replay.commands.end(), [&](const auto& command) {
            return command.units == std::vector<eawr::sim::EntityId>{root}
                && std::holds_alternative<tactical::StopPayload>(command.payload)
                && (!coop || command.issuing_seat == pair.humans[1]);
        }), "both controllers can order the same persistent root after gifting");
    }
}

void multiplayer_hero_transport_tray() {
    namespace ui = eawr::presentation::ui;
    const auto initial = coop_child_setup();
    Pair pair(initial, {1, 4}, LiveGameSession::Pacing::driven, 3000, 0);
    const auto services = child_services(initial, false, true, 450, false, false, true);
    const auto configure = [services](auto& options) { options.services = services; };
    pair.start(0, configure); pair.start(1, configure);
    expect(pair.run_to(10), "hero transport peers reach the conflict vote");
    const auto pending = pair.lives[0]->frame().pending_conflict;
    if (!pending) { expect(false, "hero transport conflict is pending"); return; }
    pair.order(0, galactic::BattleChoice{pending->conflict.id, true});
    expect(pair.run_to(30), "hero transport battle starts on both peers");
    ui::HeroRoster reference;
    for (const auto peer : {0U, 1U}) {
        const auto frame = pair.lives[peer]->frame(pair.humans[peer]);
        expect(static_cast<bool>(frame.battle), "each peer publishes the hero transport battle");
        if (!frame.battle) continue;
        ui::HeroTypeTable types;
        std::vector<eawr::sim::tactical::TypeId> ship_types;
        std::size_t ships = 0, riders = 0;
        for (const auto& unit : frame.battle->instances()) if (unit.owner == 1) {
            ++ships;
            if (std::find(ship_types.begin(), ship_types.end(), unit.type_id) == ship_types.end()) {
                ship_types.push_back(unit.type_id);
                types.add({unit.type_id, true, false, true, false, true});
            }
            for (const auto& rider : unit.contained) {
                ++riders;
                types.add({rider.type_id, true, false, false, false, false});
            }
        }
        types.finish();
        ui::HeroRoster roster;
        ui::collect_heroes({frame.battle->instances(), frame.battle->players(), 1, {}, &types, nullptr, nullptr}, {}, roster);
        expect(ships == 2 && riders == 2 && roster.friendly.size() == 2,
            "each peer has two spatial hero ships, their two carried identities and two portraits");
        if (peer == 0) reference = roster;
        else expect(roster == reference, "both network peers publish the same hero tray");
    }
    for (auto& live : pair.lives) live->stop();
    expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), "hero transport peers do not fail");
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "hero transport peers agree on every tick digest");
}

void multiplayer_coop_battle() {
    auto initial = multiplayer_child_setup(3);
    for (auto& seat : initial.seats) {
        if (seat.seat_id.value == 1 || seat.seat_id.value == 2) { seat.player = 1; seat.human_side_id = 1; }
        else if (seat.seat_id.value == 3) seat.player = 2;
    }
    initial.observer->human_observers = {1};
    for (auto& player : initial.observer->players) player.ai = player.player != 1;
    for (auto& player : initial.victory->context.players) { player.human = player.player == 1; player.ai = !player.human; }
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id == 1 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    Pair pair(initial, {1, 4}, LiveGameSession::Pacing::driven, 3000, 0);
    const auto services = child_services(initial, false, true, 450, true);
    const auto configure = [services](auto& options) { options.services = services; };
    pair.start(0, configure); pair.start(1, configure);
    expect(pair.run_to(10), "co-op reaches the conflict boundary");
    const auto pending = pair.lives[0]->frame().pending_conflict;
    expect(pending && pair.lives[1]->frame().pending_conflict && pending->arbitration.route == eawr::campaign::ConflictRoute::vote
        && !pair.lives[0]->frame().battle && !pair.lives[1]->frame().battle,
        "co-op side versus AI opens the Begin / Auto-Resolve vote on both peers, not a forced child");
    if (!pending) return;
    const auto before = pair.galaxy_frame(0);
    for (const auto peer : {0U, 1U}) {
        const auto view = pair.lives[peer]->frame(pair.humans[peer]).pending_conflict;
        expect(view && view->alert && view->alert->visible && view->alert->begin_admitted && view->alert->resolve_admitted
            && !view->alert->waiting_for_opponent, "each teammate sees the full prompt, not an opponent wait");
    }
    expect(pair.run_to(20) && pair.lives[0]->frame().pending_conflict && pair.galaxy_frame(0) == before
        && pair.galaxy_frame(1) == before, "the vote holds the campaign clock on both peers");
    pair.order(0, galactic::BattleChoice{pending->conflict.id, true});
    expect(pair.run_to(30), "the first teammate's Begin settles the side's vote");
    for (const auto peer : {0U, 1U}) {
        const auto frame = pair.lives[peer]->frame(pair.humans[peer]);
        expect(frame.battle && frame.conflict && !frame.pending_conflict, "Begin launches the tactical child on both peers");
        if (!frame.conflict) continue;
        std::size_t bound{};
        for (const auto& binding : frame.conflict->seats) bound += binding.player == 1 ? 1 : 0;
        expect(bound == 2, "both teammates' seats are bound to the co-op tactical player");
    }
    for (std::uint64_t tick = 31; tick <= 100; ++tick) {
        expect(pair.run_to(tick), "co-op child advances through agreed ticks");
        if (pair.lives[0]->frame().conflict) expect(pair.galaxy_frame(0) == before && pair.galaxy_frame(1) == before,
            "the campaign does not advance while the co-op battle runs");
    }
    expect(!pair.lives[0]->frame().conflict && !pair.lives[1]->frame().conflict, "both peers return from the co-op battle");
    expect(pair.run_to(120) && pair.galaxy_frame(0) > before && pair.galaxy_frame(0) == pair.galaxy_frame(1),
        "the campaign resumes equally after both teammates return");
    for (auto& live : pair.lives) live->stop();
    expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), "co-op battle never fails the session");
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "co-op battle has equal digests every tick");
}

// N live peers over one setup (the Pair fixture's shape, any peer count; one human seat per peer, one worker count per peer).
// Transports and matches are declared first: they must outlive the live sessions.
struct Peers {
    Peers(galactic::GalacticSetup initial, std::vector<std::size_t> workers,
        const std::function<void(viewer::GalacticLanOptions&, net::PeerIndex)>& configure = {})
        : setup(std::move(initial)), humans(human_seats(setup)), pipes(static_cast<std::uint32_t>(workers.size())),
          worker_counts(std::move(workers)) {
        if (humans.size() != worker_counts.size()) throw std::runtime_error("the fixture needs one human seat per peer");
        viewer::GalacticLanOptions options;
        options.clock_policy = net::GalacticClockPolicy::limited;
        for (const auto human : humans) options.seats.push_back({human, true});
        options.exchange_every = 10;
        options.waiting_notice_ms = 3000;
        options.final_tick_count = net::max_session_ticks;
        transports.resize(humans.size());
        matches.resize(humans.size());
        lives.resize(humans.size());
        logged.resize(humans.size());
        for (net::PeerIndex peer = 0; peer < humans.size(); ++peer) {
            transports[peer] = std::make_unique<PipeTransport>(pipes, peer);
            auto local_options = options;
            if (configure) configure(local_options, peer);
            local_options.diagnostic_sink = [this, peer](const std::string_view line) {
                const std::lock_guard lock(logged_mutex); logged[peer].emplace_back(line);
            };
            matches[peer] = std::make_unique<viewer::GalacticLanMatch>(*transports[peer], std::move(local_options));
        }
    }
    ~Peers() {
        for (auto& live : lives) if (live) live->stop();
    }
    void start(const net::PeerIndex peer, const std::function<void(LiveGameSession::Options&)>& tweak = {}) {
        LiveGameSession::Options options;
        options.workers = worker_counts[peer];
        options.pacing = LiveGameSession::Pacing::driven;
        options.step_driver = matches[peer]->driver();
        if (tweak) tweak(options);
        lives[peer] = require(LiveGameSession::start(setup, std::move(options)));
    }
    void order(const net::PeerIndex peer, galactic::CommandPayload payload) {
        lives[peer]->submit(LiveGameOrder{humans[peer], std::move(payload), {}});
    }
    bool run_to(const std::uint64_t tick) {
        const auto began = std::chrono::steady_clock::now();
        bool reached = true;
        auto cursor = lives[0]->completed_tick();
        do {
            cursor = std::min<std::uint64_t>(tick, cursor + 20);
            report_battles_ready(lives, humans, ready_sent);
            for (auto& live : lives) live->advance_to(cursor);
            for (auto& live : lives) reached = live->wait_for(cursor, 30s) && reached;
            for (const auto& live : lives) reached = reached && !live->failure();
        } while (cursor < tick && reached);
        if (!reached) explain_stopped_run(lives, matches, tick, began, run_explained);
        return reached;
    }
    bool run_explained{};
    std::vector<eawr::sim::EntityId> ready_sent;
    [[nodiscard]] std::uint64_t galaxy_frame(const net::PeerIndex peer) const {
        return static_cast<std::uint64_t>(lives[peer]->frame().latest->clock().galactic_frame);
    }
    galactic::GalacticSetup setup;
    std::vector<eawr::sim::SeatId> humans;
    Pipes pipes;
    std::vector<std::size_t> worker_counts;
    std::vector<std::unique_ptr<PipeTransport>> transports;
    std::vector<std::unique_ptr<viewer::GalacticLanMatch>> matches;
    std::vector<std::unique_ptr<LiveGameSession>> lives;
    // Every save-log line each peer printed (read it after stop(): the writer's line waits for its disk write).
    std::vector<std::vector<std::string>> logged;
    std::mutex logged_mutex;
    [[nodiscard]] std::size_t logged_count(const net::PeerIndex peer, const std::string_view code) {
        const std::lock_guard lock(logged_mutex);
        return static_cast<std::size_t>(std::count_if(logged[peer].begin(), logged[peer].end(),
            [&](const auto& line) { return line.rfind(code, 0) == 0; }));
    }
};

// An MP room whose conflict is between two AI factions: the two humans are both outside the battle.
galactic::GalacticSetup ai_only_child_setup() {
    auto initial = multiplayer_child_setup(4);
    for (auto& seat : initial.seats) {
        if (seat.seat_id.value == 1) seat.player = 3;
        else if (seat.seat_id.value == 2) seat.player = 4;
        else if (seat.seat_id.value == 3) seat.player = 1;
        else if (seat.seat_id.value == 4) seat.player = 2;
    }
    initial.observer->human_observers = {3, 4};
    for (auto& player : initial.observer->players) player.ai = player.player <= 2;
    for (auto& player : initial.victory->context.players) { player.human = player.player > 2; player.ai = !player.human; }
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}, {2, {2}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id > 2 ? galactic::FactionControl::human : galactic::FactionControl::ai,
            galactic::FactionControl::ai, {}, {}});
    return initial;
}

// #10375: two seats outside the battle both press "Watch battle" (the session's spectate choice), one after the other. Each gets
// the view-only battle with its own read-only feed, neither commands anything, and the battle's end returns both to the galaxy.
void multiplayer_two_seats_watch(const std::array<std::size_t, 2> workers) {
    const std::string label = "two watching seats, workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
    const auto initial = ai_only_child_setup();
    Peers peers(initial, {workers[0], workers[1]});
    // Armed, unlike the held child of the readiness case below: this battle has to end.
    const auto services = child_services(initial, false, true, 450, true, true, false, false, false, true);
    services->loading_presentation = [](const auto&, const auto&) {
        return eawr::core::Result<std::shared_ptr<const eawr::platform::PreparedCampaignBattle>>::success(
            std::make_shared<const eawr::platform::PreparedCampaignBattle>());
    };
    for (net::PeerIndex peer = 0; peer < 2; ++peer)
        peers.start(peer, [services](auto& options) { options.services = services; });
    std::uint64_t tick = 0;
    const auto step = [&] {
        tick += 2;
        for (auto& live : peers.lives) live->advance_to(tick);
        bool reached = true;
        for (auto& live : peers.lives) reached = live->wait_for(tick, 30s) && reached && !live->failure();
        return reached;
    };
    const auto watches = [&](const net::PeerIndex peer) {
        return eawr::viewer::galactic::battle_can_watch(peers.lives[peer]->frame(peers.humans[peer]), peers.humans[peer]);
    };
    eawr::platform::LiveGameFrame opened;
    while (tick < 40 && !(opened.conflict && opened.battle_join)) { expect(step(), label + "peers advance"); opened = peers.lives[0]->frame(); }
    if (!opened.conflict || !opened.battle_join) { expect(false, label + "the AI-only child opens"); return; }
    const auto conflict = opened.conflict->id;
    peers.order(0, galactic::JoinBattleSide{conflict, galactic::BattleJoinSide::spectate});
    for (unsigned round = 0; round < 8; ++round) expect(step(), label + "the first press is agreed");
    expect(!watches(1) && peers.lives[1]->frame(peers.humans[1]).battle_join
        && !peers.lives[1]->battle_feed(conflict, peers.humans[1]), label + "one seat's press leaves the other one out");
    peers.order(1, galactic::JoinBattleSide{conflict, galactic::BattleJoinSide::spectate});
    for (unsigned round = 0; round < 60 && !(watches(0) && watches(1)); ++round) expect(step(), label + "the second press is agreed");
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        expect(watches(peer) && frame.battle_join && eawr::viewer::galactic::battle_seat_view(frame, peers.humans[peer])
                == eawr::viewer::galactic::BattleSeatView({true, frame.battle_join->first_player, false})
            && eawr::viewer::galactic::battle_mount_awaited(frame, peers.humans[peer])
            && peers.lives[peer]->battle_feed(conflict, peers.humans[peer]),
            label + "each watching seat enters the view-only battle with a feed, peer " + std::to_string(peer));
    }
    for (unsigned round = 0; round < 1500 && (peers.lives[0]->frame().conflict || peers.lives[1]->frame().conflict); ++round)
        expect(step(), label + "the watched battle advances");
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        if (frame.conflict) std::cerr << label << "still in conflict at tick " << tick << ", child tick "
            << (frame.battle ? frame.battle->completed_tick() : 0) << ", summary hold " << frame.summary_hold << "\n";
        expect(!frame.conflict && !watches(peer) && !eawr::viewer::galactic::battle_seat_view(frame, peers.humans[peer]).enter
            && !eawr::viewer::galactic::battle_mount_awaited(frame, peers.humans[peer]),
            label + "the battle's end returns the watching seat to the galaxy, peer " + std::to_string(peer));
    }
    for (auto& live : peers.lives) live->stop();
    expect(peers.lives[0]->record() == peers.lives[1]->record(), label + "both peers record identical replays");
}

// AI-only child staged in an MP room: neither uninvolved human reports a battle view.
void multiplayer_ai_only_child_ready() {
    const auto initial = ai_only_child_setup();
    Peers peers(initial, {1, 4});
    const auto services = child_services(initial, false, true, 450, true, true);
    for (net::PeerIndex peer = 0; peer < 2; ++peer)
        peers.start(peer, [services](auto& options) { options.services = services; });
    // Step explicitly, without the fixture's automatic ready-report helper.
    const auto step_to = [&](std::uint64_t tick) {
        for (auto& live : peers.lives) live->advance_to(tick);
        bool reached = true;
        for (auto& live : peers.lives) reached = live->wait_for(tick, 30s) && reached && !live->failure();
        return reached;
    };
    // #9635: both uninvolved humans already stay out, so the roles are decided from the first tick; with no fighter's view to wait
    // for, the window stays open for them until the join countdown, when the battle starts as it did before.
    eawr::platform::LiveGameFrame opened;
    for (std::uint64_t tick = 2; tick <= 40 && !(opened.conflict && opened.battle_join); tick += 2) {
        expect(step_to(tick), "AI-only peers advance");
        opened = peers.lives[0]->frame();
    }
    expect(opened.conflict && opened.battle_join && opened.battle_join->resolved && !opened.battle_join->ready_resolved
        && opened.latest->seat_control() && opened.latest->seat_control()->battle,
        "AI-only child opens with the roles decided and the window held for the bystanders");
    if (!opened.conflict || !opened.battle_join || !opened.latest->seat_control() || !opened.latest->seat_control()->battle) return;
    const auto conflict = opened.conflict->id;
    const auto deadline = opened.latest->seat_control()->battle->ready_deadline_tick;
    expect(std::all_of(opened.latest->seat_control()->battle->joins.begin(), opened.latest->seat_control()->battle->joins.end(),
        [](const auto& row) { return row.side == galactic::BattleJoinSide::stay_out; }), "both uninvolved humans stay out without pressing anything");
    expect(deadline - opened.latest->seat_control()->battle->started_tick == 450U, "the window lasts the join countdown, not the 10 minute readiness time");
    expect(step_to(opened.session_tick + 10), "AI-only peers advance with the uninvolved humans staying out");
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        expect(frame.session_tick < deadline, "AI-only check precedes the join countdown");
        expect(frame.battle_join && frame.battle_join->resolved && !frame.battle_join->ready_resolved && frame.battle_join->unready.empty()
            && frame.battle_join->pending.size() == 2 && frame.battle && frame.battle->completed_tick() == 0,
            "the child waits at tick zero while both bystanders keep their choice, and nobody is unready");
    }
    expect(step_to(deadline + 20), "AI-only peers advance through the join countdown");
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        // The child may already be over on a fast run; while it is published the window is closed and the child runs.
        if (frame.conflict) {
            expect(frame.battle_join && frame.battle_join->resolved && frame.battle_join->ready_resolved && frame.battle_join->unready.empty()
                && frame.battle_join->pending.size() == 2, "AI-only join and ready gate are decided on each peer at the countdown; the bystanders keep their stay_out / spectate switch");
            expect(frame.battle && frame.battle->completed_tick() > 0, "AI-only child advances on each peer without reports");
        }
        expect(!eawr::platform::battle_ready_order(frame, peers.humans[peer], conflict),
            "staying out cannot produce a ready report");
    }
    for (auto& live : peers.lives) {
        live->stop();
        const auto commands = live->record().commands;
        expect(std::none_of(commands.begin(), commands.end(), [](const auto& command) {
            return std::holds_alternative<galactic::BattleViewReady>(command.payload);
        }), "no ready reports were submitted");
    }
}

// D11-D13 (legacy #8082) / #9635: two teammates of one faction fight an AI faction while a third human, of another faction, is in
// neither fighting faction. That player stays out of the battle from the first tick (no battle view, no feed, the galaxy
// keeps its orders) and, until the fighters' battle views are loaded and the battle starts, may press the one button to
// spectate (and back to staying out) or join a side; every press is the agreed join command, the peers keep equal digests and
// the bystander seat never issues a battle command of its own. Nothing waits for the join deadline.
enum class BystanderJoin { player_team, ai_side, stay_out, spectate };
struct BystanderRun {
    std::vector<std::string> session_hashes, battle_hashes;
    galactic::GalacticReplay replay;
};
BystanderRun multiplayer_battle_join_three_peers(const std::array<std::size_t, 3> workers, const BystanderJoin mode,
    const bool switch_watch = true) {
    // The battle player the bystander ends on (0: none, it stays on the galaxy or watches).
    const eawr::sim::galactic::PlayerId expected_player = mode == BystanderJoin::player_team ? 1 : mode == BystanderJoin::ai_side ? 2 : 0;
    const bool spectates = mode == BystanderJoin::spectate;
    const std::string label = std::string(mode == BystanderJoin::player_team ? "chosen" : mode == BystanderJoin::ai_side ? "AI side" : mode == BystanderJoin::stay_out ? "stay out" : "spectate")
        + ", workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + "/" + std::to_string(workers[2]) + ": ";
    auto initial = multiplayer_child_setup(3);
    
    for (auto& seat : initial.seats) {
        if (seat.seat_id.value == 1 || seat.seat_id.value == 2) { seat.player = 1; seat.human_side_id = 1; }
        else if (seat.seat_id.value == 3) seat.player = 2;
    }
    // The third human faction: its own side, in neither fighting faction (player 2 is the AI the team fights).
    initial.seats.push_back({eawr::sim::SeatId{4}, 3, eawr::sim::SeatKind::human, 3, true, 2});
    initial.observer->human_observers = {1, 3};
    for (auto& player : initial.observer->players) player.ai = player.player == 2;
    for (auto& player : initial.victory->context.players) { player.human = player.player != 2; player.ai = !player.human; }
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}, {2, {4}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id != 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    // #8956: the room's paused-galaxy policy; a stay-out seat's orders follow what a paused galaxy admits (#9283).
    if (!initial.fleet_control) {
        initial.rules.maximum_fleet_movement_distance = math::Fixed::from_integer(5000).value();
        initial.fleet_control.emplace();
        for (const auto& fleet : initial.fleets) for (const auto& member : fleet.members)
            if (std::none_of(initial.fleet_control->types.begin(), initial.fleet_control->types.end(), [&](const auto& row) { return row.type == member.type; }))
                initial.fleet_control->types.push_back({member.type, false, true, false});
        std::sort(initial.fleet_control->types.begin(), initial.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    }
    initial.fleet_control->pause = galactic::PausePolicy::admit_all();
    Peers peers(initial, std::vector<std::size_t>(workers.begin(), workers.end()));
    const auto services = child_services(initial, false, true, 450, true);
    // #8821: a loading presentation, so loading() has facts to withhold while the join is open.
    services->loading_presentation = [](const auto&, const auto&) {
        return eawr::core::Result<std::shared_ptr<const eawr::platform::PreparedCampaignBattle>>::success(
            std::make_shared<const eawr::platform::PreparedCampaignBattle>());
    };
    const auto configure = [services](auto& options) { options.services = services; };
    for (net::PeerIndex peer = 0; peer < 3; ++peer) peers.start(peer, configure);
    expect(peers.run_to(10), label + "three peers reach the conflict boundary");
    const auto pending = peers.lives[0]->frame().pending_conflict;
    expect(pending && peers.lives[1]->frame().pending_conflict && peers.lives[2]->frame().pending_conflict,
        label + "the team's conflict with the AI is pending on all three peers");
    if (!pending) return {};
    const auto conflict = pending->conflict.id;
    const auto bystander = peers.humans[2];
    // The fighters' battle-view reports are held back, so the gate stays open: the window in which the bystander still chooses.
    hold_ready_reports(peers, conflict);
    peers.order(0, galactic::BattleChoice{conflict, true});
    expect(peers.run_to(30), label + "the team's Begin settles the vote");
    const std::vector<eawr::sim::SeatId> fighters{peers.humans[0], peers.humans[1]};
    for (net::PeerIndex peer = 0; peer < 3; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        expect(frame.battle && frame.conflict && !frame.pending_conflict, label + "the tactical child exists on every peer, bystander included");
        if (!frame.conflict || !frame.battle) continue;
        expect(frame.battle->completed_tick() == 0, label + "the child waits for the fighters' battle views");
        const auto& join = frame.battle_join;
        expect(join && join->resolved && !join->ready_resolved && join->conflict == conflict && join->first_player == 1 && join->second_player == 2
            && join->pending == std::vector<eawr::sim::SeatId>{bystander} && join->unready == fighters,
            label + "the roles are decided from the start (the bystander stays out); the bystander can still choose and only the fighters are awaited");
        std::size_t team{}, idle{};
        for (const auto& binding : frame.conflict->seats) {
            team += binding.player == 1 ? 1 : 0;
            idle += binding.seat == bystander && binding.player == 0 ? 1 : 0;
        }
        expect(team == 2 && idle == 1, label + "the teammates are bound to the team's player, the bystander has no battle player");
    }
    // The viewer's side of it: the dialog for the bystander, none for the teammates; the fighters load at once, the bystander does not.
    const auto bystander_frame = peers.lives[2]->frame(bystander);
    const auto player_frame = peers.lives[0]->frame(peers.humans[0]);
    for (net::PeerIndex peer = 0; peer < 3; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        expect(!eawr::platform::battle_join_open(frame), label + "no legacy join is open on any peer");
        expect((eawr::viewer::galactic::battle_seat_view(frame, peers.humans[peer])
                == eawr::viewer::galactic::BattleSeatView({true, 1, true})) == (peer != 2)
            && (peer == 2 || peers.lives[peer]->loading(peers.humans[peer])),
            label + "a fighter enters and loads the battle while the bystander still chooses; the bystander does not");
        expect(eawr::viewer::galactic::battle_mount_awaited(frame, peers.humans[peer]) == (peer != 2),
            label + "a load waits for the battle on the fighters' seats only");
    }
    expect(!peers.lives[2]->battle_feed(conflict, bystander) && !eawr::viewer::galactic::battle_can_watch(bystander_frame, bystander),
        label + "a seat that stays out has no battle feed and cannot watch");
    expect(eawr::platform::battle_join_order(bystander_frame, bystander, conflict, true)
        && eawr::platform::battle_join_order(bystander_frame, bystander, conflict, false)
        && !eawr::platform::battle_join_order(player_frame, peers.humans[0], conflict, true)
        && !eawr::platform::battle_join_order(bystander_frame, bystander, conflict + 1, true)
        && eawr::platform::battle_join_order(bystander_frame, bystander, conflict, galactic::BattleJoinSide::stay_out)
        && eawr::platform::battle_join_order(bystander_frame, bystander, conflict, galactic::BattleJoinSide::spectate)
        && !eawr::platform::battle_join_order(player_frame, peers.humans[0], conflict, galactic::BattleJoinSide::spectate),
        label + "only the bystander seat can choose, and only for this conflict");
    eawr::viewer::galactic::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("FixturePlanet"); };
    names.side = [](auto player) { eawr::viewer::galactic::BattleDialogSide side; side.name = "Faction" + std::to_string(player); return side; };
    const auto dialog = eawr::viewer::galactic::live_battle_dialog_view(bystander_frame, bystander, 3, {}, names);
    expect(dialog.join && dialog.join_allowed && !dialog.join_spectating && !dialog.join_waiting
        && dialog.phase == eawr::viewer::galactic::BattleDialogPhase::choice
        && dialog.join_sides[0].name == "Faction1" && dialog.join_sides[1].name == "Faction2" && !dialog.pending_countdown,
        label + "the bystander's dialog offers the two sides and the stay-out state, with no countdown");
    {
        const auto teammate = eawr::viewer::galactic::live_battle_dialog_view(player_frame, peers.humans[0], 1, {}, names);
        expect(!teammate.join && !teammate.join_waiting, label + "a teammate has no join dialog and nothing to wait for");
    }
    expect(peers.run_to(60) && peers.lives[0]->frame().battle->completed_tick() == 0 && peers.lives[2]->frame().battle->completed_tick() == 0,
        label + "the battle does not start while a fighter's view is still loading");
    const auto choice_on = [&](const net::PeerIndex peer) {
        std::optional<galactic::BattleJoinSide> side;
        const auto frame = peers.lives[peer]->frame();
        if (frame.latest && frame.latest->seat_control() && frame.latest->seat_control()->battle)
            for (const auto& row : frame.latest->seat_control()->battle->joins) if (row.seat == bystander) side = row.side;
        return side;
    };
    const auto advance = [&](const std::uint64_t ticks) { return peers.run_to(peers.lives[0]->frame().session_tick + ticks); };
    const auto agreed = [&](const galactic::BattleJoinSide side) {
        for (net::PeerIndex peer = 0; peer < 3; ++peer) if (choice_on(peer) != side) return false;
        return true;
    };
    expect(agreed(galactic::BattleJoinSide::stay_out), label + "every peer agrees the bystander starts out of the battle");
    if (mode == BystanderJoin::spectate) {
        // The button toggles stay_out <-> spectate until the battle starts; every press is one agreed join command.
        for (const auto side : {galactic::BattleJoinSide::spectate, galactic::BattleJoinSide::stay_out, galactic::BattleJoinSide::spectate}) {
            peers.order(2, galactic::JoinBattleSide{conflict, side});
            expect(advance(20) && agreed(side), label + "the bystander's switch is agreed on every peer");
            const auto now = eawr::viewer::galactic::live_battle_dialog_view(peers.lives[2]->frame(bystander), bystander, 3, {}, names);
            expect(now.join && now.join_allowed && now.join_spectating == (side == galactic::BattleJoinSide::spectate),
                label + "the dialog follows the agreed state and the button stays usable");
        }
    } else if (expected_player != 0) {
        const auto chosen = mode == BystanderJoin::ai_side ? galactic::BattleJoinSide::second : galactic::BattleJoinSide::first;
        peers.order(2, galactic::JoinBattleSide{conflict, chosen});
        expect(advance(20) && agreed(chosen), label + "the bystander's side is agreed on every peer");
        const auto now = eawr::viewer::galactic::live_battle_dialog_view(peers.lives[2]->frame(bystander), bystander, 3, {}, names);
        expect(!now.join, label + "a seat that joined a side has no join dialog left");
        peers.order(2, galactic::JoinBattleSide{conflict, galactic::BattleJoinSide::stay_out});
        expect(advance(20) && agreed(chosen), label + "a joined side is never given up");
    }
    // The last fighter views report (the joined bystander's too): the battle starts and the window closes on every peer.
    send_ready_reports(peers, conflict);
    for (unsigned step = 0; step < 60; ++step) {
        bool started = true;
        for (net::PeerIndex peer = 0; peer < 3; ++peer) {
            const auto frame = peers.lives[peer]->frame();
            started = started && frame.battle_join && frame.battle_join->ready_resolved;
        }
        if (started) break;
        expect(advance(1), label + "the reports are agreed");
    }
    for (net::PeerIndex peer = 0; peer < 3; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        expect(frame.battle_join && frame.battle_join->resolved && frame.battle_join->ready_resolved
            && frame.battle_join->pending.size() == (expected_player == 0 ? 1U : 0U),
            label + "a joined side is final on every peer once the battle has started; a bystander keeps its stay_out / spectate switch (#9966)");
        if (!frame.conflict) continue;
        const auto joined = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(), [&](const auto& row) { return row.seat == bystander; });
        expect(joined != frame.conflict->seats.end() && joined->player == expected_player,
            label + "the bystander is bound as it chose (or stays out) on every peer");
        // #6166: seat 3 is the AI's own seat; it commands its side only while no human joined it.
        expect(std::any_of(frame.conflict->seats.begin(), frame.conflict->seats.end(), [](const auto& row) { return row.seat.value == 3 && row.player == 2; })
            == (mode != BystanderJoin::ai_side),
            label + "the AI's seat commands its side only without a joiner on it");
    }
    expect(!eawr::platform::battle_join_order(peers.lives[2]->frame(bystander), bystander, conflict, true)
        && !eawr::platform::battle_join_order(peers.lives[2]->frame(bystander), bystander, conflict, false)
        && eawr::platform::battle_join_order(peers.lives[2]->frame(bystander), bystander, conflict, galactic::BattleJoinSide::spectate).has_value()
            == (expected_player == 0),
        label + "once the battle has started no side can be joined; a bystander can still switch stay_out / spectate (#9966)");
    // #9283: the same seat also gives an independent galaxy order while the battle runs. It applies at once on every peer (the galaxy
    // stays frozen for its clock), peers inside and outside the battle keep equal digests, and the returned galaxy has it.
    // #9545: it is given as soon as the battle runs (the fighters have reported), not at the end of the fixed 20-tick step: the battle
    // lasts about 28 ticks from the join, so an order given then lands within the input delay with the battle still running.
    std::optional<std::pair<eawr::sim::EntityId, std::uint8_t>> stay_out_slot;
    std::uint64_t stay_out_frozen{};
    bool stay_out_checked = false;
    const bool bystander_mounts = expected_player != 0;
    if (!bystander_mounts) {
        {   // a seat that stays out or spectates keeps its galaxy orders
            for (unsigned step = 0; step < 20; ++step) {
                const auto now = peers.lives[2]->frame(bystander);
                if (now.battle && now.battle->completed_tick() > 0 && now.battle_join && now.battle_join->ready_resolved) break;
                expect(peers.run_to(peers.lives[0]->frame().session_tick + 1), label + "fighters report after the join resolves");
            }
            const auto fleets = peers.lives[2]->frame().latest->fleets();
            const auto own = std::find_if(fleets.begin(), fleets.end(), [](const auto& fleet) { return fleet.owner == 3; });
            expect(own != fleets.end(), label + "the stay-out seat's faction has a fleet to order");
            if (own != fleets.end()) {
                const auto slot = static_cast<std::uint8_t>((own->orbit_slot + 1) % 3);
                stay_out_frozen = peers.lives[0]->frame().latest->completed_tick();
                peers.order(2, galactic::SetFleetOrbitSlot{own->id, slot});
                stay_out_slot = std::pair{own->id, slot};
            }
        }
        expect(peers.run_to(peers.lives[0]->frame().session_tick + (stay_out_slot ? 2 : 20)), label + "fighters report after the join resolves");
        const auto frame = peers.lives[2]->frame(bystander);
        expect(frame.battle && frame.battle->completed_tick() > 0 && frame.battle_join->ready_resolved
            && !eawr::platform::battle_ready_order(frame, bystander, conflict),
            label + "fighters start without a stay-out report");
        expect(eawr::viewer::galactic::battle_can_watch(frame, bystander) == spectates
            && !eawr::viewer::galactic::battle_can_watch(frame, peers.humans[0]),
            label + "only a seat that chose to spectate can watch");
        for (int visit = 0; visit < 3; ++visit) {
            if (!spectates || !switch_watch) {
                expect(peers.run_to(peers.lives[0]->frame().session_tick + 1), label + "the unwatched battle advances");
                continue;
            }
            const auto view = peers.lives[2]->frame(bystander);
            expect(eawr::viewer::galactic::battle_seat_view(view, bystander)
                == eawr::viewer::galactic::BattleSeatView({true, view.battle_join ? view.battle_join->first_player : 0, false}),
                label + "a spectating seat enters the battle without being asked again, in a view-only perspective");
            // Exercise the same handoff selection with each watched side as the defender.
            auto objective_frame = view;
            auto objective_conflict = std::make_shared<eawr::campaign::ConflictRecord>(*view.conflict);
            objective_frame.conflict = objective_conflict;
            const auto watched = view.battle_join->first_player;
            const std::vector<eawr::sim::tactical::Player> sides{{watched, 42, 0, 0}, {99, 73, 0, 0}};
            objective_conflict->defender = watched;
            expect(eawr::viewer::galactic::handoff_objective_defender(objective_frame, bystander, false, sides),
                label + "a spectator watching the defending side gets DEFEND");
            objective_conflict->defender = 99;
            expect(!eawr::viewer::galactic::handoff_objective_defender(objective_frame, bystander, false, sides),
                label + "a spectator watching the attacking side gets ATTACK");
            auto feed = peers.lives[2]->battle_feed(conflict, bystander);
            expect(bool(feed), label + "a spectating seat has a spectator feed");
            if (feed) {
                const auto before = feed->agreed_pacing();
                feed->set_paused(true);
                feed->set_target_rate(1);
                const auto after = feed->agreed_pacing();
                expect(before && after && before->paused == after->paused && before->target_rate == after->target_rate,
                    label + "the spectator feed cannot change shared pacing");
            }
            expect(eawr::viewer::galactic::battle_seat_view(view, bystander, true) == eawr::viewer::galactic::BattleSeatView{},
                label + "the local switch to the galaxy leaves the spectator view");
            expect(peers.run_to(peers.lives[0]->frame().session_tick + 1), label + "the watched battle advances");
        }
    }
    // The same load, after the join resolved: only a seat with a battle player is still awaited. The stay-out bystander
    // must leave the loading state (it never mounts, so it never signals readiness).
    for (net::PeerIndex peer = 0; peer < 3; ++peer) {
        const bool awaited = peer != 2 || bystander_mounts || spectates; // a spectator mounts the battle at its start
        expect(eawr::viewer::galactic::battle_mount_awaited(peers.lives[peer]->frame(peers.humans[peer]), peers.humans[peer]) == awaited,
            label + "after the join resolves a seat is awaited for the battle only when it has a battle player");
    }
    expect((eawr::viewer::galactic::battle_seat_view(peers.lives[2]->frame(bystander), bystander)
            == eawr::viewer::galactic::BattleSeatView({true, expected_player, true}))
            == bystander_mounts
        && bool(peers.lives[2]->battle_feed(conflict, bystander)) == (bystander_mounts || spectates),
        label + "a joined bystander enters the battle with its own feed, a spectator with a read-only one; one that stays out has neither");
    for (net::PeerIndex peer = 0; peer < 3; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        const bool mounts = peer != 2 || bystander_mounts;
        expect(!eawr::platform::battle_join_open(frame)
            && (eawr::viewer::galactic::battle_seat_view(frame, peers.humans[peer])
                == eawr::viewer::galactic::BattleSeatView({true, peer == 2 ? expected_player : 1U, true})) == mounts
            && (!mounts || peers.lives[peer]->loading(peers.humans[peer])),
            label + "once the join is decided every seat with a battle player enters and loads together");
        const auto after = eawr::viewer::galactic::live_battle_dialog_view(frame, peers.humans[peer], 1, {}, names);
        expect((peer == 2 && !bystander_mounts ? after.join && !after.join_sides_allowed && after.join_allowed : !after.join) && !after.join_waiting,
            label + "once the battle runs only a bystander keeps the prompt, with the side buttons closed and the spectate switch open");
    }
    if (mode == BystanderJoin::ai_side) {
        // The fixture's AI attacks on its own from battle tick 20. With a joiner on its side it gives no attack order: nothing happens
        // until the joiner orders the attack, and that order ends the battle.
        const auto feed = peers.lives[2]->battle_feed(conflict, bystander);
        const auto attacks = [&] {
            const auto log = feed ? feed->record() : eawr::sim::tactical::TacticalReplay{};
            return std::count_if(log.commands.begin(), log.commands.end(), [](const auto& command) {
                return std::holds_alternative<eawr::sim::tactical::AttackPayload>(command.payload); });
        };
        expect(advance(60) && peers.lives[0]->frame().conflict && feed && attacks() == 0,
            label + "the AI gives no attack order to the side the joiner took");
        const auto battle = peers.lives[2]->frame(bystander).battle;
        eawr::sim::EntityId own{}, target{};
        if (battle) for (const auto& unit : battle->instances()) {
            if (unit.owner == 2) own = unit.entity_id;
            if (unit.owner == 1) target = unit.entity_id;
        }
        expect(own != 0 && target != 0, label + "both sides still have their unit");
        if (feed) feed->submit({2, {own}, eawr::sim::tactical::AttackPayload{target}, {}});
    }
    std::uint64_t tick = peers.lives[0]->frame().session_tick;
    // Step 1: a seat that stays out keeps the galaxy HUD, so its own galactic order (a speed change) is still agreed and applied.
    if (!bystander_mounts) peers.order(2, galactic::SetSpeed{false, double_speed});
    std::array<bool, 3> stay_out_landed{};
    auto fighter_feed = peers.lives[0]->battle_feed(conflict, peers.humans[0]);
    auto other_fighter_feed = peers.lives[1]->battle_feed(conflict, peers.humans[1]);
    std::vector<std::string> battle_hashes;
    bool compared_battle_hashes = false;
    // #9965: every order of the seat that stays out is published to the presentation exactly once. The held orders replace the
    // frozen galaxy snapshot, which keeps all earlier events; the event feed must not hand an earlier order out again, because the
    // viewer plays one acknowledgement cue per published movement event.
    std::array<std::uint64_t, 3> event_cursor{};
    std::array<std::map<std::tuple<std::uint64_t, int, std::uint64_t, std::uint64_t, std::uint64_t>, std::size_t>, 3> published_orders;
    for (const auto limit = tick + 300; peers.lives[0]->frame().conflict && tick < limit;) {
        if (fighter_feed) battle_hashes = fighter_feed->tick_hashes();
        if (spectates && switch_watch && !battle_hashes.empty()) {
            if (const auto spectator_feed = peers.lives[2]->battle_feed(conflict, bystander)) {
                expect(other_fighter_feed && other_fighter_feed->tick_hashes() == battle_hashes
                    && spectator_feed->tick_hashes() == battle_hashes,
                    label + "all three peers have equal battle hashes");
                compared_battle_hashes = true;
            }
        }
        expect(peers.run_to(++tick), label + "the battle advances through agreed ticks");
        for (net::PeerIndex peer = 0; peer < 3; ++peer) {
            const auto fresh = peers.lives[peer]->galactic_events_after(event_cursor[peer]);
            event_cursor[peer] = fresh.through;
            for (const auto& row : fresh.events)
                if (!row.feedback && !row.construction_options_player && row.event.producer == bystander && row.event.sequence != 0)
                    ++published_orders[peer][{row.event.tick, static_cast<int>(row.event.kind), row.event.producer.value,
                        row.event.subject, row.event.sequence}];
        }
        if (stay_out_slot && !stay_out_checked) {
            // The order lands on its stamped tick (the submitting peer's tick plus the input delay), not after a fixed number of
            // steps (#9545): wait on the agreed tick. The final digest and replay comparisons below prove every peer applied it at the same tick.
            for (net::PeerIndex peer = 0; peer < 3; ++peer) {
                if (stay_out_landed[peer]) continue;
                const auto frame = peers.lives[peer]->frame();
                const auto now = frame.latest->fleets();
                const auto moved = std::find_if(now.begin(), now.end(), [&](const auto& fleet) { return fleet.id == stay_out_slot->first; });
                stay_out_landed[peer] = moved != now.end() && moved->orbit_slot == stay_out_slot->second;
                if (stay_out_landed[peer])
                    expect(frame.conflict && frame.latest->completed_tick() == stay_out_frozen,
                        label + "the stay-out order applied during the battle on every peer, the galaxy clock frozen");
            }
            stay_out_checked = stay_out_landed[0] && stay_out_landed[1] && stay_out_landed[2];
        }
        // #9545 edge: the seat keeps giving orders until the battle is over. The last ones are given inside the input delay of its end,
        // so they are stamped for a tick after it: each applies on the galaxy after the return (the final slot below is the last one
        // given, on every peer), none is dropped.
        if (stay_out_slot && stay_out_checked && peers.lives[0]->frame().conflict) {
            stay_out_slot->second = static_cast<std::uint8_t>((stay_out_slot->second + 1) % 3);
            peers.order(2, galactic::SetFleetOrbitSlot{stay_out_slot->first, stay_out_slot->second});
        }
    }
    if (stay_out_slot) expect(stay_out_checked, label + "the stay-out order was checked while the battle ran");
    if (stay_out_slot)
        for (net::PeerIndex peer = 0; peer < 3; ++peer) {
            const auto& rows = published_orders[peer];
            expect(!rows.empty(), label + "the orders of the seat that stays out reach the event feed on every peer");
            expect(std::none_of(rows.begin(), rows.end(), [](const auto& row) { return row.second != 1; }),
                label + "no order given during the battle is published twice (#9965), peer " + std::to_string(peer));
        }
    if (spectates && switch_watch) expect(compared_battle_hashes, label + "compared nonempty battle hashes");
    expect(!peers.lives[0]->frame().conflict && !peers.lives[1]->frame().conflict && !peers.lives[2]->frame().conflict,
        label + "all three peers return from the battle");
    expect(peers.run_to(tick + 30) && peers.galaxy_frame(0) == peers.galaxy_frame(1) && peers.galaxy_frame(1) == peers.galaxy_frame(2),
        label + "the campaign resumes equally on all three peers");
    if (!bystander_mounts)
        for (net::PeerIndex peer = 0; peer < 3; ++peer)
            expect(peers.lives[peer]->frame().latest->clock().strategic_speed == double_speed,
                label + "the stay-out seat's own galactic order applied on every peer");
    if (stay_out_slot)
        for (net::PeerIndex peer = 0; peer < 3; ++peer) {
            const auto fleets = peers.lives[peer]->frame().latest->fleets();
            const auto kept = std::find_if(fleets.begin(), fleets.end(), [&](const auto& fleet) { return fleet.id == stay_out_slot->first; });
            expect(kept != fleets.end() && kept->orbit_slot == stay_out_slot->second, label + "the order given during the battle survives the return");
        }
    for (auto& live : peers.lives) live->stop();
    expect(!peers.lives[0]->failure() && !peers.lives[1]->failure() && !peers.lives[2]->failure(),
        label + "a joining bystander never fails a peer");
    expect(peers.lives[0]->tick_hashes() == peers.lives[1]->tick_hashes() && peers.lives[1]->tick_hashes() == peers.lives[2]->tick_hashes(),
        label + "the bystander compares equal digests every tick");
    expect(peers.lives[0]->record() == peers.lives[1]->record() && peers.lives[1]->record() == peers.lives[2]->record(),
        label + "watched and unwatched peers record identical replays");
    const auto commands = peers.lives[2]->record().commands;
    expect(std::any_of(commands.begin(), commands.end(), [&](const auto& command) {
        return command.key.seat == bystander && std::holds_alternative<galactic::TacticalLayerCommand>(command.payload);
    }) == (mode == BystanderJoin::ai_side), label + "only the joiner that gave an order has a battle command in the record");
    return {peers.lives[0]->tick_hashes(), std::move(battle_hashes), peers.lives[0]->record()};
}

// #8821: an Auto-Resolve result never opens a join: the same three humans (a team of two, a bystander faction) against the AI,
// on a land conflict that resolves at once. No peer ever publishes a join, and nobody is held out of or let into a battle.
void multiplayer_auto_resolve_opens_no_join() {
    auto initial = multiplayer_child_setup(3);
    for (auto& seat : initial.seats) {
        if (seat.seat_id.value == 1 || seat.seat_id.value == 2) { seat.player = 1; seat.human_side_id = 1; }
        else if (seat.seat_id.value == 3) seat.player = 2;
    }
    initial.seats.push_back({eawr::sim::SeatId{4}, 3, eawr::sim::SeatKind::human, 3, true, 2});
    initial.observer->human_observers = {1, 3};
    for (auto& player : initial.observer->players) player.ai = player.player == 2;
    for (auto& player : initial.victory->context.players) { player.human = player.player != 2; player.ai = !player.human; }
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}, {2, {4}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id != 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    Peers peers(initial, {1, 4, 2});
    const auto services = child_services(initial, true, true, 450, true);
    const auto configure = [services](auto& options) { options.services = services; };
    for (net::PeerIndex peer = 0; peer < 3; ++peer) peers.start(peer, configure);
    for (const std::uint64_t tick : {10U, 30U, 80U}) {
        expect(peers.run_to(tick), "three peers advance past the auto-resolved conflict");
        for (net::PeerIndex peer = 0; peer < 3; ++peer) {
            const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
            expect(!frame.battle_join && !eawr::platform::battle_join_open(frame),
                "an auto-resolved conflict opens no join on any peer");
        }
    }
    expect(bool(peers.lives[0]->frame(peers.humans[0]).auto_resolve_outcome), "the land conflict was auto-resolved");
    for (auto& live : peers.lives) live->stop();
}

// Owner 12-08 (#9966): the fighters' battle views load first and the battle runs (unarmed, so it lasts); the bystander ignored the
// prompt, the side-choice timeout passes, and only then it presses Spectate. The prompt and the switch are still there, the session
// accepts the press by its lockstep tick on every peer, the bystander mounts the running battle as an observer with a read-only
// feed, and a fighting join stays refused the whole time. Peers run different worker counts.
void multiplayer_late_spectator(const std::array<std::size_t, 3> workers) {
    const std::string label = "late spectator, workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + "/" + std::to_string(workers[2]) + ": ";
    auto initial = multiplayer_child_setup(3);
    for (auto& seat : initial.seats) {
        if (seat.seat_id.value == 1 || seat.seat_id.value == 2) { seat.player = 1; seat.human_side_id = 1; }
        else if (seat.seat_id.value == 3) seat.player = 2;
    }
    initial.seats.push_back({eawr::sim::SeatId{4}, 3, eawr::sim::SeatKind::human, 3, true, 2});
    initial.observer->human_observers = {1, 3};
    for (auto& player : initial.observer->players) player.ai = player.player == 2;
    for (auto& player : initial.victory->context.players) { player.human = player.player != 2; player.ai = !player.human; }
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}, {2, {4}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id != 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    if (!initial.fleet_control) {
        initial.rules.maximum_fleet_movement_distance = math::Fixed::from_integer(5000).value();
        initial.fleet_control.emplace();
        for (const auto& fleet : initial.fleets) for (const auto& member : fleet.members)
            if (std::none_of(initial.fleet_control->types.begin(), initial.fleet_control->types.end(), [&](const auto& row) { return row.type == member.type; }))
                initial.fleet_control->types.push_back({member.type, false, true, false});
        std::sort(initial.fleet_control->types.begin(), initial.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    }
    initial.fleet_control->pause = galactic::PausePolicy::admit_all();
    Peers peers(initial, std::vector<std::size_t>(workers.begin(), workers.end()));
    const auto services = child_services(initial, false, true, 450, true, false, false, true);
    services->loading_presentation = [](const auto&, const auto&) {
        return eawr::core::Result<std::shared_ptr<const eawr::platform::PreparedCampaignBattle>>::success(
            std::make_shared<const eawr::platform::PreparedCampaignBattle>());
    };
    const auto configure = [services](auto& options) { options.services = services; };
    for (net::PeerIndex peer = 0; peer < 3; ++peer) peers.start(peer, configure);
    expect(peers.run_to(10), label + "three peers reach the conflict boundary");
    const auto pending = peers.lives[0]->frame().pending_conflict;
    if (!pending) { expect(false, label + "the conflict is pending"); return; }
    const auto conflict = pending->conflict.id;
    const auto bystander = peers.humans[2];
    peers.order(0, galactic::BattleChoice{conflict, true});
    expect(peers.run_to(30), label + "the team's Begin settles the vote");
    const auto side_of = [&](const net::PeerIndex peer) {
        std::optional<galactic::BattleJoinSide> side;
        const auto frame = peers.lives[peer]->frame();
        if (frame.latest && frame.latest->seat_control() && frame.latest->seat_control()->battle)
            for (const auto& row : frame.latest->seat_control()->battle->joins) if (row.seat == bystander) side = row.side;
        return side;
    };
    const auto agreed = [&](const galactic::BattleJoinSide side) {
        for (net::PeerIndex peer = 0; peer < 3; ++peer) if (side_of(peer) != side) return false;
        return true;
    };
    // The fighters load first: their reports start the battle; the bystander has pressed nothing.
    for (unsigned step = 0; step < 60; ++step) {
        bool started = true;
        for (net::PeerIndex peer = 0; peer < 3; ++peer) {
            const auto frame = peers.lives[peer]->frame();
            started = started && frame.battle_join && frame.battle_join->ready_resolved && frame.battle && frame.battle->completed_tick() > 0;
        }
        if (started) break;
        send_ready_reports(peers, conflict);
        expect(peers.run_to(peers.lives[0]->frame().session_tick + 1), label + "the fighters' reports are agreed");
    }
    expect(agreed(galactic::BattleJoinSide::stay_out), label + "the bystander made no choice and still stays out on every peer");
    const auto deadline = peers.lives[0]->frame().battle_join ? peers.lives[0]->frame().battle_join->deadline_tick : 0;
    // The side-choice timeout passes with the battle running.
    while (peers.lives[0]->frame().session_tick < deadline + 20) expect(peers.run_to(peers.lives[0]->frame().session_tick + 10), label + "the battle runs past the timeout");
    for (net::PeerIndex peer = 0; peer < 3; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        expect(frame.conflict && frame.battle && frame.battle->completed_tick() > 0 && frame.session_tick >= deadline,
            label + "the battle is still running after the timeout on every peer");
        if (!frame.conflict) continue;
        expect(!eawr::platform::battle_join_order(frame, bystander, conflict, true) && !eawr::platform::battle_join_order(frame, bystander, conflict, false),
            label + "no side can be joined any more");
    }
    const auto late = peers.lives[2]->frame(bystander);
    // #10375: the galaxy of the seat that stayed out offers "Watch battle" while the battle runs; a fighter's never does.
    expect(eawr::viewer::galactic::battle_offers_watch(late, bystander)
        && !eawr::viewer::galactic::battle_offers_watch(peers.lives[0]->frame(peers.humans[0]), peers.humans[0]),
        label + "the running battle offers the bystander, and only it, to watch");
    expect(eawr::platform::battle_join_order(late, bystander, conflict, galactic::BattleJoinSide::spectate)
        && !eawr::viewer::galactic::battle_can_watch(late, bystander) && !peers.lives[2]->battle_feed(conflict, bystander),
        label + "the prompt's Spectate switch is still there and the bystander is not watching yet");
    // A fighting join sent anyway (a stale click) is refused on every peer: the row does not move.
    peers.order(2, galactic::JoinBattleSide{conflict, galactic::BattleJoinSide::first});
    expect(peers.run_to(peers.lives[0]->frame().session_tick + 20) && agreed(galactic::BattleJoinSide::stay_out),
        label + "a fighting join during the battle is refused on every peer");
    for (const auto side : {galactic::BattleJoinSide::spectate, galactic::BattleJoinSide::stay_out, galactic::BattleJoinSide::spectate}) {
        peers.order(2, galactic::JoinBattleSide{conflict, side});
        expect(peers.run_to(peers.lives[0]->frame().session_tick + 20) && agreed(side), label + "the bystander's switch is agreed on every peer during the battle");
    }
    for (net::PeerIndex peer = 0; peer < 3; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        if (!frame.conflict) { expect(false, label + "the battle is published on every peer"); continue; }
        const auto row = std::find_if(frame.conflict->seats.begin(), frame.conflict->seats.end(), [&](const auto& value) { return value.seat == bystander; });
        expect(row != frame.conflict->seats.end() && row->player == 0 && frame.battle && frame.battle->completed_tick() > 0,
            label + "the late spectator is still no battle player and the battle keeps running");
    }
    const auto watching = peers.lives[2]->frame(bystander);
    expect(eawr::viewer::galactic::battle_can_watch(watching, bystander)
        && eawr::viewer::galactic::battle_seat_view(watching, bystander)
            == eawr::viewer::galactic::BattleSeatView({true, watching.battle_join ? watching.battle_join->first_player : 0, false})
        && eawr::viewer::galactic::battle_mount_awaited(watching, bystander),
        label + "the late spectator mounts the running battle in a view-only perspective");
    const auto feed = peers.lives[2]->battle_feed(conflict, bystander);
    expect(bool(feed),
        label + "the late spectator gets a read-only feed of the running battle");
    if (feed) {
        const auto before_tick = feed->completed_tick();
        expect(peers.run_to(peers.lives[0]->frame().session_tick + 10) && feed->completed_tick() > before_tick,
            label + "the spectator feed follows the running battle");
    }
    eawr::viewer::galactic::LiveBattleDialogNames names;
    names.planet = [](auto) { return std::string("FixturePlanet"); };
    names.side = [](auto player) { eawr::viewer::galactic::BattleDialogSide side; side.name = "Faction" + std::to_string(player); return side; };
    const auto dialog = eawr::viewer::galactic::live_battle_dialog_view(peers.lives[2]->frame(bystander), bystander, 3, {}, names);
    expect(dialog.join && dialog.join_allowed && !dialog.join_sides_allowed && dialog.join_spectating,
        label + "the bystander's choice stays open in the session, the two sides are closed");
    expect(eawr::viewer::galactic::battle_join_prompt_dismissed(dialog, 0),
        label + "a seat that watches by agreed choice gets no join prompt (#10375)");
    // #10364: that prompt stays up for the whole battle, and the seat's own galaxy orders stay open under it (the session admits
    // them: see the stay-out order above). The viewer must not let the visible prompt hold them; a fighter has no such orders.
    {
        const auto frame = peers.lives[2]->frame(bystander);
        const bool open = eawr::viewer::galactic::stayout_orders_open(frame, bystander, 3);
        expect(dialog.join && open && !eawr::viewer::galactic::battle_prompt_holds_orders(dialog.join, open),
            label + "the Spectate prompt does not hold the spectator's galaxy orders (#10364)");
        expect(!eawr::viewer::galactic::stayout_orders_open(peers.lives[0]->frame(peers.humans[0]), peers.humans[0], 1)
            && eawr::viewer::galactic::battle_prompt_holds_orders(true, false) && !eawr::viewer::galactic::battle_prompt_holds_orders(false, false),
            label + "a fighter's seat has no stay-out orders, and a prompt still holds orders where none are open");
        expect(!eawr::viewer::galactic::fleet_orders_held(frame, bystander, 3)
            && eawr::viewer::galactic::fleet_orders_held(peers.lives[0]->frame(peers.humans[0]), peers.humans[0], 1),
            label + "the running battle holds a fighter's fleet orders (pathfinder) and not the stay-out seat's (#10375)");
    }
    // #10375: the press on "Stay out" always sends stay_out (the viewer no longer toggles to spectate). Wrong-press
    // sequences: stay_out pressed twice, then after a spectate: the seat never loads the battle and keeps its galaxy orders.
    for (const auto side : {galactic::BattleJoinSide::stay_out, galactic::BattleJoinSide::stay_out}) {
        peers.order(2, galactic::JoinBattleSide{conflict, side});
        expect(peers.run_to(peers.lives[0]->frame().session_tick + 20) && agreed(side), label + "Stay out is agreed on every peer");
        for (net::PeerIndex peer = 0; peer < 3; ++peer) {
            const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
            expect(!eawr::viewer::galactic::battle_can_watch(peers.lives[2]->frame(bystander), bystander)
                && !eawr::viewer::galactic::battle_seat_view(peers.lives[2]->frame(bystander), bystander).enter
                && !eawr::viewer::galactic::battle_mount_awaited(peers.lives[2]->frame(bystander), bystander) && frame.battle,
                label + "after Stay out the seat does not load the battle view");
        }
        expect(eawr::viewer::galactic::stayout_orders_open(peers.lives[2]->frame(bystander), bystander, 3),
            label + "after Stay out the seat keeps its galaxy orders");
    }
    for (auto& live : peers.lives) live->stop();
    for (net::PeerIndex peer = 1; peer < 3; ++peer)
        expect(peers.lives[peer]->record().commands.size() == peers.lives[0]->record().commands.size(), label + "every peer recorded the same commands");
}

// D11: the viewer's battle entry of a seat (battle_seat_view): a seat with a battle player commands its side; a seat with none
// (its join is still open), an unknown seat and a missing battle get no battle view at all.
void battle_seat_view_contracts() {
    using eawr::viewer::galactic::BattleSeatView;
    using eawr::viewer::galactic::battle_seat_view;
    using eawr::viewer::galactic::battle_objective_defender;
    const std::vector<eawr::sim::tactical::Player> objective_players{{11, 42, 0, 0}, {12, 42, 0, 0},
                                                                    {21, 73, 0, 0}, {22, 73, 0, 0}};
    expect(battle_objective_defender(objective_players, 11, 11), "solo defender gets DEFEND");
    expect(!battle_objective_defender(objective_players, 21, 11), "solo attacker gets ATTACK");
    expect(battle_objective_defender(objective_players, 12, 11), "defending co-op partner gets DEFEND");
    expect(!battle_objective_defender(objective_players, 22, 11), "attacking co-op partner gets ATTACK");
    expect(!battle_objective_defender(objective_players, 0, 11), "observer without a perspective is not a defender");
    // #10375: a watcher's view opens on the followed side's ship nearest an enemy, not on the map's default spot.
    {
        using eawr::viewer::galactic::battle_watch_focus;
        const auto ship = [](eawr::sim::EntityId id, eawr::sim::tactical::PlayerId owner, std::int64_t x, std::int64_t y) {
            eawr::sim::tactical::TacticalInstance unit;
            unit.entity_id = id; unit.owner = owner; unit.durability.emplace();
            unit.fixed_transform.rows[0][3] = eawr::sim::math::Fixed::from_integer(x).value();
            unit.fixed_transform.rows[1][3] = eawr::sim::math::Fixed::from_integer(y).value();
            return unit;
        };
        const std::vector<eawr::sim::tactical::SnapshotPlayer> sides{{11, 42}, {21, 73}, {90, 99, true}};
        std::vector<eawr::sim::tactical::TacticalInstance> units{ship(1, 11, -4000, 0), ship(2, 11, -500, 100), ship(3, 21, 500, 100),
            ship(4, 90, -4000, 10)};
        const auto at = [&](eawr::sim::tactical::PlayerId side) { return battle_watch_focus(units, sides, side); };
        expect(at(11) == std::array<float, 2>{-500.0F, 100.0F}, "the followed side's front ship, a neutral object beside another aside");
        expect(at(21) == std::array<float, 2>{500.0F, 100.0F}, "the other side's front ship");
        units.erase(units.begin() + 2);
        expect(at(11) == std::array<float, 2>{-4000.0F, 0.0F}, "no enemy left: the side's first ship");
        expect(at(21) == std::array<float, 2>{-4000.0F, 0.0F}, "a side with no ship: any ship");
        expect(!battle_watch_focus({}, sides, 11), "no ship, no focus");
    }
    auto record = std::make_shared<eawr::campaign::ConflictRecord>();
    record->seats = {{eawr::sim::SeatId{1}, 1}, {eawr::sim::SeatId{2}, 0}, {eawr::sim::SeatId{3}, 2}};
    eawr::platform::LiveGameFrame frame;
    expect(battle_seat_view(frame, eawr::sim::SeatId{1}) == BattleSeatView{}, "no battle, no battle view");
    frame.conflict = record;
    record->defender = 11;
    record->seats.push_back({eawr::sim::SeatId{4}, 12});
    expect(eawr::viewer::galactic::handoff_objective_defender(frame, eawr::sim::SeatId{4}, false, objective_players),
        "handoff gives a joined defender's teammate DEFEND from the resolved battle seat");
    expect(battle_seat_view(frame, eawr::sim::SeatId{1}) == BattleSeatView({true, 1, true}), "a seat with a battle player commands its side");
    expect(battle_seat_view(frame, eawr::sim::SeatId{3}) == BattleSeatView({true, 2, true}), "a seat that joined the other side commands it");
    expect(battle_seat_view(frame, eawr::sim::SeatId{2}) == BattleSeatView{}, "a seat with no battle player (an open join) has no battle view");
    expect(battle_seat_view(frame, eawr::sim::SeatId{9}) == BattleSeatView{}, "an unknown seat has no battle view");
    // #8821: an open join for this conflict keeps every seat out, fighters included; a decided join, another conflict's join
    // and no join at all (a battle with no uninvolved human) leave the entry as above.
    auto join = std::make_shared<eawr::platform::LiveBattleJoin>();
    join->conflict = record->id; join->pending = {eawr::sim::SeatId{2}};
    frame.battle_join = join;
    expect(eawr::platform::battle_join_open(frame), "an unresolved join of the active conflict is open");
    expect(battle_seat_view(frame, eawr::sim::SeatId{1}) == BattleSeatView{} && battle_seat_view(frame, eawr::sim::SeatId{3}) == BattleSeatView{}
        && battle_seat_view(frame, eawr::sim::SeatId{2}) == BattleSeatView{}, "no seat enters while the join is open");
    // A load of a save taken with this join open waits for every seat; once the join resolves to stay-out (the seat keeps
    // no battle player) the stay-out seat is no longer awaited, the fighters are.
    using eawr::viewer::galactic::battle_mount_awaited;
    expect(battle_mount_awaited(frame, eawr::sim::SeatId{1}) && battle_mount_awaited(frame, eawr::sim::SeatId{2})
        && battle_mount_awaited(frame, eawr::sim::SeatId{3}), "an open join is awaited by every seat");
    join->resolved = true; join->pending.clear();
    expect(!eawr::platform::battle_join_open(frame) && battle_seat_view(frame, eawr::sim::SeatId{1}) == BattleSeatView({true, 1, true})
        && battle_seat_view(frame, eawr::sim::SeatId{3}) == BattleSeatView({true, 2, true}), "every seat with a battle player enters once the join is decided");
    expect(battle_mount_awaited(frame, eawr::sim::SeatId{1}) && battle_mount_awaited(frame, eawr::sim::SeatId{3})
        && !battle_mount_awaited(frame, eawr::sim::SeatId{2}) && !battle_mount_awaited(frame, eawr::sim::SeatId{9}),
        "a decided join awaits only the seats with a battle player: the stay-out seat is released");
    expect(!battle_mount_awaited(eawr::platform::LiveGameFrame{}, eawr::sim::SeatId{1}), "no battle, nothing to await");
    auto other = std::make_shared<eawr::platform::LiveBattleJoin>();
    other->conflict = record->id + 1; other->pending = {eawr::sim::SeatId{2}};
    frame.battle_join = other;
    expect(!eawr::platform::battle_join_open(frame) && battle_seat_view(frame, eawr::sim::SeatId{1}) == BattleSeatView({true, 1, true}),
        "another conflict's join does not hold this battle");
    frame.battle_join.reset();
    expect(!eawr::platform::battle_join_open(frame) && battle_seat_view(frame, eawr::sim::SeatId{1}) == BattleSeatView({true, 1, true}),
        "a battle with no join (no uninvolved human) is entered at once");
}

// D11: while a seat's join is open, a forged battle order of the player side's unit from that seat is refused on every peer:
// nothing enters any record and the digests stay equal; the default then binds the seat to the player team at the deadline
// (vote timeout on: the room's timeout; off, a LAN game: the 30 s default). Side A is one human or a co-op pair; it fights an AI.
void multiplayer_battle_join_orders_refused(const bool coop_side, const std::vector<std::size_t>& workers) {
    std::string label = std::string(coop_side ? "co-op side" : "single human side") + ", workers";
    for (const auto count : workers) label += "/" + std::to_string(count);
    label += ": ";
    auto initial = multiplayer_child_setup(3);
    if (!coop_side) std::erase_if(initial.seats, [](const auto& seat) { return seat.seat_id.value == 2; });
    for (auto& seat : initial.seats) {
        if (seat.seat_id.value == 1 || seat.seat_id.value == 2) { seat.player = 1; seat.human_side_id = 1; }
        else if (seat.seat_id.value == 3) seat.player = 2;
    }
    // The third human faction: its own side, in neither fighting faction (player 2 is the AI the team fights).
    initial.seats.push_back({eawr::sim::SeatId{4}, 3, eawr::sim::SeatKind::human, 3, true, 2});
    initial.observer->human_observers = {1, 3};
    for (auto& player : initial.observer->players) player.ai = player.player == 2;
    for (auto& player : initial.victory->context.players) { player.human = player.player != 2; player.ai = !player.human; }
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}, {2, {4}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id != 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    Peers peers(initial, workers);
    const net::PeerIndex bystander = static_cast<net::PeerIndex>(peers.humans.size() - 1);
    expect(peers.humans[bystander] == eawr::sim::SeatId{4}, label + "the last peer is the bystander side's seat");
    const auto services = child_services(initial, false, true, 450, true);
    const auto configure = [services](auto& options) { options.services = services; };
    for (net::PeerIndex peer = 0; peer < peers.humans.size(); ++peer) peers.start(peer, configure);
    expect(peers.run_to(10), label + "the peers reach the conflict boundary");
    const auto pending = peers.lives[0]->frame().pending_conflict;
    if (!pending) { expect(false, label + "the player side's conflict with the AI is pending"); return; }
    const auto conflict = pending->conflict.id;
    // #9635: the room has the readiness gate: the roles are decided at once and the gate stays open (reports held back).
    hold_ready_reports(peers, conflict);
    peers.order(0, galactic::BattleChoice{conflict, true});
    expect(peers.run_to(30), label + "the player side's Begin settles the vote");
    const auto frame = peers.lives[bystander]->frame(peers.humans[bystander]);
    if (!frame.conflict || !frame.latest || !frame.battle_join) { expect(false, label + "the tactical child and its gate exist on the bystander peer"); return; }
    const auto countdown = frame.battle_join->deadline_tick - frame.battle_join->started_tick;
    expect(frame.battle_join->resolved && !frame.battle_join->ready_resolved && countdown == 450U,
        label + "the roles are decided and the gate is open");
    // The bystander seat is not bound to a battle player while its join is open.
    std::size_t bystander_bound{};
    for (const auto& binding : frame.conflict->seats) bystander_bound += binding.seat == peers.humans[bystander] && binding.player != 0 ? 1 : 0;
    expect(bystander_bound == 0, label + "the bystander seat has no battle player");
    // Valid bytes of an order of side A's unit, sent from the bystander seat.
    const auto own = std::find_if(frame.conflict->forces.begin(), frame.conflict->forces.end(), [](const auto& row) { return row.owner == 1; });
    const auto target = std::find_if(frame.conflict->forces.begin(), frame.conflict->forces.end(), [](const auto& row) { return row.owner == 2; });
    if (own == frame.conflict->forces.end() || target == frame.conflict->forces.end()) { expect(false, label + "both forces exist"); return; }
    eawr::sim::tactical::PlayerCommand forged{{0, 1, 1}, {own->id}, eawr::sim::tactical::AttackPayload{target->id}};
    if (frame.conflict->tactical.controllers) { forged.origin = eawr::sim::tactical::CommandOrigin::seat; forged.issuing_seat = peers.humans[0]; }
    const auto body = require(eawr::sim::tactical::encode_command_body(forged, frame.conflict->tactical));
    peers.order(bystander, galactic::TacticalLayerCommand{conflict, eawr::sim::tactical::command_body_opcode(forged), body});
    // #8864: a fighting seat's own order inside the same window is refused for the real reason, at the feed with a notice and,
    // when it is sent anyway, in the agreed step on every peer (not as a forged route).
    const auto feed = peers.lives[0]->battle_feed(conflict, peers.humans[0]);
    expect(feed != nullptr, label + "a fighting seat has a battle feed while the join is open");
    if (feed) {
        const auto attempt = feed->try_submit({1, {own->id}, eawr::sim::tactical::AttackPayload{target->id}, {}});
        const auto notice = feed->submission_notice();
        // With the readiness gate the order is queued like any other and the agreed step refuses it with the reason (checked
        // below, on every peer).
        (void)notice;
        expect(bool(attempt), label + "the feed queues a fighting seat's order while the gate is open; the agreed step refuses it");
    }
    peers.order(0, galactic::TacticalLayerCommand{conflict, eawr::sim::tactical::command_body_opcode(forged), body});
    expect(peers.run_to(peers.lives[0]->frame().session_tick + 20), label + "the peers advance with the gate open");
    send_ready_reports(peers, conflict); // the fighters' views are loaded: the battle starts
    expect(peers.run_to(peers.lives[0]->frame().session_tick + 20), label + "the reports are agreed");
    for (net::PeerIndex peer = 0; peer < peers.humans.size(); ++peer) {
        const auto after = peers.lives[peer]->frame(peers.humans[peer]);
        expect(after.battle_join && after.battle_join->resolved, label + "the roles are decided on peer " + std::to_string(peer));
        if (!after.conflict) continue;
        const auto joined = std::find_if(after.conflict->seats.begin(), after.conflict->seats.end(),
            [&](const auto& row) { return row.seat == peers.humans[bystander]; });
        expect(joined != after.conflict->seats.end() && joined->player == 0,
            label + "the bystander stays out of the battle (the default) on peer " + std::to_string(peer));
    }
    std::uint64_t tick = peers.lives[0]->frame().session_tick;
    for (const auto limit = tick + 300; peers.lives[0]->frame().conflict && tick < limit;)
        expect(peers.run_to(++tick), label + "the peers advance through agreed ticks");
    expect(!peers.lives[0]->frame().conflict, label + "the battle reaches its end on every peer (the join never holds it)");
    for (auto& live : peers.lives) live->stop();
    for (net::PeerIndex peer = 0; peer < peers.humans.size(); ++peer) {
        expect(!peers.lives[peer]->failure(), label + "a bystander order never fails a peer");
        const auto commands = peers.lives[peer]->record().commands;
        expect(std::none_of(commands.begin(), commands.end(), [&](const auto& command) {
            return command.key.seat == peers.humans[bystander] && std::holds_alternative<galactic::TacticalLayerCommand>(command.payload);
        }), label + "no battle order of the bystander seat enters the record of peer " + std::to_string(peer));
        expect(peers.lives[peer]->tick_hashes() == peers.lives[0]->tick_hashes(), label + "equal digests on peer " + std::to_string(peer));
    }
    expect(!peers.lives[bystander]->rejected_orders().empty(), label + "the bystander's order is refused with a diagnostic");
    for (net::PeerIndex peer = 0; peer < peers.humans.size(); ++peer) {
        const auto refused = peers.lives[peer]->rejected_orders();
        const bool named = std::any_of(refused.begin(), refused.end(), [](const auto& row) {
            return row.message.find("the battle has not started, a player's battle view is still loading") != std::string::npos;
        });
        const bool forged_text = std::any_of(refused.begin(), refused.end(), [](const auto& row) {
            return row.message.find("forged or engine-only") != std::string::npos;
        });
        expect(named, label + "peer " + std::to_string(peer) + " names the open join or the unloaded battle view (#8864)");
        expect(!forged_text, label + "peer " + std::to_string(peer) + " reports no forged route (#8864)");
        if (!named || forged_text)
            for (const auto& row : refused) std::cerr << label << "peer " << peer << " refused " << row.code << ": " << row.message << '\n';
    }
}

// #8820: a versus campaign takes more humans than it has human factions. Three factions, three humans: the first two human sides (one
// faction each) fight each other, the third human is a co-op mate of the first side, and the third faction is AI. Both sides vote (the
// co-op mate answers for its side), the battle binds the mate to its side's player, and the three peers (worker counts differ per peer, in
// this one run) keep equal digests through the vote and the battle.
void multiplayer_versus_with_coop_pair(const std::array<std::size_t, 3> workers) {
    const std::string label = "2 sides + co-op mate + AI, workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + "/"
        + std::to_string(workers[2]) + ": ";
    auto initial = multiplayer_child_setup(3);
    // The co-op mate: a human seat on side 1's faction. Seats 1 and 2 stay the two human sides, seat 3 the AI faction's issuer.
    initial.seats.push_back({eawr::sim::SeatId{4}, 1, eawr::sim::SeatKind::human, 3, true, 1});
    std::sort(initial.seats.begin(), initial.seats.end(), [](const auto& a, const auto& b) { return a.seat_id < b.seat_id; });
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}, {2, {2}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id <= 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    Peers peers(initial, std::vector<std::size_t>(workers.begin(), workers.end()));
    expect(peers.humans == std::vector<eawr::sim::SeatId>({eawr::sim::SeatId{1}, eawr::sim::SeatId{2}, eawr::sim::SeatId{4}}),
        label + "the room seats three humans on two human sides");
    const auto services = child_services(initial, false, true, 450, true);
    const auto configure = [services](auto& options) { options.services = services; };
    for (net::PeerIndex peer = 0; peer < 3; ++peer) peers.start(peer, configure);
    expect(peers.run_to(10), label + "the three peers reach the conflict boundary");
    const auto pending = peers.lives[0]->frame().pending_conflict;
    expect(pending && peers.lives[1]->frame().pending_conflict && peers.lives[2]->frame().pending_conflict,
        label + "the two human sides' conflict is pending on all three peers");
    if (!pending) return;
    const auto conflict = pending->conflict.id;
    // The co-op mate answers for side 1 (a mate's choice counts as its side's); side 2 answers for itself.
    peers.order(2, galactic::BattleChoice{conflict, true});
    peers.order(1, galactic::BattleChoice{conflict, true});
    expect(peers.run_to(30), label + "the two sides' Begin settles the vote");
    for (net::PeerIndex peer = 0; peer < 3; ++peer) {
        const auto frame = peers.lives[peer]->frame(peers.humans[peer]);
        expect(frame.battle && frame.conflict && !frame.pending_conflict, label + "the tactical child exists on peer " + std::to_string(peer));
        if (!frame.conflict) continue;
        std::size_t side_one{}, side_two{}, unbound{};
        for (const auto& binding : frame.conflict->seats) {
            side_one += binding.player == 1 ? 1 : 0;
            side_two += binding.player == 2 ? 1 : 0;
            unbound += binding.player == 0 && (binding.seat.value == 1 || binding.seat.value == 2 || binding.seat.value == 4) ? 1 : 0;
        }
        expect(side_one == 2 && side_two == 1 && unbound == 0,
            label + "the co-op pair is bound to side 1's player, the other human to side 2's, and no human is a bystander");
    }
    // Two human sides fight each other and nobody commands, so the battle has no end of its own: run it for a while on every peer.
    const std::uint64_t tick = peers.lives[0]->frame().session_tick;
    expect(peers.run_to(tick + 120), label + "the battle advances through agreed ticks");
    expect(peers.lives[0]->frame().conflict && peers.lives[1]->frame().conflict && peers.lives[2]->frame().conflict,
        label + "the battle is still running on all three peers");
    expect(peers.galaxy_frame(0) == peers.galaxy_frame(1) && peers.galaxy_frame(1) == peers.galaxy_frame(2),
        label + "the frozen campaign clock is equal on all three peers");
    for (auto& live : peers.lives) live->stop();
    expect(!peers.lives[0]->failure() && !peers.lives[1]->failure() && !peers.lives[2]->failure(), label + "no peer fails");
    expect(peers.lives[0]->tick_hashes() == peers.lives[1]->tick_hashes() && peers.lives[1]->tick_hashes() == peers.lives[2]->tick_hashes(),
        label + "equal digests every tick on peers with different worker counts");
}

// #8071: N human versus sides, one faction each, and one AI faction, on the made-up synthetic campaign: every human issues a
// galaxy order in the same tick. All peers (worker counts differ per peer) keep equal digests, produce identical replay bytes,
// and the recorded stream re-simulated without any network reproduces the digests. Galaxy only, no battle.
void multiplayer_n_sides_galaxy(const std::vector<std::size_t>& workers) {
    const auto sides = static_cast<std::uint32_t>(workers.size());
    std::string label = std::to_string(sides) + " sides, workers";
    for (const auto count : workers) label += "/" + std::to_string(count);
    label += ": ";
    Peers peers(multiplayer_child_setup(sides + 1, sides), workers);
    expect(peers.humans.size() == sides, label + "the setup seats one human per side");
    for (net::PeerIndex peer = 0; peer < sides; ++peer) peers.start(peer);
    expect(peers.run_to(20), label + "every peer reaches tick 20 on the agreed frontier");
    // Each human moves its own first fleet to another planet it owns (planets are dealt round robin over the factions), so
    // the orders change state without starting a conflict.
    for (net::PeerIndex peer = 0; peer < sides; ++peer)
        peers.order(peer, galactic::DebugSetFleetOrbit{peers.setup.fleets[std::size_t{peer} * 2].id,
            peers.setup.planets[std::size_t{peer} + sides + 1].id});
    expect(peers.run_to(60), label + "the same-tick orders of every human side advance the agreed frontier");
    for (auto& live : peers.lives) live->stop();
    for (net::PeerIndex peer = 0; peer < sides; ++peer) {
        expect(!peers.lives[peer]->failure(), label + "no peer fails");
        expect(peers.lives[peer]->rejected_orders().empty(), label + "no order is refused");
    }
    const auto first = peers.lives[0]->tick_hashes();
    expect(first.size() == 60, label + "each peer completed exactly the demanded ticks");
    const auto first_replay = require(galactic::write_replay(peers.lives[0]->record()));
    for (net::PeerIndex peer = 1; peer < sides; ++peer) {
        expect(peers.lives[peer]->tick_hashes() == first, label + "equal per-tick digests on peer " + std::to_string(peer));
        expect(require(galactic::write_replay(peers.lives[peer]->record())) == first_replay,
            label + "identical replay bytes on peer " + std::to_string(peer));
    }
    const auto commands = peers.lives[0]->record().commands;
    std::set<eawr::sim::SeatId> issuers;
    for (const auto& command : commands)
        if (std::holds_alternative<galactic::DebugSetFleetOrbit>(command.payload)) issuers.insert(command.key.seat);
    expect(issuers.size() == sides, label + "every human side's order was executed");
    expect(reference(peers.setup, commands, first.size()) == first, label + "the unnetworked replay of the record agrees");
}

// #8802: while a save barrier is open the lockstep session takes no input. A battle vote or a fleet order a player gives in that
// window must be held and sent when the barrier clears, not refused: the vote used to be lost, and the vote timeout then picked
// Begin. Six human peers (the owner's case: a 6-peer barrier lasts seconds). The host's release is held back, so the other five
// peers stay inside the barrier deterministically; the fighting guest votes and the four bystanders each hand a planet to
// player 1. After the release every peer agrees on every tick, the vote counted (the battle begins long before the vote timeout)
// and every order executed.
void multiplayer_orders_during_save_barrier(const std::vector<std::size_t>& workers) {
    std::string label = "6 peers, workers";
    for (const auto count : workers) label += "/" + std::to_string(count);
    label += ": ";
    const auto sides = static_cast<std::uint32_t>(workers.size());
    const auto initial = multiplayer_child_setup(sides + 1, sides);
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-barrier-orders-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    Peers peers(initial, workers);
    std::filesystem::create_directories(directory);
    const auto services = child_services(initial, false, true, 450);
    { const std::lock_guard lock(peers.pipes.mutex); peers.pipes.hold_release_from = 0; }
    for (net::PeerIndex peer = 0; peer < sides; ++peer)
        peers.start(peer, [&](auto& options) {
            options.services = services; options.saves.directory = (directory / std::to_string(peer)).string();
        });
    for (auto& live : peers.lives) live->advance_to(60);
    expect(until([&] { const std::lock_guard lock(peers.pipes.mutex); return peers.pipes.held_release.size() == sides - 1; }),
        label + "the prebattle autosave barrier is open on all five other peers, held by the host's withheld release");
    const auto pending = peers.lives[1]->frame().pending_conflict;
    expect(static_cast<bool>(pending), label + "the fighting guest has the open prompt while its barrier is open");
    if (!pending) return;
    std::vector<galactic::PlanetId> targets;
    for (const auto& planet : peers.setup.planets) if (planet.owner != 1 && targets.size() < 4) targets.push_back(planet.id);
    expect(targets.size() == 4, label + "the fixture has four planets to hand over");
    if (targets.size() != 4) return;
    const auto owner_of = [&](const net::PeerIndex peer, const galactic::PlanetId id) {
        const auto planets = peers.lives[peer]->frame().latest->planets();
        const auto found = std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == id; });
        return found == planets.end() ? galactic::PlayerId{} : found->owner;
    };
    std::vector<galactic::PlayerId> owners_before;
    for (const auto id : targets) owners_before.push_back(owner_of(1, id));
    // Inside the barrier: the fighting guest votes Begin, every bystander hands a planet to player 1; the host votes too (its
    // own barrier is done).
    peers.order(1, galactic::BattleChoice{pending->conflict.id, true});
    for (net::PeerIndex peer = 2; peer < sides; ++peer) peers.order(peer, galactic::DebugSetPlanetOwner{targets[peer - 2], 1});
    peers.order(0, galactic::BattleChoice{pending->conflict.id, true});
    // The driver takes orders in the order they were given and refuses a timed one at once, barrier or not. Its refusal therefore
    // shows that the driver has seen every order above (no wall-clock wait), and it stays the only refusal of the run.
    for (net::PeerIndex peer = 1; peer < sides; ++peer)
        peers.lives[peer]->submit(LiveGameOrder{peers.humans[peer], galactic::PauseGalaxy{}, std::uint64_t{50}});
    for (net::PeerIndex peer = 1; peer < sides; ++peer) {
        const std::string at = " on peer " + std::to_string(peer);
        expect(until([&] { return !peers.lives[peer]->rejected_orders().empty(); }), label + "the driver has read the orders given inside the barrier" + at);
        const auto refused = peers.lives[peer]->rejected_orders();
        expect(refused.size() == 1 && refused.front().message.find("untimed orders only") != std::string::npos,
            label + "no order given inside the barrier is refused" + at);
        const auto frame = peers.lives[peer]->frame();
        expect(!frame.battle && frame.pending_conflict, label + "the held vote has not been counted before the release" + at);
        for (std::size_t n = 0; n < targets.size(); ++n)
            expect(owner_of(peer, targets[n]) == owners_before[n], label + "no held planet order executed before the release" + at);
    }
    {
        const std::lock_guard lock(peers.pipes.mutex);
        for (auto& held : peers.pipes.held_release) peers.pipes.inbox_[held.first].push_back(std::move(held.second));
        peers.pipes.held_release.clear(); peers.pipes.hold_release_from.reset();
    }
    expect(peers.run_to(60), label + "all six peers continue once the barrier clears");
    for (net::PeerIndex peer = 0; peer < sides; ++peer) {
        expect(static_cast<bool>(peers.lives[peer]->frame().battle),
            label + "the held vote was counted: the battle began on peer " + std::to_string(peer) + " before the vote timeout");
        for (const auto id : targets) expect(owner_of(peer, id) == 1, label + "every held planet order executed on peer " + std::to_string(peer));
    }
    for (auto& live : peers.lives) live->stop();
    for (net::PeerIndex peer = 0; peer < sides; ++peer) {
        expect(!peers.lives[peer]->failure() && peers.lives[peer]->rejected_orders().size() == (peer == 0 ? 0U : 1U),
            label + "nothing but the timed order was refused and no peer failed");
        expect(peers.lives[peer]->tick_hashes() == peers.lives[0]->tick_hashes(), label + "equal per-tick digests on peer " + std::to_string(peer));
    }
}

// A driver that forwards to the real LAN driver but never reports a committed save: what the session sees when the agreed save
// was refused or failed (no barrier commit). The window must then NOT restart.
class NoCommitSignalDriver final : public eawr::platform::LiveGameStepDriver {
public:
    explicit NoCommitSignalDriver(std::shared_ptr<eawr::platform::LiveGameStepDriver> inner) : inner_(std::move(inner)) {}
    [[nodiscard]] bool may_save(eawr::sim::SeatId seat) const noexcept override { return inner_->may_save(seat); }
    [[nodiscard]] std::optional<eawr::platform::AgreedGameSave> take_agreed_save() override { return inner_->take_agreed_save(); }
    void save_log_line(std::string_view line) override { inner_->save_log_line(line); }
    [[nodiscard]] bool saves_closed() const noexcept override { return inner_->saves_closed(); }
    [[nodiscard]] bool save_barrier_open() const noexcept override { return inner_->save_barrier_open(); }
    [[nodiscard]] bool local_save_open() const noexcept override { return inner_->local_save_open(); }
    [[nodiscard]] bool leave_settled() const noexcept override { return inner_->leave_settled(); }
    void announce_failure(const eawr::core::Diagnostic& error) noexcept override { inner_->announce_failure(error); }
    void session_ended() noexcept override { inner_->session_ended(); }
    [[nodiscard]] std::span<const eawr::sim::SeatId> pause_refusals() const noexcept override { return inner_->pause_refusals(); }
    eawr::core::Result<std::optional<eawr::campaign::GameTick>> step(eawr::platform::LiveGameStepContext& context,
        std::span<const LiveGameOrder> orders, std::uint64_t now_ms) override { return inner_->step(context, orders, now_ms); }
private:
    std::shared_ptr<eawr::platform::LiveGameStepDriver> inner_;
};

// #8828 D: two battle prompts in one multiplayer session. The first saves (nothing was saved yet); the second opens a few ticks
// later, inside the 20-minute window, so no peer requests another autosave and every peer prints EAWR-SAVE-0203 once. The
// decision is agreed state only: worker counts differ per peer, the digests stay equal, and nothing stalls.
void multiplayer_prebattle_autosave_window(const std::vector<std::size_t>& workers, const bool commit_signalled = true) {
    std::string label = std::string(commit_signalled ? "" : "no commit signal, ") + std::to_string(workers.size()) + " peers, workers";
    for (const auto count : workers) label += "/" + std::to_string(count);
    label += ": ";
    const auto sides = static_cast<std::uint32_t>(workers.size());
    const auto initial = multiplayer_child_setup(sides + 1, sides);
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-prebattle-window-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    Peers peers(initial, workers);
    std::filesystem::create_directories(directory);
    const auto services = child_services(initial, false, true, 450, false, false, false, false, false, false, true);
    for (net::PeerIndex peer = 0; peer < sides; ++peer)
        peers.start(peer, [&](auto& options) {
            options.services = services; options.saves.directory = (directory / std::to_string(peer)).string();
            if (!commit_signalled) options.step_driver = std::make_shared<NoCommitSignalDriver>(options.step_driver);
        });
    expect(peers.run_to(60), label + "the first prompt is open on every peer while the host's autosave runs");
    const auto first = peers.lives[0]->frame().pending_conflict;
    expect(static_cast<bool>(first), label + "the first prompt is published");
    if (!first) return;
    for (net::PeerIndex peer = 1; peer < sides; ++peer)
        expect(peers.lives[peer]->frame().pending_conflict && peers.lives[peer]->frame().pending_conflict->conflict.id == first->conflict.id,
            label + "every peer shows the same first prompt (peer " + std::to_string(peer) + ")");
    const auto saved = peers.lives[0]->save_outcomes();
    expect(saved.size() == 1 && peers.lives[0]->wait_save(saved.front().token, 30s), label + "the first prompt saved once");
    // Both fighting sides settle the first prompt by Auto-Resolve (no battle), which opens the second prompt.
    peers.order(0, galactic::BattleChoice{first->conflict.id, false});
    peers.order(1, galactic::BattleChoice{first->conflict.id, false});
    expect(peers.run_to(140), label + "every peer settles the first prompt and continues");
    for (net::PeerIndex peer = 0; peer < sides; ++peer) {
        const auto second = peers.lives[peer]->frame().pending_conflict;
        expect(second && second->conflict.id != first->conflict.id, label + "the second prompt is open on peer " + std::to_string(peer));
    }
    expect(peers.run_to(200), label + "the open second prompt does not stall any peer");
    if (!commit_signalled) {
        // The first save never reported a commit (as a refused or failed agreed save would): the second prompt, inside the
        // window, saves again on the host, and every peer commits that second barrier.
        const auto both = peers.lives[0]->save_outcomes();
        expect(both.size() == 2 && peers.lives[0]->wait_save(both.back().token, 30s), label + "the second prompt saved: no commit, no window");
    }
    for (auto& live : peers.lives) live->stop();
    for (net::PeerIndex peer = 0; peer < sides; ++peer) {
        const auto name = " on peer " + std::to_string(peer);
        expect(!peers.lives[peer]->failure() && peers.lives[peer]->rejected_orders().empty(), label + "no failure and no refusal" + name);
        expect(peers.logged_count(peer, eawr::platform::save_log::agreed) == (commit_signalled ? 1U : 2U),
            label + "the expected number of agreed saves was printed" + name);
        expect(peers.logged_count(peer, eawr::platform::save_log::prebattle_skipped) == (commit_signalled ? 1U : 0U),
            label + "the skipped prompt was printed exactly when the first save committed" + name);
        expect(peers.logged_count(peer, eawr::platform::save_log::refused) == 0, label + "no barrier was refused" + name);
        expect(peers.lives[peer]->tick_hashes() == peers.lives[0]->tick_hashes(), label + "equal per-tick digests" + name);
    }
    expect(peers.lives[0]->save_outcomes().size() == (commit_signalled ? 1U : 2U),
        label + (commit_signalled ? "the host requested no second autosave" : "the host requested a second autosave"));
    for (net::PeerIndex peer = 1; peer < sides; ++peer)
        expect(peers.lives[peer]->save_outcomes().empty(), label + "a guest requests no autosave of its own");
    if (!commit_signalled) return;
    std::string first_line, other_line;
    {
        const std::lock_guard lock(peers.logged_mutex);
        for (const auto& line : peers.logged[0]) if (line.rfind(eawr::platform::save_log::prebattle_skipped, 0) == 0) first_line = line;
        for (const auto& line : peers.logged[sides - 1]) if (line.rfind(eawr::platform::save_log::prebattle_skipped, 0) == 0) other_line = line;
    }
    expect(!first_line.empty() && first_line == other_line, label + "every peer printed the same skip line (the same agreed ticks)");
}

// #8814: the same hold for the click of a human outside the battle (#8337), under a seat policy. The host saves while the
// readiness window is open; the bystander joins the team's side while its own barrier is still open. The click is held, then
// agreed on every peer, and the seat fights for the team.
void multiplayer_join_click_during_save_barrier(const std::array<std::size_t, 3> workers) {
    const std::string label = "join click in a save barrier, workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + "/"
        + std::to_string(workers[2]) + ": ";
    auto initial = multiplayer_child_setup(3);
    for (auto& seat : initial.seats) {
        if (seat.seat_id.value == 1 || seat.seat_id.value == 2) { seat.player = 1; seat.human_side_id = 1; }
        else if (seat.seat_id.value == 3) seat.player = 2;
    }
    initial.seats.push_back({eawr::sim::SeatId{4}, 3, eawr::sim::SeatKind::human, 3, true, 2});
    initial.observer->human_observers = {1, 3};
    for (auto& player : initial.observer->players) player.ai = player.player == 2;
    for (auto& player : initial.victory->context.players) { player.human = player.player != 2; player.ai = !player.human; }
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}, {2, {4}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id != 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-barrier-join-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    Peers peers(initial, std::vector<std::size_t>(workers.begin(), workers.end()));
    std::filesystem::create_directories(directory);
    const auto services = child_services(initial, false, true, 450, true);
    for (net::PeerIndex peer = 0; peer < 3; ++peer)
        peers.start(peer, [&](auto& options) {
            options.services = services; options.saves.directory = (directory / std::to_string(peer)).string();
        });
    expect(peers.run_to(20), label + "three peers reach the prompt and its autosave settles");
    const auto pending = peers.lives[0]->frame().pending_conflict;
    expect(static_cast<bool>(pending), label + "the team's conflict with the AI is pending");
    if (!pending) return;
    const auto conflict = pending->conflict.id;
    const auto bystander = peers.humans[2];
    hold_ready_reports(peers, conflict); // the readiness window stays open
    peers.order(0, galactic::BattleChoice{conflict, true});
    expect(peers.run_to(40), label + "the team's Begin settles the vote");
    const auto choice_on = [&](const net::PeerIndex peer) {
        std::optional<galactic::BattleJoinSide> side;
        const auto frame = peers.lives[peer]->frame();
        if (frame.latest && frame.latest->seat_control() && frame.latest->seat_control()->battle)
            for (const auto& row : frame.latest->seat_control()->battle->joins) if (row.seat == bystander) side = row.side;
        return side;
    };
    for (net::PeerIndex peer = 0; peer < 3; ++peer)
        expect(choice_on(peer) == galactic::BattleJoinSide::stay_out, label + "the bystander starts out of the battle on every peer");
    { const std::lock_guard lock(peers.pipes.mutex); peers.pipes.hold_release_from = 0; }
    eawr::platform::LiveSaveRequest save; save.seat = peers.humans[0]; save.name = "window";
    const auto token = peers.lives[0]->request_save(save);
    for (auto& live : peers.lives) live->advance_to(80);
    expect(until([&] { const std::lock_guard lock(peers.pipes.mutex); return peers.pipes.held_release.size() == 2; }),
        label + "the host's save barrier is open on the two other peers");
    peers.order(2, galactic::JoinBattleSide{conflict, galactic::BattleJoinSide::first});
    peers.lives[2]->submit(LiveGameOrder{bystander, galactic::PauseGalaxy{}, std::uint64_t{50}}); // refused at once: the driver has read the click
    expect(until([&] { return !peers.lives[2]->rejected_orders().empty(); }), label + "the driver has read the click given inside the barrier");
    expect(peers.lives[2]->rejected_orders().size() == 1 && choice_on(2) == galactic::BattleJoinSide::stay_out,
        label + "the click is neither refused nor applied while the barrier is open");
    {
        const std::lock_guard lock(peers.pipes.mutex);
        for (auto& held : peers.pipes.held_release) peers.pipes.inbox_[held.first].push_back(std::move(held.second));
        peers.pipes.held_release.clear(); peers.pipes.hold_release_from.reset();
    }
    expect(peers.run_to(80), label + "all three peers continue once the barrier clears");
    expect(token != 0 && peers.lives[0]->wait_save(token, 10s) && std::filesystem::exists(directory / "0" / "window.eawrsave"),
        label + "the host's save reaches disk");
    for (net::PeerIndex peer = 0; peer < 3; ++peer) {
        const auto frame = peers.lives[peer]->frame();
        expect(choice_on(peer) == galactic::BattleJoinSide::first, label + "the held click is agreed on peer " + std::to_string(peer));
        expect(frame.conflict && std::any_of(frame.conflict->seats.begin(), frame.conflict->seats.end(),
            [&](const auto& row) { return row.seat == bystander && row.player == 1; }), label + "the seat is bound to the team's player on peer " + std::to_string(peer));
    }
    for (auto& live : peers.lives) live->stop();
    for (net::PeerIndex peer = 0; peer < 3; ++peer)
        expect(!peers.lives[peer]->failure() && peers.lives[peer]->tick_hashes() == peers.lives[0]->tick_hashes(),
            label + "no failure and equal per-tick digests on peer " + std::to_string(peer));
}

// The lone human of a human-versus-AI vote leaves before choosing: no human side remains, so the same live seat policy that
// binds the vote turns the conflict into an instant auto-resolve for the survivor, without a prompt or a tactical child.
void multiplayer_ai_vote_human_leaves() {
    auto initial = multiplayer_child_setup(3);
    for (auto& seat : initial.seats) {
        if (seat.seat_id.value == 2) seat.player = 3;
        else if (seat.seat_id.value == 3) seat.player = 2;
    }
    initial.observer->human_observers = {1, 3};
    for (auto& player : initial.observer->players) player.ai = player.player == 2;
    for (auto& player : initial.victory->context.players) { player.human = player.player != 2; player.ai = !player.human; }
    initial.seat_control.emplace();
    initial.seat_control->teams = {{1, {1}, false}, {2, {2}, false}};
    for (const auto& player : initial.players)
        initial.seat_control->controllers.push_back({player.player_id,
            player.player_id != 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    Pair pair(initial, {1, 4}, LiveGameSession::Pacing::driven, 3000, 0);
    const auto services = child_services(initial, false, true, 450, true);
    const auto configure = [services](auto& options) { options.services = services; };
    pair.start(0, configure); pair.start(1, configure);
    expect(pair.run_to(10), "the human-versus-AI vote is reached");
    const auto pending = pair.lives[0]->frame().pending_conflict;
    expect(pending && pair.lives[1]->frame().pending_conflict && pending->arbitration.route == eawr::campaign::ConflictRoute::vote,
        "the lone human's conflict against the AI waits in the vote on both peers");
    if (!pending) return;
    const auto frozen = pair.galaxy_frame(1);
    pair.order(0, galactic::SeatLeave{});
    for (auto& live : pair.lives) live->advance_to(32);
    expect(pair.lives[1]->wait_for(32, 30s), "the survivor advances through the agreed departure");
    expect(until([&] { return pair.matches[0]->view().reason == viewer::GalacticLanReason::local_left; }),
        "the departing peer completes the same transition frontier before stopping");
    const auto frame = pair.lives[1]->frame();
    expect(!frame.pending_conflict && !frame.battle && !frame.conflict && frame.auto_resolve_outcome,
        "the departure auto-resolves the conflict at once instead of opening a vote or a child");
    expect(!pair.lives[1]->frame(pair.humans[1]).auto_resolve_outcome, "WAR-68 the uninvolved survivor gets no result notice");
    pair.lives[1]->advance_to(60);
    expect(pair.lives[1]->wait_for(60, 30s) && pair.galaxy_frame(1) > frozen, "the campaign clock resumes after the instant result");
    for (auto& live : pair.lives) live->stop();
    expect(!pair.lives[0]->failure() && !pair.lives[1]->failure(), "a mid-vote departure never aborts a peer");
    const auto first = pair.lives[0]->tick_hashes(), second = pair.lives[1]->tick_hashes();
    expect(!first.empty() && second.size() >= first.size()
        && std::equal(first.begin(), first.end(), second.begin()),
        "every shared digest matches through the departure and the instant result");
    const auto commands = pair.lives[1]->record().commands;
    expect(std::none_of(commands.begin(), commands.end(), [](const auto& command) {
        return std::holds_alternative<galactic::BattleChoice>(command.payload);
    }), "no vote was ever cast");
}

// What a recovery fixture may add to the ordinary campaign: another setup (its seats are still the rig's), the services every
// game and every private restore gets, and the engine-side commands of a tick, sourced on every peer and in the replay.
struct RecoveryFixture {
    std::optional<galactic::GalacticSetup> setup;
    std::function<std::shared_ptr<eawr::platform::CampaignServiceConfiguration>(const galactic::GalacticSetup&)> services;
    std::function<std::vector<galactic::GameCommand>(const galactic::GalacticSetup&, std::uint64_t)> engine;
};
// The production live driver and recovery wire protocol, driven at explicit
// boundaries so the ordinary D5 decision cannot be hidden by wall-clock waits.
// #11316: holds a returner's private restore where a big mod's restore spends its time. Open unless a test closes it; the detached
// restore worker shares it, so it is opened again when the rig goes.
struct RestoreGate {
    std::mutex mutex;
    std::condition_variable changed;
    bool closed{};
    unsigned entered{};
    std::optional<std::uint32_t> only; // the one peer whose restore it holds and counts; empty: every peer's. Set before it is closed.
    void pass(const std::uint32_t peer) {
        std::unique_lock lock(mutex);
        if (only && *only != peer) return;
        ++entered; changed.notify_all();
        changed.wait(lock, [this] { return !closed; });
    }
    void set(const bool close) { { const std::lock_guard lock(mutex); closed = close; } changed.notify_all(); }
    unsigned count() { const std::lock_guard lock(mutex); return entered; }
    // The restored game's replay: stands still for good once it has replayed `stop_after` ticks, until the gate is released.
    std::uint64_t stop_after{std::numeric_limits<std::uint64_t>::max()}, replayed{};
    void replay_tick() {
        std::unique_lock lock(mutex);
        if (replayed < stop_after) { ++replayed; return; }
        changed.wait(lock, [this] { return replayed < stop_after; });
    }
    void stop_replay_after(const std::uint64_t ticks) { { const std::lock_guard lock(mutex); replayed = 0; stop_after = ticks; } changed.notify_all(); }
    bool replay_stopped() { const std::lock_guard lock(mutex); return replayed >= stop_after; }
};
struct RecoveryPeers {
    RecoveryPeers(std::uint32_t count, std::size_t workers, std::size_t log_limit = 8U * 1024U * 1024U,
        std::uint64_t timeout = 30'000, bool loading_barrier = true,
        std::optional<std::uint64_t> returning_timeout = {}, bool adaptive = false, std::uint64_t every = 10, bool deferred = false,
        bool opposing_last = false, std::optional<net::MeshIncidentOptions> mesh = {}, RecoveryFixture fixture = {})
        : setup(fixture.setup ? *fixture.setup : policy_setup()), engine(std::move(fixture.engine)), pipes(count), repair_arms(count), repair_attempts(count), repair_refusal(count),
          forced_publication(count, net::GalacticRecoveryRefusal::none) {
        setup.seats.clear();
        for (std::uint32_t seat = 1; seat <= count; ++seat)
            setup.seats.push_back({{seat}, opposing_last && seat == count ? 2U : 1U, eawr::sim::SeatKind::human,
                seat - 1, true, opposing_last && seat == count ? 2U : 1U});
        for (std::uint32_t player = 1; player <= 3; ++player)
            setup.seats.push_back({{count + player}, player, eawr::sim::SeatKind::ai, 0, player != 1 && !(opposing_last && player == 2), 0});
        setup.seat_control->teams = {{1, {1}, false}};
        if (opposing_last) setup.seat_control->teams.push_back({2, {count}, false});
        if (!opposing_last) setup.seat_control->controllers[1].kind = galactic::FactionControl::ai;
        net::GalacticSetupPayload payload;
        payload.roster.campaign = "RecoveryFixture"; payload.roster.difficulty = "FixtureDifficulty";
        payload.roster.seats = setup.seats; payload.roster.teams = setup.seat_control->teams;
        payload.roster.tick_zero.fill(17);
        for (std::uint32_t player = 1; player <= 3; ++player) {
            galactic::MpRosterPlayer row; row.player = player; row.faction_id = player;
            row.faction = "FixtureFaction" + std::to_string(player);
            if (player != 1 && !(opposing_last && player == 2)) row.ai_configuration = {1};
            payload.roster.players.push_back(std::move(row));
        }
        net::SetupOffer offer; offer.domain = std::string(net::galactic_setup_domain);
        offer.setup = require(net::encode_galactic_setup(payload)); offer.seed = setup.seed;
        offer.identity.build = "recovery-fixture-build";
        eawr::sim::MatchIdentity identity;
        identity.domains.push_back({std::string(net::galactic_tick_zero_domain), 1, payload.roster.tick_zero});
        offer.identity.content = eawr::sim::compute_match_identity(std::move(identity));
        for (std::uint32_t peer = 0; peer < count; ++peer)
            offer.seats.push_back({peer, {peer + 1}, opposing_last && peer + 1 == count ? 2U : 1U});
        require(net::encode_setup_offer(offer));
        if (fixture.services) services = fixture.services(setup);
        for (std::uint32_t peer = 0; peer < count; ++peer) {
            games.push_back(std::make_shared<eawr::campaign::GameSession>(require(eawr::campaign::GameSession::create(setup))));
            if (services) require(services->configure(*games.back()));
            pools.push_back(std::make_unique<eawr::platform::ThreadWorkerAdapter>(workers));
        }
        net::GalacticAdapterOptions adapter_options; adapter_options.clock_policy = net::GalacticClockPolicy::limited;
        adapter_options.host_seat = {1};
        net::GalacticSessionAdapter initial(*games.front(), *pools.front(), adapter_options);
        viewer::GalacticLanOptions captured;
        viewer::prepare_galactic_recovery_base(captured, *games.front(), &initial, 0);
        expect(captured.initial_checkpoint && captured.initial_recovery_refusal.empty(),
            "an agreed loading barrier captures the optional immutable recovery base");
        const auto bytes = captured.initial_checkpoint;
        for (std::uint32_t peer = 0; peer < count; ++peer) {
            viewer::GalacticLanOptions options; options.input_delay = offer.input_delay;
            options.exchange_every = every;
            options.deferred_compare = deferred;
            if (loading_barrier) options.initial_checkpoint = bytes;
            else {
                viewer::prepare_galactic_recovery_base(options, *games[peer], nullptr, 0);
                expect(!options.initial_checkpoint && options.initial_recovery_refusal == "checkpoint_unavailable",
                    "an absent loading barrier gives a named optional-feature refusal");
            }
            options.recovery_offer = offer; options.recovery_log_bytes = log_limit; options.completeness_timeout_ms = timeout;
            if (adaptive) {
                options.adaptive_timing = true;
                options.adaptive_rtt_ms = [](net::PeerIndex) { return std::optional<std::uint64_t>{330}; };
            }
            options.diagnostic_sink = [this](std::string_view line) { logs.emplace_back(line); };
            if (returning_timeout && peer == count - 1) options.completeness_timeout_ms = *returning_timeout;
            options.quarantine_recovery_peer = [this, peer](net::PeerIndex remote) {
                pipes.links_[peer][remote] = pipes.links_[remote][peer] = false;
                if (pipes.closes_for_good) pipes.closed_for_good.insert({peer, remote});
            };
            for (std::uint32_t remote = 0; remote < count; ++remote) options.seats.push_back({{remote + 1}, true});
            options.recovery_restore = [setup = setup, services = services, engine = engine, workers, adapter_options, gate = restore_gate, peer](const net::GalacticRecoveryPackage& package)
                -> eawr::core::Result<std::unique_ptr<net::SessionAdapter>> {
                gate->pass(peer);
                auto pool = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
                auto load = services ? services->restore : eawr::checkpoint::GameLoadOptions{};
                load.script_requirement = eawr::campaign::ScriptRequirement::none;
                if (services) load.vote_progress = child_vote_progress();
                auto loaded = eawr::checkpoint::load_game_checkpoint(*package.bytes, eawr::checkpoint::game_identities(setup), load, *pool);
                if (!loaded) return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::failure(loaded.error());
                auto game = std::make_shared<eawr::campaign::GameSession>(std::move(loaded).value().session);
                auto adapter = net::GalacticSessionAdapter::owned(std::move(game), std::move(pool), adapter_options);
                if (!adapter) return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::failure(adapter.error());
                // Always installed: the gate counts (and can stop) every replayed tick, then come the engine's own commands, if any.
                adapter.value()->set_engine_source([setup, engine, gate](const eawr::campaign::GameSession&, const std::uint64_t tick) {
                    gate->replay_tick();
                    return eawr::core::Result<std::vector<galactic::GameCommand>>::success(engine ? engine(setup, tick) : std::vector<galactic::GameCommand>{});
                });
                return eawr::core::Result<std::unique_ptr<net::SessionAdapter>>::success(std::move(adapter).value());
            };
            // Hot join PR E: what the match asks of the (here absent) relay transport, counted per peer.
            options.repair_recovery_links = [this, peer] { ++repair_arms[peer]; return eawr::core::Result<void>::success(); };
            options.restart_recovery_repair = [this, peer] { ++repair_attempts[peer]; return eawr::core::Result<void>::success(); };
            options.recovery_repair_refusal = [this, peer] { return repair_refusal[peer]; };
            options.recovery_peer_released = [this](const net::PeerIndex other) { return other == released_seat; };
            options.recovery_peer_attached = [this](const net::PeerIndex other) { return other != detached_seat; };
            // #11147: every peer gets the room's Kick here; the match itself must leave it to the host.
            options.kick_seat = [this, peer](const net::PeerIndex other) { kicks.emplace_back(peer, other); };
            options.mesh = mesh; // #11147: the online room's pair-loss agreement; empty is the LAN form
            // #12145: as the lobby wires it from the pair keys of the room: each peer holds only its own.
            if (options.mesh) options.mesh->seal = [peer](const net::PeerIndex by, const net::PeerIndex to, const std::uint64_t incident,
                const std::span<const std::uint8_t> statement) -> std::optional<net::MeshSeal> {
                if ((peer != by && peer != to) || by == to) return std::nullopt;
                std::array<std::uint8_t, 32> key{}, match{};
                key.fill(static_cast<std::uint8_t>(16 * std::min(by, to) + std::max(by, to) + 1)); match.fill(7);
                return net::mesh_seal(key, match, by, to, incident, statement);
            };
            options.recovery_publication_probe = [this, peer] { return forced_publication[peer]; };
            transports.push_back(std::make_unique<PipeTransport>(pipes, peer));
            matches.push_back(std::make_unique<viewer::GalacticLanMatch>(*transports.back(), std::move(options)));
            drivers.push_back(matches.back()->driver());
        }
        publications.resize(count); rejected.resize(count); refused.resize(count);
    }
    ~RecoveryPeers() { restore_gate->set(false); restore_gate->stop_replay_after(std::numeric_limits<std::uint64_t>::max()); for (auto& driver : drivers) if (driver) driver->session_ended(); }
    void step(std::uint32_t peer, bool advance, std::span<const LiveGameOrder> orders = {}) {
        const auto previous_publications = publications[peer];
        eawr::platform::LiveGameStepContext context{*games[peer], *pools[peer], advance, {},
            [&](auto error) { rejected[peer].push_back(std::move(error)); }};
        if (engine) context.command_source = [this](const std::uint64_t tick) { return engine(setup, tick); };
        context.reject_order = [&](const LiveGameOrder& order, eawr::core::Diagnostic error) { refused[peer].push_back(order); refused_why.push_back(std::to_string(peer) + ":" + error.message); };
        context.adopt_recovered_owner = [&](eawr::platform::RecoveredGameOwner owner) {
            expect(owner.session && owner.completed_tick == owner.session->completed_tick(), "live recovery publishes a complete private owner");
            if (before_adopt) before_adopt(peer);
            games[peer] = std::move(owner.session); ++publications[peer];
            return eawr::core::Result<void>::success();
        };
        require(drivers[peer]->step(context, orders, ++now));
        if (after_swap && publications[peer] != previous_publications) after_swap(peer);
    }
    // A step of a peer whose match may end here: the driver then reports the failure that ended it.
    void step_may_fail(std::uint32_t peer, bool advance) {
        eawr::platform::LiveGameStepContext context{*games[peer], *pools[peer], advance, {}, [](auto) {}};
        context.reject_order = [](const LiveGameOrder&, eawr::core::Diagnostic) {};
        static_cast<void>(drivers[peer]->step(context, {}, ++now));
    }
    void run(std::uint64_t target, bool include_last = true) {
        const auto count = static_cast<std::uint32_t>(games.size()) - (include_last ? 0U : 1U);
        for (std::uint64_t round = 0; round < 10'000; ++round) {
            bool ready = true;
            for (std::uint32_t peer = 0; peer < count; ++peer) {
                step(peer, games[peer]->completed_tick() < target);
                ready = ready && games[peer]->completed_tick() >= target;
            }
            if (ready) { for (unsigned drain = 0; drain < 4; ++drain) for (std::uint32_t peer = 0; peer < count; ++peer) step(peer, false); return; }
        }
        throw std::runtime_error("live recovery fixture did not reach " + std::to_string(target));
    }
    net::GalacticRecoveryRefusal recover(std::uint32_t source, std::uint64_t survivor_target,
        std::optional<std::uint32_t> target = {}) {
        const auto returning = target.value_or(static_cast<std::uint32_t>(games.size() - 1));
        auto result = matches[returning]->request_recovery(source);
        for (std::uint64_t round = 0; round < 20'000; ++round) {
            for (std::uint32_t peer = 0; peer < games.size(); ++peer)
                step(peer, peer != returning && games[peer]->completed_tick() < survivor_target);
            if (result.wait_for(0ms) == std::future_status::ready) {
                const auto refusal = result.get();
                // Let the survivor consume its successful publication promise.
                for (unsigned drain = 0; drain < 4; ++drain) for (std::uint32_t peer = 0; peer < games.size(); ++peer) step(peer, false);
                return refusal;
            }
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("live recovery transaction did not settle");
    }
    galactic::GalacticSetup setup;
    std::function<std::vector<galactic::GameCommand>(const galactic::GalacticSetup&, std::uint64_t)> engine;
    std::shared_ptr<eawr::platform::CampaignServiceConfiguration> services;
    Pipes pipes;
    std::shared_ptr<RestoreGate> restore_gate = std::make_shared<RestoreGate>();
    std::vector<std::unique_ptr<eawr::platform::ThreadWorkerAdapter>> pools;
    std::vector<std::shared_ptr<eawr::campaign::GameSession>> games;
    std::vector<std::unique_ptr<PipeTransport>> transports;
    std::vector<std::unique_ptr<viewer::GalacticLanMatch>> matches;
    std::vector<std::shared_ptr<eawr::platform::LiveGameStepDriver>> drivers;
    std::vector<std::uint32_t> publications;
    std::vector<std::vector<eawr::core::Diagnostic>> rejected;
    std::vector<std::vector<LiveGameOrder>> refused; // orders a driver refused by name (the session settles a save request on it)
    std::vector<std::string> logs; // diagnostic lines of every peer, in step order (one thread)
    std::vector<std::string> refused_why; // "peer:message" of every order a driver refused
    std::function<void(std::uint32_t)> before_adopt;
    std::function<void(std::uint32_t)> after_swap;
    std::uint64_t now{};
    // Hot join PR E: per peer, how often the match armed its repair credentials, began a repair attempt, and the reason the
    // (pretend) room gave for refusing the latest reattachment.
    std::vector<unsigned> repair_arms, repair_attempts, repair_refusal;
    std::vector<net::GalacticRecoveryRefusal> forced_publication; // other than none: this peer's publication fails
    std::optional<net::PeerIndex> released_seat; // the (pretend) room released this seat
    std::optional<net::PeerIndex> detached_seat; // the (pretend) room holds this seat: its player is not attached
    std::vector<std::pair<net::PeerIndex, net::PeerIndex>> kicks; // (who asked, whom): the (pretend) room's Kick
};

// #9237: inspect the driver boundary itself, then put a chat request in the
// replacement core's first incoming batch. The deliberately stale table stands
// for the old session's view; the recovered game has peers 0 and 1 together.
void recovery_chat_rebind_before_first_pump() {
    RecoveryPeers rig(3, 1, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, true);
    rig.run(20);
    // Keep the stream open and stall the host before D5: a committed leave
    // would correctly make its old seat's chat permanently unavailable.
    for (unsigned stall = 0; stall < 12; ++stall) { rig.step(1, true); rig.step(2, true); }
    bool observed_swap = false;
    rig.before_adopt = [&](std::uint32_t peer) {
        if (peer != 0) return;
        auto hub = rig.matches[0]->chat_hub();
        net::ChatAllianceTable old_alliance(3); old_alliance.set(0, 2, true);
        hub->set_alliance(std::move(old_alliance));
        hub->set_roles({net::ChatRole::bystander, net::ChatRole::bystander, net::ChatRole::bystander});
    };
    rig.after_swap = [&](std::uint32_t peer) {
        if (peer != 0) return;
        observed_swap = true;
        auto hub = rig.matches[0]->chat_hub();
        expect(hub->snapshot()->attached && hub->snapshot()->self_role == net::ChatRole::player,
            "recovered chat has refreshed the host role before the replacement pumps");
        expect(hub->submit("after recovery", net::ChatChannel::allies), "post queued immediately after swap");
        std::vector<std::uint8_t> frame{net::match_chat_request_kind, 1, 7, 0, 'r', 'e', 'b', 'o', 'u', 'n', 'd'};
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.inbox_[0].push_front({1, std::move(frame)});
    };
    expect(rig.recover(1, 600, 0) == net::GalacticRecoveryRefusal::none && observed_swap,
        "host recovery publishes the replacement session");
    for (unsigned round = 0; round < 50; ++round) for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, false);
    expect(chat_spoken(*rig.matches[0], 1, "rebound"), "replacement session delivers its first chat request to the rebound hub");
    expect(chat_spoken(*rig.matches[1], 0, "after recovery"), "the recovered alliance delivers the line to the new ally");
    expect(!chat_spoken(*rig.matches[2], 0, "after recovery"), "the old ally does not see the line");
}
// #7853: three peers, the host drops; both survivors derive the same barrier leader, one saves and the file loads.
void three_peer_survivor_saves_after_host_drop() {
    RecoveryPeers rig(3, 1);
    rig.run(20);
    rig.pipes.open_[0] = false;
    const auto survivors_run = [&](const std::uint64_t target, std::span<const LiveGameOrder> orders = {}) {
        for (unsigned round = 0; round < 10'000; ++round) {
            for (std::uint32_t peer = 1; peer < 3; ++peer)
                rig.step(peer, rig.games[peer]->completed_tick() < target, peer == 2 && round == 0 ? orders : std::span<const LiveGameOrder>{});
            if (rig.games[1]->completed_tick() >= target && rig.games[2]->completed_tick() >= target) {
                for (unsigned drain = 0; drain < 4; ++drain) for (std::uint32_t peer = 1; peer < 3; ++peer) rig.step(peer, false);
                return;
            }
        }
        throw std::runtime_error("survivors did not reach " + std::to_string(target));
    };
    survivors_run(120);
    expect(!rig.games[1]->galaxy().seats()[0].active && !rig.games[2]->galaxy().seats()[0].active,
        "both survivors applied the host's departure");
    const std::vector<LiveGameOrder> save{LiveGameOrder{{3}, galactic::SaveRequest{1, false, false, false}, {}}};
    std::optional<eawr::platform::AgreedGameSave> agreed;
    for (unsigned round = 0; round < 4000 && !agreed; ++round) {
        for (std::uint32_t peer = 1; peer < 3; ++peer)
            rig.step(peer, true, peer == 2 && round == 0 ? std::span<const LiveGameOrder>(save) : std::span<const LiveGameOrder>{});
        agreed = rig.drivers[2]->take_agreed_save();
        expect(!rig.drivers[1]->take_agreed_save(), "only the requesting survivor receives the save");
    }
    expect(agreed.has_value() && !agreed->failure && !agreed->bytes.empty(), "the requesting survivor receives the agreed save");
    survivors_run(rig.games[1]->completed_tick() + 40);
    expect(rig.games[1]->state_sha256() == rig.games[2]->state_sha256(), "survivors agree after the save barrier");
    if (!agreed || agreed->bytes.empty()) return;
    const auto saved = require(eawr::checkpoint::parse_checkpoint(agreed->bytes));
    const auto resume = require(eawr::checkpoint::inspect_game_resume(saved));
    const eawr::platform::ThreadWorkerAdapter executor(1);
    eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none;
    auto restored = require(eawr::checkpoint::load_game_checkpoint(agreed->bytes, eawr::checkpoint::game_identities(rig.setup), load, executor));
    net::GalacticAdapterOptions options; options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter adapter(restored.session, executor, options);
    require(adapter.restore_network_state(resume.network_state));
    for (int step = 0; step < 3; ++step) { require(adapter.install(std::vector<net::SeatInput>{})); require(adapter.step()); }
    expect(adapter.completed_tick() == resume.completed_tick + 3, "the survivor's save loads and continues");
}

// #7852: a save request in the batch of a peer whose match failed while recovery listens is refused by name, not dropped:
// the live session settles it as rejected on that refusal, so it cannot hold later saves as already in progress.
void failed_match_refuses_a_save_request_by_name() {
    RecoveryPeers rig(3, 1);
    rig.run(20);
    rig.pipes.open_[2] = false;
    const std::vector<LiveGameOrder> save{LiveGameOrder{{3}, galactic::SaveRequest{7, false, false, false}, {}}};
    for (unsigned round = 0; round < 200'000 && rig.matches[2]->view().phase != viewer::GalacticLanPhase::ended; ++round) {
        rig.step(0, true); rig.step(1, true); rig.step(2, true);
    }
    expect(rig.matches[2]->view().phase == viewer::GalacticLanPhase::ended, "the isolated peer's match fails while recovery listens");
    expect(rig.refused[2].empty(), "nothing was refused before the save request");
    rig.step(2, true, save);
    expect(rig.refused[2].size() == 1 && std::holds_alternative<galactic::SaveRequest>(rig.refused[2].front().payload)
        && std::get<galactic::SaveRequest>(rig.refused[2].front().payload).slot == 7,
        "the failed match refuses the save request by name");
}

// #8814: a desync that waits for its recovery refuses the orders given meanwhile once and submits none of them.
void desync_with_recovery_refuses_orders_once() {
    RecoveryPeers rig(3, 1);
    rig.run(20);
    require(rig.games[2]->submit({{rig.games[2]->completed_tick(), {1}, 999}, galactic::DebugSetPlanetOwner{rig.setup.planets.front().id, 3}}));
    for (unsigned round = 0; round < 5'000 && rig.matches[1]->view().reason != viewer::GalacticLanReason::desync; ++round)
        for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, true);
    expect(rig.matches[1]->view().reason == viewer::GalacticLanReason::desync, "the match is frozen by a desync while recovery listens");
    expect(rig.refused[1].empty() && !rig.publications[1], "nothing was refused before the order");
    // The submission refuses a timed order by itself, so a second refusal shows an order that was submitted after its refusal.
    const std::vector<LiveGameOrder> given{LiveGameOrder{{2}, galactic::PauseGalaxy{}, {}}, LiveGameOrder{{2}, galactic::PauseGalaxy{}, std::uint64_t{500}}};
    rig.step(1, true, given);
    expect(rig.refused[1].size() == 2, "each order given in a diagnosed desync is refused exactly once, not submitted too");
}

// #8814: orders a save barrier holds when the live session ends are gone with it: a later step of the driver refuses only its own.
void held_orders_end_with_the_session() {
    RecoveryPeers rig(3, 1);
    rig.run(20);
    { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.hold_release_from = 0; }
    const std::vector<LiveGameOrder> save{LiveGameOrder{{1}, galactic::SaveRequest{1, false, false, false}, {}}};
    const auto open = [&] { const std::lock_guard lock(rig.pipes.mutex); return rig.pipes.held_release.size() == 2; };
    for (unsigned round = 0; round < 4000 && !open(); ++round) for (std::uint32_t peer = 0; peer < 3; ++peer)
        rig.step(peer, true, peer == 0 && round == 0 ? std::span<const LiveGameOrder>(save) : std::span<const LiveGameOrder>{});
    expect(open(), "the save barrier is open on the two other peers");
    const std::vector<LiveGameOrder> held{LiveGameOrder{{2}, galactic::PauseGalaxy{}, {}}};
    rig.step(1, true, held);
    expect(rig.refused[1].empty(), "the barrier holds the order");
    rig.drivers[1]->session_ended();
    std::vector<LiveGameOrder> refused;
    eawr::platform::LiveGameStepContext context{*rig.games[1], *rig.pools[1], true, {}, [](auto) {}};
    context.reject_order = [&](const LiveGameOrder& order, eawr::core::Diagnostic) { refused.push_back(order); };
    const std::vector<LiveGameOrder> later{LiveGameOrder{{2}, galactic::ResumeGalaxy{}, {}}};
    expect(!rig.drivers[1]->step(context, later, ++rig.now), "a driver whose session ended does not drive another");
    expect(refused.size() == 1 && std::holds_alternative<galactic::ResumeGalaxy>(refused.front().payload),
        "only the later step's own order is refused, not the one the ended session held");
}

// #7872: the match also ends a step early, with success, while a return is under way. A save request in such a step is refused by
// name exactly once, on each of those ways out: the peer is held for the return, the step publishes the returned game, the peer is
// quarantined. (The failed match is the case above.) A step that kept silent would leave the save requested for good.
void recovery_steps_refuse_a_save_request_by_name(const std::size_t workers) {
    const std::string label = "save during a return, workers " + std::to_string(workers) + ": ";
    constexpr const char* pending = "recovery_publication_pending";
    std::int64_t slot = 0;
    // Steps the peer once with a save request of its own seat in the batch: the reason of the one refusal it got.
    const auto save = [&](RecoveryPeers& rig, const std::uint32_t peer, const bool advance) -> std::string {
        const std::vector<LiveGameOrder> order{LiveGameOrder{{peer + 1}, galactic::SaveRequest{++slot, false, false, false}, {}}};
        const auto orders = rig.refused[peer].size(), reasons = rig.refused_why.size();
        rig.step(peer, advance, order);
        if (rig.refused[peer].size() != orders + 1 || rig.refused_why.size() != reasons + 1) return "refused " + std::to_string(rig.refused[peer].size() - orders) + " times";
        const auto* request = std::get_if<galactic::SaveRequest>(&rig.refused[peer].back().payload);
        return request && request->slot == slot ? rig.refused_why.back().substr(rig.refused_why.back().find(':') + 1) : "another order was refused";
    };
    for (const bool quarantine : {false, true}) {
        RecoveryPeers rig(3, workers); rig.run(20);
        rig.pipes.open_[2] = false; rig.run(60, false); rig.pipes.open_[2] = true;
        // Peer 1 gets no commit while it is held back, so the survivors stand at the fence and the returner waits for them.
        const auto held = rig.pipes.defer(0, 1, net::GalacticRecoveryStage::commit);
        auto result = rig.matches[2]->request_recovery(0);
        unsigned published_steps = 0;
        const auto returner_saves = [&] {
            const auto before = rig.publications[2];
            auto reason = save(rig, 2, false);
            if (rig.publications[2] != before) {
                ++published_steps;
                expect(reason == pending, label + "the step that publishes the returned game refuses the save (" + reason + ")");
            }
            return reason;
        };
        const auto round = [&] {
            for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, rig.games[peer]->completed_tick() < 400);
            // Once the return is complete the seat plays again, and a save it asks for is taken.
            if (result.wait_for(0ms) != std::future_status::ready) static_cast<void>(returner_saves());
            else rig.step(2, false);
        };
        for (std::uint64_t count = 0; count < 20'000 && !rig.pipes.held[held].blocked; ++count) { round(); std::this_thread::sleep_for(1ms); }
        expect(rig.pipes.held[held].blocked, label + "the survivors reached the fence with the commit held back");
        if (!rig.pipes.held[held].blocked) return;
        auto reason = returner_saves();
        expect(reason == pending, label + "the returner held for its return refuses the save (" + reason + ")");
        reason = save(rig, 0, true);
        expect(reason == pending, label + "the source held for the return refuses the save (" + reason + ")");
        if (quarantine) {
            // Its source is the one player the returner cannot go on without: a message of it past the size bound, and it gives up in that step.
            { const std::lock_guard lock(rig.pipes.mutex);
              rig.pipes.inbox_[2].push_front({0, std::vector<std::uint8_t>(net::max_batch_bytes + 6, net::sealed_batch_kind)}); }
            reason = save(rig, 2, false);
            expect(reason == "recovery_quarantined" && rig.matches[2]->view().recovery_ended, label + "the step that quarantines the peer refuses the save (" + reason + ")");
            expect(result.wait_for(0ms) == std::future_status::ready && result.get() == net::GalacticRecoveryRefusal::limit, label + "the return ends at its input bound");
            continue;
        }
        rig.pipes.release(held);
        for (std::uint64_t count = 0; count < 20'000 && result.wait_for(0ms) != std::future_status::ready; ++count) { round(); std::this_thread::sleep_for(1ms); }
        expect(result.wait_for(0ms) == std::future_status::ready && result.get() == net::GalacticRecoveryRefusal::none, label + "the return completes");
        expect(published_steps == 1, label + "the returned game was published in one step");
        rig.run(rig.games[0]->completed_tick() + 40);
        for (std::uint32_t peer = 0; peer < 3; ++peer)
            expect(rig.games[peer]->state_sha256() == rig.games.front()->state_sha256(), label + "the refused saves leave every peer on one history");
    }
}

// #8807 helper: a survivor's agreed save loads and continues (the tail of the three-peer test, for any peer count).
void survivor_save_loads(const galactic::GalacticSetup& setup, const std::vector<std::uint8_t>& bytes, const std::string& label) {
    const auto saved = require(eawr::checkpoint::parse_checkpoint(bytes));
    const auto resume = require(eawr::checkpoint::inspect_game_resume(saved));
    const eawr::platform::ThreadWorkerAdapter executor(1);
    eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none;
    auto restored = require(eawr::checkpoint::load_game_checkpoint(bytes, eawr::checkpoint::game_identities(setup), load, executor));
    net::GalacticAdapterOptions options; options.clock_policy = net::GalacticClockPolicy::limited;
    net::GalacticSessionAdapter adapter(restored.session, executor, options);
    require(adapter.restore_network_state(resume.network_state));
    for (int step = 0; step < 3; ++step) { require(adapter.install(std::vector<net::SeatInput>{})); require(adapter.step()); }
    expect(adapter.completed_tick() == resume.completed_tick + 3, label + "the survivor's save loads and continues");
}

// #8807 part 2: six peers, the host drops, then peer 1, then peers 2 and 3. The two peers left agree on the smaller
// roster, one of them saves through the barrier of the remaining seats, and the file loads. At every worker count.
void cascading_survivors_save_after_host_drop(const std::size_t workers) {
    const std::string label = "cascade, workers " + std::to_string(workers) + ": ";
    RecoveryPeers rig(6, workers);
    rig.run(20);
    std::vector<std::uint32_t> alive{0, 1, 2, 3, 4, 5};
    const auto run_alive = [&](const std::uint64_t target) {
        for (unsigned round = 0; round < 20'000; ++round) {
            for (const auto peer : alive) rig.step(peer, rig.games[peer]->completed_tick() < target);
            const bool ready = std::all_of(alive.begin(), alive.end(), [&](const auto peer) { return rig.games[peer]->completed_tick() >= target; });
            if (ready) {
                for (unsigned drain = 0; drain < 4; ++drain) for (const auto peer : alive) rig.step(peer, false);
                return;
            }
        }
        throw std::runtime_error(label + "survivors did not reach " + std::to_string(target));
    };
    const auto drop = [&](const std::vector<std::uint32_t>& lost) {
        for (const auto peer : lost) {
            rig.pipes.open_[peer] = false;
            alive.erase(std::remove(alive.begin(), alive.end(), peer), alive.end());
        }
        std::uint64_t now_tick = 0;
        for (const auto peer : alive) now_tick = std::max(now_tick, rig.games[peer]->completed_tick());
        run_alive(now_tick + 100);
        for (const auto survivor : alive) for (const auto peer : lost)
            expect(!rig.games[survivor]->galaxy().seats()[peer].active,
                label + "survivor " + std::to_string(survivor) + " applied the departure of peer " + std::to_string(peer));
    };
    drop({0});
    drop({1});
    // One at a time, as in the task ("then 2 more"). This rig has no mesh incident, which is the LAN path (a room without the
    // online mesh): a closed link there starts a per-seat departure that needs a proposal and a ready from EVERY non-departed
    // seat (LockstepSession::advance_departure), so two seats lost in the same step wait on each other for ever and the first
    // departure ends in departure_errors::timeout. The simultaneous case is below
    // (simultaneous_double_drop_without_mesh_ends_cleanly) and, with the mesh incident of the online game, in
    // mesh_session_tests ("two crashes of six").
    drop({2});
    drop({3});
    expect(alive == std::vector<std::uint32_t>({4, 5}), label + "two peers are left");
    const std::vector<LiveGameOrder> save{LiveGameOrder{{6}, galactic::SaveRequest{1, false, false, false}, {}}};
    std::optional<eawr::platform::AgreedGameSave> agreed;
    for (unsigned round = 0; round < 4000 && !agreed; ++round) {
        for (const auto peer : alive)
            rig.step(peer, true, peer == 5 && round == 0 ? std::span<const LiveGameOrder>(save) : std::span<const LiveGameOrder>{});
        agreed = rig.drivers[5]->take_agreed_save();
        expect(!rig.drivers[4]->take_agreed_save(), label + "only the requesting survivor receives the save");
    }
    expect(agreed.has_value() && !agreed->failure && !agreed->bytes.empty(), label + "the requesting survivor receives the agreed save");
    run_alive(std::max(rig.games[4]->completed_tick(), rig.games[5]->completed_tick()) + 40);
    expect(rig.games[4]->state_sha256() == rig.games[5]->state_sha256(), label + "survivors agree after the save barrier");
    if (agreed && !agreed->bytes.empty()) survivor_save_loads(rig.setup, agreed->bytes, label);
}

// #8807 parts 1 and 2: the host drops, then one peer loses every link. That peer's match ends (it cannot agree with anyone),
// the others carry on without it, and the ended peer's driver reports that no save barrier can run but a local save is open.
// Tearing the whole rig down takes a bounded time.
void isolated_survivor_ends_cleanly_with_a_local_save_open(const std::size_t workers) {
    const std::string label = "isolated, workers " + std::to_string(workers) + ": ";
    auto rig = std::make_unique<RecoveryPeers>(6, workers, 8U * 1024U * 1024U, 2'000);
    rig->run(20);
    rig->pipes.open_[0] = false;
    // Peers 1..5 run on without the host; peer 5 then stops hearing from everyone.
    for (unsigned round = 0; round < 200'000 && rig->games[1]->completed_tick() < 140; ++round)
        for (std::uint32_t peer = 1; peer < 6; ++peer) rig->step(peer, rig->games[peer]->completed_tick() < 140);
    rig->pipes.open_[5] = false;
    for (unsigned round = 0; round < 400'000 && rig->matches[5]->view().phase != viewer::GalacticLanPhase::ended; ++round)
        for (std::uint32_t peer = 1; peer < 6; ++peer) rig->step(peer, true);
    const auto view = rig->matches[5]->view();
    expect(view.phase == viewer::GalacticLanPhase::ended, label + "the cut-off peer's match ends");
    expect(view.reason == viewer::GalacticLanReason::stalled, label + "it ends as a stalled lost connection (no input arrives)");
    expect(rig->drivers[5]->saves_closed(), label + "an ended match runs no save barrier");
    expect(!rig->drivers[5]->may_save({6}), label + "the ended seat cannot ask the others to agree on a save");
    expect(rig->drivers[5]->local_save_open(), label + "the ended seat may still save its last agreed state");
    for (std::uint32_t peer = 1; peer < 5; ++peer)
        expect(!rig->drivers[peer]->saves_closed() && rig->drivers[peer]->may_save({peer + 1}),
            label + "the connected peers keep their save barrier");
    const auto target = rig->games[1]->completed_tick() + 40;
    for (unsigned round = 0; round < 40'000; ++round) {
        bool ready = true;
        for (std::uint32_t peer = 1; peer < 5; ++peer) {
            rig->step(peer, rig->games[peer]->completed_tick() < target);
            ready = ready && rig->games[peer]->completed_tick() >= target;
        }
        if (ready) break;
    }
    for (std::uint32_t peer = 2; peer < 5; ++peer)
        expect(rig->games[peer]->state_sha256() == rig->games[1]->state_sha256(), label + "the connected peers still agree");
    const auto teardown = std::chrono::steady_clock::now();
    rig.reset();
    expect(std::chrono::steady_clock::now() - teardown < 10s, label + "tearing the lockstep rig down takes a bounded time");
}

// #8807: two peers lost in the SAME step, without the online mesh incident (the LAN path). Pinned outcome, the one the code
// gives today: each survivor starts a departure for the first lost seat (LockstepSession::advance_departure), which needs a
// proposal and a ready from every seat that has not left, including the other lost seat; that vote never comes, so after the
// completeness timeout the departure returns departure_errors::timeout, the pump fails, and the match ENDS for both survivors
// (reason link_lost). It is a bounded end, not a hang, and the driver then offers no barrier but a local save of the last
// agreed tick. If a later change makes the survivors carry on instead (a seat whose link is closed and which never voted
// dropped from the vote set), this test must fail and be rewritten on purpose, not pass silently: see the #8807 follow-up.
// The online game does not take this path: its mesh incident removes both seats in one decision (mesh_session_tests).
// The LAN-path rewrite is owned by #8861; this test pins today's behaviour until then.
void simultaneous_double_drop_without_mesh_ends_cleanly(const std::size_t workers) {
    const std::string label = "simultaneous drop, workers " + std::to_string(workers) + ": ";
    auto rig = std::make_unique<RecoveryPeers>(6, workers, 8U * 1024U * 1024U, 2'000);
    rig->run(20);
    std::vector<std::uint32_t> alive{0, 1, 2, 3, 4, 5};
    const auto run_alive = [&](const std::uint64_t target) {
        for (unsigned round = 0; round < 40'000; ++round) {
            for (const auto peer : alive) rig->step(peer, rig->games[peer]->completed_tick() < target);
            if (std::all_of(alive.begin(), alive.end(), [&](const auto peer) { return rig->games[peer]->completed_tick() >= target; })) return;
        }
        throw std::runtime_error(label + "peers did not reach " + std::to_string(target));
    };
    for (const std::uint32_t lost : {0U, 1U}) {
        rig->pipes.open_[lost] = false;
        alive.erase(std::remove(alive.begin(), alive.end(), lost), alive.end());
        std::uint64_t base = 0;
        for (const auto peer : alive) base = std::max(base, rig->games[peer]->completed_tick());
        run_alive(base + 100);
    }
    rig->pipes.open_[2] = false; rig->pipes.open_[3] = false;
    alive = {4, 5};
    const auto stalled_at = std::max(rig->games[4]->completed_tick(), rig->games[5]->completed_tick());
    const auto ended = [&](const std::uint32_t peer) { return rig->matches[peer]->view().phase == viewer::GalacticLanPhase::ended; };
    for (unsigned round = 0; round < 400'000 && !(ended(4) && ended(5)); ++round)
        for (const auto peer : alive) rig->step(peer, true);
    for (const auto peer : alive) {
        const std::string who = label + "survivor " + std::to_string(peer) + " ";
        expect(ended(peer), who + "ends its match when the lost seats' votes never come");
        expect(rig->matches[peer]->view().reason == viewer::GalacticLanReason::link_lost, who + "ends as a lost connection");
        expect(rig->games[peer]->completed_tick() <= stalled_at + 20, who + "does not carry on past the stall");
        expect(rig->drivers[peer]->saves_closed() && !rig->drivers[peer]->may_save({peer + 1}), who + "has no save barrier left");
        expect(rig->drivers[peer]->local_save_open(), who + "may save its last agreed tick locally");
    }
    const auto teardown = std::chrono::steady_clock::now();
    rig.reset();
    expect(std::chrono::steady_clock::now() - teardown < 10s, label + "tearing the lockstep rig down takes a bounded time");
}

galactic::GalacticSetup three_human_departure_setup();

// #8807 review 1: the whole local-save path with the REAL driver. Three humans over a real GalacticLanMatch each; peer 2 loses
// every inbound link, its lockstep stalls past the completeness timeout and the match ends as a lost connection (reason
// stalled, pinned). The step driver fails, the simulation thread leaves its loop, and only then does the player ask to save:
// the request must reach capture_local_save with the thread gone, write the file, mark it, and the file must load as the last
// agreed tick with the other humans still seated (it loads as a continuation of that state).
// #8954: "agreed" is checked against the other two players, who play on, not against the session that failed. A link that goes silent
// both ways while it still reads open is the exception: a player who is behind the others then holds their input for longer than they
// hold its own, and runs that input out before it stalls. Its save lies past the last shared state by at most the input delay and one.
void lost_connection_saves_locally_through_a_live_session(const std::size_t workers, const bool silent_and_behind) {
    const std::string label = std::string(silent_and_behind ? "silent connection" : "lost connection") + ", workers " + std::to_string(workers) + ": ";
    const auto setup = three_human_departure_setup(); // with the control the others need to play on without peer 2
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-lost-save-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::filesystem::create_directories(directory);
    Peers peers(setup, {workers, workers, workers}, [](viewer::GalacticLanOptions& options, net::PeerIndex) {
        options.completeness_timeout_ms = 1500;
    });
    for (net::PeerIndex peer = 0; peer < 3; ++peer)
        peers.start(peer, [&](auto& options) { options.saves.directory = (directory / ("peer" + std::to_string(peer))).string(); });
    expect(peers.run_to(30), label + "three peers run");
    // At tick 30 everybody has sent input for the delay and one more tick. Whoever goes there alone proves that the others' input
    // arrived, and that its own went out: the last state all three can share when peer 2 is cut off now.
    const auto lead = viewer::GalacticLanOptions{}.input_delay + 1;
    const auto shared = 30 + lead;
    for (net::PeerIndex peer = 0; peer < 3; ++peer) if ((peer == 2) != silent_and_behind) {
        peers.lives[peer]->advance_to(shared);
        expect(peers.lives[peer]->wait_for(shared, 30s), label + "the player ahead uses up the input of the others");
    }
    if (silent_and_behind) {
        { const std::lock_guard lock(peers.pipes.mutex); peers.pipes.swallowed = {{2, 0}, {2, 1}}; }
        peers.lives[2]->advance_to(400);
        expect(until([&] { return peers.lives[2]->completed_tick() == shared + lead; }, 30s), label + "the player behind runs on alone");
    }
    {
        const std::lock_guard lock(peers.pipes.mutex);
        peers.pipes.open_[2] = false;
    }
    peers.order(0, galactic::SetSpeed{false, double_speed}); // peer 2 never hears of it
    for (auto& live : peers.lives) live->advance_to(400);
    expect(until([&] { return peers.lives[2]->failure().has_value(); }, 60s), label + "the cut-off peer's session fails");
    const auto view = peers.matches[2]->view();
    expect(view.phase == viewer::GalacticLanPhase::ended && view.reason == viewer::GalacticLanReason::stalled,
        label + "its match ends as a stalled lost connection");
    const auto tick = peers.lives[2]->completed_tick();
    expect(tick == (silent_and_behind ? shared + lead : shared), label + "it stops where the input of the others ends: " + std::to_string(tick));
    eawr::platform::LiveSaveRequest request; request.seat = peers.humans[2]; request.name = "lost";
    const auto token = peers.lives[2]->request_save(request);
    // wait_save returns at once for a session that already failed (its wait predicate includes failure()), so poll the outcome.
    expect(token != 0 && until([&] { return peers.lives[2]->terminal_save_outcome(token).has_value(); }, 20s),
        label + "the local save settles after the simulation thread stopped");
    const auto outcomes = peers.lives[2]->save_outcomes();
    const auto saved = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& row) { return row.token == token; });
    expect(saved != outcomes.end() && saved->phase == eawr::platform::LiveSavePhase::completed && saved->local_continuation
        && saved->completed_tick == tick, label + "the ended match saved its last agreed tick, marked as a continuation");
    std::ifstream input(directory / "peer2" / "lost.eawrsave", std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    expect(!bytes.empty(), label + "the save file exists");
    if (!bytes.empty()) {
        const eawr::platform::ThreadWorkerAdapter executor(1);
        eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none;
        auto restored = require(eawr::checkpoint::load_game_checkpoint(bytes, eawr::checkpoint::game_identities(setup), load, executor));
        expect(restored.session.completed_tick() == tick, label + "the file loads at the last agreed tick");
        for (const net::PeerIndex other : {0U, 1U})
            expect(peers.lives[other]->wait_for(tick + 10, 60s) && !peers.lives[other]->failure(), label + "the other players play on; "
                + (peers.lives[other]->failure() ? peers.lives[other]->failure()->message : std::string{}));
        const auto own = peers.lives[2]->tick_hashes();
        // A lockstep tick hash covers the shared clock too; nobody had touched it before the cut.
        net::GalacticAdapterOptions clock; clock.clock_policy = net::GalacticClockPolicy::limited;
        const net::GalacticSessionAdapter loaded(restored.session, executor, clock);
        expect(own.size() == tick && loaded.state_hash() == own.back(), label + "the file holds the state the session ended with");
        for (const net::PeerIndex other : {0U, 1U}) {
            const auto theirs = peers.lives[other]->tick_hashes();
            const auto known = std::min(own.size(), theirs.size());
            const auto same = static_cast<std::uint64_t>(std::mismatch(own.begin(), own.begin() + static_cast<std::ptrdiff_t>(known), theirs.begin()).first - own.begin());
            expect(known == tick && same == shared, label + "the others had the same state up to tick " + std::to_string(shared) + ", not " + std::to_string(same));
        }
        std::size_t active_humans = 0;
        for (const auto& seat : restored.session.galaxy().seats())
            if (seat.active && seat.kind == eawr::sim::SeatKind::human) ++active_humans;
        expect(active_humans == 3, label + "all three human seats are still seated in the file (it loads as a continuation of that state)");
    }
    const auto stopping = std::chrono::steady_clock::now();
    for (auto& live : peers.lives) live->stop();
    expect(std::chrono::steady_clock::now() - stopping < 10s, label + "stopping every session takes a bounded time");
}

// #8807 review 3: only a lost connection opens the local save. A match that fails for another reason (here: the roster does not
// match the transport, an options error) may sit apart from the other peers' state, so its request is rejected.
void other_failure_gets_no_local_save() {
    auto setup = multiplayer_child_setup(4, 3); galactic_test::mark_multiplayer(setup);
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-other-fail-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::filesystem::create_directories(directory);
    Peers peers(setup, {1, 1, 1}, [](viewer::GalacticLanOptions& options, net::PeerIndex peer) {
        if (peer == 0) options.seats.pop_back(); // the roster no longer matches the three transport peers
    });
    peers.start(0, [&](auto& options) { options.saves.directory = directory.string(); });
    peers.lives[0]->advance_to(5);
    expect(until([&] { return peers.lives[0]->failure().has_value(); }, 30s), "a roster that does not match the transport fails the session");
    const auto view = peers.matches[0]->view();
    expect(view.phase == viewer::GalacticLanPhase::ended && view.reason == viewer::GalacticLanReason::failed,
        "an options error ends the match as failed, not as a lost connection");
    eawr::platform::LiveSaveRequest request; request.seat = peers.humans[0]; request.name = "other";
    const auto token = peers.lives[0]->request_save(request);
    const auto outcomes = peers.lives[0]->save_outcomes();
    const auto row = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& item) { return item.token == token; });
    expect(row != outcomes.end() && row->phase == eawr::platform::LiveSavePhase::rejected && !row->local_continuation,
        "a failure that is not a lost connection writes no local save");
    expect(!std::filesystem::exists(directory / "other.eawrsave"), "no file was written");
    peers.lives[0]->stop();
}

// #9636: a session-ending fault never leaves a peer to find out as a lost connection. The first peer to meet it tells the
// others before it goes, so every peer ends with the SAME code (not stalled, not link lost), no peer is left waiting, and
// the saves already on disk are untouched. Both shapes: a fault only the local peer sees (an asymmetric one) and a refusal
// every peer computes at the same tick. Mixed worker counts inside one run; no digests compared across runs.
void session_failure_reaches_every_peer(const std::array<std::size_t, 2> workers, const bool everyone_computes_it) {
    const std::string label = std::string(everyone_computes_it ? "shared" : "local") + " fault, workers "
        + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-9636-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::filesystem::create_directories(directory);
    const std::string last_save = "the last agreed save, untouched";
    { std::ofstream(directory / "last.eawrsave", std::ios::binary) << last_save; }
    Pair pair(versus_setup(), workers, LiveGameSession::Pacing::driven, 3000, 0);
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        pair.start(peer, [&, peer](LiveGameSession::Options& options) {
            options.saves.directory = directory.string();
            options.command_source = [&, peer](const std::uint64_t tick) {
                std::vector<galactic::GameCommand> commands;
                // An engine source may not issue for a human seat: the step refuses it, on the peers that run this.
                if (tick == 12 && (everyone_computes_it || peer == 0))
                    commands.push_back({{tick, pair.humans[0], 9000}, galactic::DebugSetPlanetOwner{pair.setup.planets[5].id, 3}});
                return commands;
            };
        });
    }
    for (auto& live : pair.lives) live->advance_to(60);
    expect(until([&] { return pair.lives[0]->failure() && pair.lives[1]->failure(); }, 20s),
        label + "every peer's session ends instead of one waiting for a peer that is gone");
    std::optional<std::string> code;
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        const auto failure = pair.lives[peer]->failure();
        const auto view = pair.matches[peer]->view();
        expect(failure && failure->code == net::session_errors::admission,
            label + "peer " + std::to_string(peer) + " ends with the fault's own code, not a connection loss: "
            + (failure ? failure->code + " " + failure->message : std::string("none")));
        expect(view.phase == viewer::GalacticLanPhase::ended && view.reason == viewer::GalacticLanReason::failed
            && view.diagnostic_code == net::session_errors::admission,
            label + "peer " + std::to_string(peer) + " shows the failed match with the code");
        if (failure) { if (code) expect(*code == failure->code, label + "both peers show the same code"); code = failure->code; }
    }
    // The ended match writes nothing: the save that was there is the save that stays.
    for (net::PeerIndex peer = 0; peer < 2; ++peer) {
        eawr::platform::LiveSaveRequest request; request.seat = pair.humans[peer]; request.name = "after";
        const auto token = pair.lives[peer]->request_save(request);
        const auto outcomes = pair.lives[peer]->save_outcomes();
        const auto row = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& item) { return item.token == token; });
        expect(row == outcomes.end() || row->phase == eawr::platform::LiveSavePhase::rejected,
            label + "no save is taken from a failed match");
    }
    for (auto& live : pair.lives) live->stop();
    expect(!std::filesystem::exists(directory / "after.eawrsave"), label + "no save file was written after the failure");
    std::ifstream input(directory / "last.eawrsave", std::ios::binary);
    const std::string kept{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    expect(kept == last_save, label + "the last save is intact");
}

// #8889: the three-human fixture with the departure fallback every real lobby configures (a seat that leaves goes to AI control).
galactic::GalacticSetup three_human_departure_setup() {
    auto setup = multiplayer_child_setup(4, 3); galactic_test::mark_multiplayer(setup);
    setup.seat_control.emplace();
    for (std::uint32_t player = 1; player <= 3; ++player) setup.seat_control->teams.push_back({player, {player}, false});
    for (std::uint32_t player = 1; player <= 4; ++player)
        setup.seat_control->controllers.push_back({player,
            player <= 3 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    return setup;
}

// #8889: the host leaves on purpose. Three real sessions on 1/4/8 workers in ONE run (no digests compared across runs). The
// host submits SeatLeave (what the viewer does on Quit, the window close and the leave button), waits for its batch to be sent
// and stops; its transport closes. Both survivors record the host's departure as a deliberate leave (departed_quit, not
// departed_lost), the host seat passes to its configured control on both, they keep running, and their executed ticks hash equal.
void host_leave_is_a_quit_for_the_others() {
    const std::string label = "host leave, workers 1/4/8: ";
    auto setup = three_human_departure_setup();
    Peers peers(setup, {1, 4, 8}, [](viewer::GalacticLanOptions& options, net::PeerIndex) {
        options.completeness_timeout_ms = 20'000; // a timeout path would be far too slow for this test to pass by accident
    });
    for (net::PeerIndex peer = 0; peer < 3; ++peer) peers.start(peer);
    expect(peers.run_to(30), label + "three peers run");
    expect(!peers.lives[0]->leave_settled(), label + "before a leave is submitted, nothing has been sent");
    const auto began = std::chrono::steady_clock::now();
    peers.order(0, galactic::SeatLeave{});
    for (auto& live : peers.lives) live->advance_to(80);
    expect(until([&] { return peers.lives[0]->leave_settled(); }, 15s), label + "the host's SeatLeave is sealed and sent");
    peers.lives[0]->stop();
    { const std::lock_guard lock(peers.pipes.mutex); peers.pipes.open_[0] = false; }
    const auto quit_seen = [&](const net::PeerIndex peer) {
        const auto view = peers.matches[peer]->view();
        return std::find(view.departed_quit.begin(), view.departed_quit.end(), peers.humans[0]) != view.departed_quit.end();
    };
    expect(until([&] { return quit_seen(1) && quit_seen(2); }, 20s), label + "both survivors record the host's departure as a deliberate leave");
    for (const net::PeerIndex peer : {1U, 2U}) {
        const auto view = peers.matches[peer]->view();
        if (view.phase == viewer::GalacticLanPhase::ended || peers.lives[peer]->failure())
            std::cerr << label << "peer " << peer << " ended: reason " << static_cast<int>(view.reason) << " code " << view.diagnostic_code
                      << " message " << view.message << "\n";
    }
    expect(std::chrono::steady_clock::now() - began < 20s, label + "inside the 20 s completeness timeout: no timeout was waited out");
    for (const net::PeerIndex peer : {1U, 2U}) {
        const auto view = peers.matches[peer]->view();
        expect(view.departed_lost.empty(), label + "peer " + std::to_string(peer) + " records no lost connection");
        expect(view.phase != viewer::GalacticLanPhase::ended && !peers.lives[peer]->failure(),
            label + "peer " + std::to_string(peer) + " keeps playing");
    }
    for (auto& live : peers.lives) live->advance_to(200);
    expect(peers.lives[1]->wait_for(200, 60s) && peers.lives[2]->wait_for(200, 60s), label + "the survivors carry on without the host");
    std::uint32_t host_player = 0;
    for (const auto& seat : setup.seats) if (seat.seat_id == peers.humans[0]) host_player = seat.player;
    for (const net::PeerIndex peer : {1U, 2U}) {
        const auto frame = peers.lives[peer]->frame();
        expect(frame.latest->seat_control() && frame.latest->seat_control()->control.controllers[host_player - 1].kind == galactic::FactionControl::ai,
            label + "the host's faction is under its configured control on peer " + std::to_string(peer));
    }
    peers.lives[1]->stop(); peers.lives[2]->stop();
    const auto first = peers.lives[1]->tick_hashes(), second = peers.lives[2]->tick_hashes();
    const auto common = std::min(first.size(), second.size());
    expect(common > 100, label + "both survivors executed ticks past the departure");
    bool equal = true;
    for (std::size_t tick = 0; tick + 1 < common; ++tick) equal = equal && first[tick] == second[tick];
    expect(equal, label + "the survivors' executed ticks hash equal (peers on 4 and 8 workers)");
    // #8972: the leaving host ran on one worker; every tick it executed must match the survivors' too.
    const auto left = peers.lives[0]->tick_hashes();
    const auto shared = std::min(left.size(), first.size());
    expect(shared >= 30, label + "the host executed the ticks before its departure");
    bool host_equal = true;
    for (std::size_t tick = 0; tick < shared; ++tick) host_equal = host_equal && left[tick] == first[tick];
    expect(host_equal, label + "the host's executed ticks hash equal the survivors' (1 worker against 4)");
}

// #8889: a client leaves while the room is waiting on a host that was lost without a SeatLeave (its links just died). The wait
// (a departure vote, a timeout) must not gate the leave: the client's leave is sent or the bound passes (the viewer's 750 ms),
// then the session stops, all well inside a few seconds, and the other client stops in a bounded time too.
void client_leave_is_not_gated_by_a_lost_host_wait() {
    const std::string label = "client leave during a lost-host wait, workers 1/4/8: ";
    auto setup = three_human_departure_setup();
    Peers peers(setup, {1, 4, 8}, [](viewer::GalacticLanOptions& options, net::PeerIndex) {
        options.completeness_timeout_ms = 20'000; // the room would wait this long for the lost host
    });
    for (net::PeerIndex peer = 0; peer < 3; ++peer) peers.start(peer);
    expect(peers.run_to(30), label + "three peers run");
    { const std::lock_guard lock(peers.pipes.mutex); peers.pipes.open_[0] = false; } // the host is lost: no SeatLeave, links dead
    for (auto& live : peers.lives) live->advance_to(300);
    std::this_thread::sleep_for(500ms); // the others are now in the wait for the lost host
    const auto began = std::chrono::steady_clock::now();
    peers.order(2, galactic::SeatLeave{});
    // The viewer's close: wait for the send for at most 750 ms, then stop. Whatever the room waits for must not hold this.
    while (!peers.lives[2]->leave_settled() && std::chrono::steady_clock::now() - began < 750ms) std::this_thread::sleep_for(5ms);
    peers.lives[2]->stop();
    expect(std::chrono::steady_clock::now() - began < 3s, label + "the leave and the stop take well under 3 s while the room waits");
    const auto stopping = std::chrono::steady_clock::now();
    peers.lives[1]->stop();
    expect(std::chrono::steady_clock::now() - stopping < 10s, label + "the remaining client stops in a bounded time");
}

// #8807 parts 1 and 2 at the live-session layer: a driver whose match ended settles every save still waiting for a barrier
// (the player's click is not left pending), a lost connection leaves a local save of the last agreed state that loads, a
// save given up on by the player (cancel) frees the next one, and stopping the session takes a bounded time.
class EndedMatchDriver final : public eawr::platform::LiveGameStepDriver {
public:
    std::atomic_bool ended{false}, lost_connection{true};
    [[nodiscard]] bool may_save(eawr::sim::SeatId) const noexcept override { return !ended.load(); }
    [[nodiscard]] bool saves_closed() const noexcept override { return ended.load(); }
    [[nodiscard]] bool local_save_open() const noexcept override { return ended.load() && lost_connection.load(); }
    // A stalled barrier: a save request is taken and never answered.
    eawr::core::Result<std::optional<eawr::campaign::GameTick>> step(
        eawr::platform::LiveGameStepContext& context, std::span<const eawr::platform::LiveGameOrder>, std::uint64_t) override {
        using Result = eawr::core::Result<std::optional<eawr::campaign::GameTick>>;
        if (!context.advance_allowed || ended.load()) return Result::success({});
        auto tick = context.game.step(context.executor);
        if (!tick) return Result::failure(tick.error());
        return Result::success(std::move(tick).value());
    }
};

void ended_match_settles_saves_and_saves_locally(const std::size_t workers) {
    const std::string label = "ended match, workers " + std::to_string(workers) + ": ";
    const auto setup = policy_setup();
    const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-ended-save-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    struct RemoveAtExit {
        std::filesystem::path path;
        ~RemoveAtExit() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } remove_directory{directory};
    std::filesystem::create_directories(directory);
    auto driver = std::make_shared<EndedMatchDriver>();
    LiveGameSession::Options options; options.workers = workers; options.pacing = LiveGameSession::Pacing::driven;
    options.step_driver = driver; options.saves.directory = directory.string();
    eawr::platform::LiveSaveCampaignSource campaign; campaign.campaign = "Room"; campaign.multiplayer = true;
    for (const auto& player : setup.players) campaign.factions.push_back({player.player_id, "Side " + std::to_string(player.player_id)});
    options.saves.campaign = campaign;
    auto live = require(LiveGameSession::start(setup, std::move(options)));
    live->advance_to(12);
    expect(live->wait_for(12, 10s), label + "the session runs");
    eawr::platform::LiveSaveRequest request; request.seat = human_seats(setup).front(); request.name = "stalled";
    const auto outcome_of = [&](const std::uint64_t token) {
        for (const auto& row : live->save_outcomes()) if (row.token == token) return row;
        throw std::runtime_error("unknown save token");
    };
    // A save the player gives up on is failed and frees the next one.
    const auto given_up = live->request_save(request);
    expect(outcome_of(given_up).phase == eawr::platform::LiveSavePhase::requested,
        label + "a barrier that never answers leaves the save requested");
    expect(live->cancel_save(given_up, "Save failed: the other players did not answer in time."),
        label + "the waiting save can be given up");
    expect(outcome_of(given_up).phase == eawr::platform::LiveSavePhase::failed && !live->cancel_save(given_up, "again"),
        label + "a given-up save is failed, once");
    // A save still waiting when the match ends settles as rejected, not requested for ever.
    const auto waiting = live->request_save(request);
    expect(outcome_of(waiting).phase == eawr::platform::LiveSavePhase::requested, label + "the next save waits for a barrier");
    driver->ended = true;
    expect(live->wait_save(waiting, 10s) && outcome_of(waiting).phase == eawr::platform::LiveSavePhase::rejected,
        label + "the match ending settles the waiting save");
    // A lost connection: the last agreed state is written locally, marked as a continuation, and it loads.
    const std::uint64_t tick = 12; // #8954: the tick the match ended at, not what the session says afterwards
    request.name = "survivor";
    const auto local = live->request_save(request);
    expect(local != 0 && live->wait_save(local, 10s), label + "the local save settles");
    const auto saved = outcome_of(local);
    expect(saved.phase == eawr::platform::LiveSavePhase::completed && saved.local_continuation && saved.completed_tick == tick,
        label + "an ended match writes a local save of its last agreed tick, marked as a continuation");
    // #8876: the file itself says so, and stays a multiplayer save (a room loads it, the single-player list does not show it).
    const auto listed = require(eawr::platform::read_save_slot(directory.string(), "survivor"));
    expect(listed.campaign && listed.campaign->this_pc_only && listed.campaign->multiplayer,
        label + "the saved file is marked as a save of this PC only");
    {
        std::ifstream input(directory / "survivor.eawrsave", std::ios::binary);
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
        expect(!bytes.empty(), label + "the local save file exists");
        if (!bytes.empty()) {
            const eawr::platform::ThreadWorkerAdapter executor(1);
            eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none;
            auto restored = require(eawr::checkpoint::load_game_checkpoint(bytes, eawr::checkpoint::game_identities(setup), load, executor));
            expect(restored.session.completed_tick() == tick, label + "the local save loads at the last agreed tick");
        }
    }
    // Another end (a diverged state) offers no local save.
    driver->lost_connection = false;
    request.name = "diverged";
    const auto refused = live->request_save(request);
    expect(outcome_of(refused).phase == eawr::platform::LiveSavePhase::rejected && !outcome_of(refused).local_continuation,
        label + "an ended match that diverged does not write a save");
    const auto stopping = std::chrono::steady_clock::now();
    live->stop();
    expect(std::chrono::steady_clock::now() - stopping < 10s, label + "stopping the session takes a bounded time");
}

void default_hash_window_contracts() {
    expect(viewer::GalacticLanOptions{}.exchange_every == 150, "GC driver uses the shared five-second cadence");
    expect(viewer::GalacticLanOptions{}.deferred_compare == net::default_deferred_compare && net::default_deferred_compare,
        "GC driver takes the shared asynchronous desync default");
    // The shared default (asynchronous) and the explicit barrier both keep the recovery contract.
    for (const bool deferred : {net::default_deferred_compare, false}) for (const auto workers : {1U, 8U}) {
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, false,
            net::default_hash_exchange_every, deferred);
        rig.run(75);
        rig.pipes.open_[2] = false; rig.run(149, false); rig.pipes.open_[2] = true;
        expect(rig.recover(0, 700) == net::GalacticRecoveryRefusal::none,
            "departure and checkpoint recovery inside the larger hash window succeed");
        rig.run(310);
        expect(rig.publications[2] == 1, "returning GC owner is published once");
        for (const auto& game : rig.games)
            expect(game->state_sha256() == rig.games.front()->state_sha256(),
                "recovered GC peers agree beyond the next 150-tick exchange");
    }
}

// Of two players only a departed guest is served: the drop comes first, then the return this fixture is about.
void depart_the_guest_of_two(RecoveryPeers& rig) {
    rig.pipes.open_[1] = false; rig.run(rig.games[0]->completed_tick() + 40, false); rig.pipes.open_[1] = true;
    expect(!rig.games[0]->galaxy().seats()[1].active, "the guest departed before it asks to return");
}

void recovery_release_interleaving_contracts() {
    for (const auto count : {2U, 3U}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        RecoveryPeers rig(count, workers); rig.run(20);
        if (count == 2) depart_the_guest_of_two(rig);
        const auto target = count - 1;
        rig.pipes.trace = true;
        const auto delayed = rig.pipes.defer(0, target, net::GalacticRecoveryStage::release);
        // Three players: the returner is the diverged one of a desync and asks by itself. What it sealed past the frozen tick is known, so
        // the survivors go on before its release. Two players: the guest has departed and asks to come back.
        std::optional<std::future<net::GalacticRecoveryRefusal>> result;
        if (count == 3) require(rig.games[target]->submit({{20, {1}, 999}, galactic::DebugSetPlanetOwner{rig.setup.planets.front().id, 3}}));
        else result = rig.matches[target]->request_recovery(0);
        for (unsigned round = 0; round < 10'000 && !rig.pipes.held[delayed].blocked; ++round) {
            // The host of two plays on to the tick of the fresh base and to the fence.
            for (net::PeerIndex peer = 0; peer < count; ++peer)
                rig.step(peer, count == 3 ? rig.games[peer]->completed_tick() < 60 : peer == 0 && rig.games[0]->completed_tick() < 600);
            std::this_thread::sleep_for(1ms);
        }
        if (!rig.pipes.held[delayed].blocked) throw std::runtime_error("release interleaving never reached its held release");
        const auto boundary = rig.games[target]->completed_tick();
        const auto first_delivery = rig.pipes.delivered.size();
        for (unsigned round = 0; round < 64; ++round)
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, true);
        expect(rig.games[target]->completed_tick() == boundary && rig.publications[target] == 1,
            "published returner remains at its fence while only its source release is delayed");
        const auto& queued = rig.pipes.held[delayed].frames;
        expect(!queued.empty() && queued.front().frame.size() == 139
            && queued.front().frame[25] == static_cast<std::uint8_t>(net::GalacticRecoveryStage::release),
            "the delayed source pair keeps release ahead of its subsequent gameplay");
        if (count == 3) {
            const auto overtaking = std::count_if(rig.pipes.delivered.begin() + static_cast<std::ptrdiff_t>(first_delivery),
                rig.pipes.delivered.end(), [&](const auto& delivery) {
                    return delivery.from == 1 && delivery.to == target && delivery.kind == net::sealed_batch_kind
                        && delivery.tick >= boundary + net::SessionOptions{}.input_delay + 1;
                });
            expect(overtaking > 0, "a newly sealed survivor batch actually overtakes release on an independent pair");
        } else {
            // The returned guest has sealed nothing yet, so the host has no tick to run and nothing new to seal before the release arrives.
            expect(rig.games[0]->completed_tick() == boundary && std::none_of(queued.begin(), queued.end(), [](const auto& frame) {
                return !frame.frame.empty() && frame.frame.front() == net::sealed_batch_kind;
            }), "the host of two waits at the fence for its returned guest (tick " + std::to_string(rig.games[0]->completed_tick()) + " of " + std::to_string(boundary) + ")");
        }
        rig.pipes.release(delayed);
        rig.run(boundary + 40);
        if (result) expect(result->wait_for(0ms) == std::future_status::ready && result->get() == net::GalacticRecoveryRefusal::none,
            "delayed release completes its recovery transaction");
        for (net::PeerIndex peer = 0; peer < count; ++peer)
            expect(rig.games[peer]->state_sha256() == rig.games.front()->state_sha256() && rig.rejected[peer].empty(),
                "overtaking new-core input is retained and all peers reach the same N+k hash");
    }
}

void recovery_voted_refusal_interleaving_contracts() {
    for (const auto count : {2U, 3U}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        // The target expires first. A shared short deadline would expire the
        // survivor before it polls the target's refusal, missing the schedule.
        RecoveryPeers rig(count, workers, 8U * 1024U * 1024U, 10'000, true, std::uint64_t{1500}); rig.run(20);
        const auto target = count - 1;
        if (count == 2) depart_the_guest_of_two(rig);
        else { rig.pipes.open_[target] = false; rig.run(60, false); rig.pipes.open_[target] = true; }
        rig.pipes.trace = true;
        std::vector<std::size_t> delayed;
        for (net::PeerIndex peer = 1; peer < count; ++peer)
            delayed.push_back(rig.pipes.defer(0, peer, net::GalacticRecoveryStage::commit));
        auto result = rig.matches[target]->request_recovery(0);
        const auto all_commits_held = [&] {
            return std::all_of(delayed.begin(), delayed.end(), [&](auto index) { return rig.pipes.held[index].blocked; });
        };
        for (unsigned round = 0; round < 10'000 && !all_commits_held(); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer)
                rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 400);
            std::this_thread::sleep_for(1ms);
        }
        if (!all_commits_held()) throw std::runtime_error("vote/refusal interleaving never reached committed source");
        const auto target_old_tick = rig.games[target]->completed_tick();
        const auto survivor_old_tick = rig.games[1]->completed_tick();
        for (unsigned round = 0; round < 3000 && result.wait_for(0ms) != std::future_status::ready; ++round)
            rig.step(target, true);
        expect(result.wait_for(0ms) == std::future_status::ready
            && result.get() == net::GalacticRecoveryRefusal::stale_barrier,
            "voted returner times out before receiving the source commit and quarantines");
        expect(rig.games[target]->completed_tick() == target_old_tick && rig.publications[target] == 0,
            "a voted returner never reopens its obsolete owner on timeout");
        if (count == 3) {
            for (unsigned round = 0; round < 64; ++round) rig.step(1, true);
            const auto refusals = std::count_if(rig.pipes.delivered.begin(), rig.pipes.delivered.end(), [&](const auto& delivery) {
                return delivery.from == target && delivery.to == 1 && delivery.kind == net::gc_recovery_refusal_kind;
            });
            std::cout << "voted-refusal interleaving peers=" << count << " workers=" << workers
                << " delivered=" << refusals << " old_tick=" << survivor_old_tick
                << " held_tick=" << rig.games[1]->completed_tick() << '\n';
            expect(refusals > 0 && rig.pipes.held[delayed.front()].blocked,
                "target refusal actually reaches the voted survivor before its delayed source commit");
            expect(rig.games[1]->completed_tick() == survivor_old_tick && rig.publications[1] == 0
                && rig.matches[1]->view().reason != viewer::GalacticLanReason::local_left,
                "uncertain voted survivor holds its fence instead of advancing the previous membership");
        }
        for (const auto index : delayed) rig.pipes.release(index);
        for (unsigned round = 0; round < 16; ++round)
            for (net::PeerIndex peer = 1; peer < count; ++peer) rig.step(peer, true);
        expect(rig.games[target]->completed_tick() == target_old_tick,
            "a delayed commit cannot restart a quarantined old owner");
        const auto source_goal = rig.games.front()->completed_tick() + 30;
        rig.run(source_goal, false);
        expect(rig.games.front()->completed_tick() == source_goal,
            "committed survivors continue through ordinary departure of the quarantined target");
        if (count == 3) expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256(),
            "source and held-then-committed survivor retain equal hashes after the target departs");
    }
}

// #6174: a refusal that names no reason (byte 0) reaches a source that has committed the return. The notice reads as malformed,
// never as "none".
void recovery_refusal_without_a_reason_contracts() {
    RecoveryPeers rig(3, 1, 8U * 1024U * 1024U, 10'000); rig.run(20);
    const net::PeerIndex target = 2;
    rig.pipes.open_[target] = false; rig.run(60, false); rig.pipes.open_[target] = true;
    const std::array commits{rig.pipes.defer(0, 1, net::GalacticRecoveryStage::commit), rig.pipes.defer(0, 2, net::GalacticRecoveryStage::commit)};
    auto result = rig.matches[target]->request_recovery(0);
    const auto committed = [&] { return rig.pipes.held[commits[0]].blocked && rig.pipes.held[commits[1]].blocked; };
    for (unsigned round = 0; round < 10'000 && !committed(); ++round) {
        for (net::PeerIndex peer = 0; peer < 3; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 400);
        std::this_thread::sleep_for(1ms);
    }
    if (!committed()) throw std::runtime_error("the source never committed the return");
    const auto control = require(net::decode_galactic_recovery_control(rig.pipes.held[commits[0]].frames.front().frame));
    std::vector<std::uint8_t> refusal{net::gc_recovery_refusal_kind};
    for (unsigned i = 0; i < 8; ++i) refusal.push_back(static_cast<std::uint8_t>(control.transfer_epoch >> (8U * i)));
    refusal.push_back(static_cast<std::uint8_t>(net::GalacticRecoveryRefusal::none));
    for (unsigned i = 0; i < 4; ++i) refusal.push_back(static_cast<std::uint8_t>(control.target >> (8U * i)));
    refusal.push_back(0);
    {
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.inbox_[0].push_back({target, std::move(refusal)});
    }
    rig.step(0, false);
    expect(rig.matches[0]->view().recovery_refusal == "malformed_catchup",
        "a refusal without a reason reads as malformed, not '" + rig.matches[0]->view().recovery_refusal + "'");
}

// Adaptive input delay for online co-op (PR 2): a recovery after an agreed delay change rebuilds the core at the delay in force
// (the frontier carries it), so the returning peer, the survivors and the new core stay in lockstep.
// Two players: two_player_adaptive_delay.
void adaptive_coop_recovery_across_a_delay_change() {
    for (const auto peers : {3U}) for (const auto workers : {1U, 8U}) {
        RecoveryPeers rig(peers, workers, 8U * 1024U * 1024U, 30'000, true, {}, true);
        rig.run(130); // the host proposes at the first policy tick; the change is agreed and applied well before here
        const auto changes = std::count_if(rig.logs.begin(), rig.logs.end(), [](const std::string& line) {
            return line.find("event=input-delay-change") != std::string::npos; });
        expect(changes >= static_cast<std::ptrdiff_t>(peers), "every peer logs the agreed delay change before the recovery (" + std::to_string(changes) + ")");
        for (unsigned stall = 0; stall < 12; ++stall)
            for (std::uint32_t peer = 0; peer + 1 < peers; ++peer) rig.step(peer, true);
        const auto before = rig.logs.size();
        expect(rig.recover(0, 220) == net::GalacticRecoveryRefusal::none,
            "recovery after an agreed delay change publishes on " + std::to_string(peers) + " peers and " + std::to_string(workers) + " workers");
        rig.run(260);
        for (const auto& game : rig.games) expect(game->state_sha256() == rig.games.front()->state_sha256(),
            "adaptive co-op peers converge after a recovery across a delay change");
        // The rebuilt core runs at the delay in force: no later line reports it falling back to the offered delay.
        for (std::size_t line = before; line < rig.logs.size(); ++line)
            expect(rig.logs[line].find("event=input-delay-change") == std::string::npos,
                "the recovered core keeps the agreed delay: " + rig.logs[line]);
    }
}

// #10791: the joiner leaves while the host is still agreeing an input-delay change with it: right after the start (the owner's
// report) and during a battle later on. The departure used to wait for the joiner's vote and the vote for the departed joiner,
// so the host stood still until the vote expired (EAWR-NET-0903). The host goes on and the joiner's faction goes to the AI.
void adaptive_leave_before_the_vote(const std::array<std::size_t, 2> workers, const bool in_battle) {
    const std::string label = std::string("#10791 leave before the vote") + (in_battle ? " in a battle" : " at the start")
        + ", workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
    auto initial = in_battle ? multiplayer_child_setup(3) : policy_setup();
    if (in_battle) {
        initial.seat_control.emplace();
        initial.seat_control->teams = {{1, {1}, false}, {2, {2}, false}};
        for (const auto& player : initial.players)
            initial.seat_control->controllers.push_back({player.player_id,
                player.player_id <= 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
    }
    std::atomic<std::uint64_t> rtt{330};
    Pair pair(initial, workers, LiveGameSession::Pacing::driven, 3000, 0, net::max_session_ticks, net::GalacticClockPolicy::limited,
        [&rtt](viewer::GalacticLanOptions& options, net::PeerIndex) {
            options.adaptive_timing = true;
            options.adaptive_rtt_ms = [&rtt](net::PeerIndex) { return std::optional<std::uint64_t>{rtt.load()}; };
            options.completeness_timeout_ms = 5000;
        });
    // At the start the very first proposal (tick 8) goes unanswered; in a battle the link first turns slow later on.
    const auto lose_votes = [&pair] {
        const std::lock_guard lock(pair.pipes.mutex);
        pair.pipes.drop_timing_vote_from = 1;
    };
    if (!in_battle) lose_votes();
    if (in_battle) {
        const auto services = child_services(initial, false, true, 450, true);
        const auto configure = [services](auto& options) { options.services = services; };
        pair.start(0, configure); pair.start(1, configure);
    } else {
        pair.start(0); pair.start(1);
    }
    std::uint64_t left_at = 11;
    if (in_battle) {
        expect(pair.run_to(10), label + "the vote is reached");
        const auto pending = pair.lives[1]->frame().pending_conflict;
        expect(bool(pending), label + "both humans are asked");
        if (!pending) return;
        const auto conflict = pending->conflict.id;
        pair.order(1, galactic::BattleChoice{conflict, true});
        expect(pair.run_to(20) && pair.lives[1]->frame().battle, label + "Fight opens the battle");
        for (const std::uint32_t peer : {0U, 1U}) pair.order(peer, galactic::BattleViewReady{conflict});
        expect(pair.run_to(80), label + "the battle runs with both players");
        lose_votes();
        rtt = 2000;
        left_at = 100;
    }
    expect(pair.run_to(left_at), label + "both peers run up to the leave");
    expect(until([&pair] {
        const std::lock_guard lock(pair.pipes.mutex);
        return pair.pipes.dropped_timing_votes > 0;
    }, 10s), label + "a delay change was waiting for the joiner's vote");
    pair.lives[1]->stop();
    {
        const std::lock_guard lock(pair.pipes.mutex);
        pair.pipes.open_[1] = false;
    }
    const auto until_tick = left_at + 200;
    pair.lives[0]->advance_to(until_tick);
    const bool reached = pair.lives[0]->wait_for(until_tick, 30s);
    expect(reached && !pair.lives[0]->failure(), label + "the host goes on alone"
        + (pair.lives[0]->failure() ? ": " + pair.lives[0]->failure()->message : std::string()));
    if (!reached || pair.lives[0]->failure()) return;
    expect(pair.matches[0]->view().phase == viewer::GalacticLanPhase::departed, label + "the leave is agreed");
    const auto frame = pair.lives[0]->frame();
    expect(frame.latest && frame.latest->seat_control()
        && frame.latest->seat_control()->control.controllers[1].kind == galactic::FactionControl::ai,
        label + "the joiner's faction is AI-controlled");
    if (in_battle) expect(frame.battle && frame.battle->completed_tick() > 20, label + "the battle runs on");
}

// Proposals are rare: a stable link proposes once (to leave the offered delay), then stays on the agreed delay.
void adaptive_coop_proposals_are_rare() {
    std::mutex log_mutex;
    std::vector<std::string> lines;
    Pair pair(versus_setup(), {2, 2}, LiveGameSession::Pacing::driven, 3000, 2, net::max_session_ticks,
        net::GalacticClockPolicy::limited, [&](viewer::GalacticLanOptions& options, const net::PeerIndex peer) {
            options.adaptive_timing = true;
            options.adaptive_rtt_ms = [](net::PeerIndex) { return std::optional<std::uint64_t>{330}; };
            if (peer == 0) options.diagnostic_sink = [&](const std::string_view line) {
                const std::lock_guard lock(log_mutex); lines.emplace_back(line);
            };
        });
    expect(pair.run_to(700), "an adaptive co-op pair runs 700 ticks");
    const std::lock_guard lock(log_mutex);
    const auto count = [&](const char* event) {
        return std::count_if(lines.begin(), lines.end(), [&](const std::string& line) { return line.find(event) != std::string::npos; });
    };
    expect(count("event=timing-mode") == 1 && count("reason=adaptive") >= 1, "the timing mode is logged once, as adaptive");
    expect(count("event=input-delay-change") == 1, "a stable link changes the delay once, not at every policy tick ("
        + std::to_string(count("event=input-delay-change")) + ")");
}

// A save that hits a pending delay proposal is retried automatically and completes: the player sees no error. The short
// case (330 ms: delay 8, the agreement spans about 37 ticks) and the long one (2640 ms: delay 64, about 260 ticks) both
// finish; the retry waits for the agreement to settle instead of spending a fixed number of tries on its ticks.
void adaptive_coop_save_retries_over_a_proposal() {
    struct Case { std::uint64_t rtt, earliest, until; };
    for (const auto& row : {Case{330, 44, 160}, Case{2640, 264, 760}}) {
        auto setup = versus_setup();
        const auto rtt = row.rtt;
        std::vector<std::string> refusals;
        Pair pair(setup, {1, 1}, LiveGameSession::Pacing::driven, 3000, 0, net::max_session_ticks,
            net::GalacticClockPolicy::limited, [&](viewer::GalacticLanOptions& options, const net::PeerIndex peer) {
                if (peer == 0) options.diagnostic_sink = [&](const std::string_view line) {
                    if (line.starts_with(eawr::platform::save_log::refused)) refusals.emplace_back(line);
                };
                options.adaptive_timing = true;
                options.adaptive_rtt_ms = [rtt](net::PeerIndex) { return std::optional<std::uint64_t>{rtt}; };
            });
        const auto directory = std::filesystem::temp_directory_path() / ("eawr-gc-adaptive-save-" + std::to_string(rtt) + "-"
            + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(directory);
        pair.start(0, [&](auto& options) { options.saves.directory = directory.string(); });
        pair.start(1, [&](auto& options) { options.saves.directory = (directory / "joiner").string(); });
        // The responsive campaign host proposes at tick 8; activation still waits for the agreed boundary.
        expect(pair.run_to(10), "the fixture reaches the proposal window");
        eawr::platform::LiveSaveRequest request; request.seat = pair.humans[0]; request.name = "inside-proposal";
        const auto token = pair.lives[0]->request_save(request);
        expect(token != 0, "the host admits the save");
        // A second request while the first is held for its retry is refused visibly (one save in flight at a time), never
        // admitted next to it: the held save cannot be replaced or lost.
        eawr::platform::LiveSaveRequest second = request; second.name = "second-inside-proposal";
        const auto second_token = pair.lives[0]->request_save(second);
        expect(pair.run_to(row.until), "both peers continue while the save retries");
        expect(pair.lives[0]->wait_save(token, 10s), "the retried save settles");
        const auto outcomes = pair.lives[0]->save_outcomes();
        const auto first_outcome = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& row_) { return row_.token == token; });
        const auto second_outcome = std::find_if(outcomes.begin(), outcomes.end(), [&](const auto& row_) { return row_.token == second_token; });
        expect(first_outcome != outcomes.end() && first_outcome->phase == eawr::platform::LiveSavePhase::completed && !first_outcome->diagnostic,
            "a save that overlapped a pending proposal completes without any error (rtt " + std::to_string(rtt) + ")");
        expect(second_outcome != outcomes.end() && second_outcome->phase == eawr::platform::LiveSavePhase::rejected && second_outcome->diagnostic,
            "a second save during the held retry is refused with a visible reason, not silently queued behind it");
        expect(std::none_of(outcomes.begin(), outcomes.end(), [](const auto& row_) {
            return row_.phase == eawr::platform::LiveSavePhase::requested; }), "no save request is left pending");
        expect(first_outcome != outcomes.end() && first_outcome->completed_tick > row.earliest, "it was taken after the agreement completed, not inside it");
        expect(std::filesystem::exists(directory / "inside-proposal.eawrsave"), "the player file exists");
        expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), "the retried save keeps both peers equal");
        for (auto& live : pair.lives) live->stop();
        expect(!refusals.empty() && refusals.front().find(" requester=" + std::to_string(request.seat.value)
            + " file=\"inside-proposal.eawrsave\" ") != std::string::npos,
            "a barrier refused on the trigger tick names the original requester and file before retry");
        std::filesystem::remove_all(directory);
    }
}

void deferred_gc_recovery_contracts() {
    for (const auto peers : {2U, 3U}) {
        RecoveryPeers rig(peers, 2, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, true);
        rig.run(20);
        net::GalacticAdapterOptions query_options; query_options.clock_policy = net::GalacticClockPolicy::limited;
        net::GalacticSessionAdapter query(*rig.games[0], *rig.pools[0], query_options);
        const auto state_before = rig.games[0]->state_sha256();
        const auto encoding = query.canonical_state(); const auto hash = query.state_hash();
        expect(query.canonical_state() == encoding && query.state_hash() == hash && rig.games[0]->state_sha256() == state_before,
            "GC exchange queries preserve canonical simulation state");
        const auto outlier = peers - 1;
        require(rig.games[outlier]->submit({{20, {1}, 999}, galactic::DebugSetPlanetOwner{rig.setup.planets.front().id, 3}}));
        std::optional<std::uint64_t> publication_tick;
        for (unsigned round = 0; round < 20'000; ++round) {
            for (std::uint32_t peer = 0; peer < peers; ++peer) rig.step(peer, rig.games[peer]->completed_tick() < 60);
            if (rig.publications[outlier] && !publication_tick) publication_tick = rig.games[outlier]->completed_tick();
            if (peers == 2 && std::all_of(rig.games.begin(), rig.games.end(), [](const auto& game) { return game->completed_tick() == 33; })) break;
            if (publication_tick && std::all_of(rig.games.begin(), rig.games.end(), [](const auto& game) { return game->completed_tick() == 60; })) break;
            if (peers == 3) std::this_thread::sleep_for(1ms);
        }
        if (peers == 2) {
            expect(!publication_tick && rig.games[0]->completed_tick() == 33 && rig.games[1]->completed_tick() == 33,
                "two-peer GC keeps divergence frozen at N+K without majority recovery");
        } else {
            expect(publication_tick == 33 && rig.publications[outlier] == 1, "GC minority recovery fence must be frozen tick N+K");
            expect(rig.games[0]->completed_tick() == 60 && rig.games[0]->state_sha256() == rig.games[2]->state_sha256(),
                "deferred GC recovery did not resume with equal hashes");
        }
    }
}

// Hot join PR A: the dropped player's Rejoin entry. The returner loses its links, notices (its own match ends as a lost connection
// and listens), offers Rejoin, and the press brings it back through the real recovery messages on 1/2/4/8 workers.
void rejoin_entry_contracts() {
    using Stage = viewer::GalacticLanRejoinStage;
    // Every link of the dropped peer goes down in both directions (open_ alone only stops what is sent TO the peer).
    const auto link = [](RecoveryPeers& rig, const std::uint32_t dropped, const bool up) {
        const std::lock_guard lock(rig.pipes.mutex);
        for (std::uint32_t peer = 0; peer < rig.games.size(); ++peer)
            if (peer != dropped) rig.pipes.links_[dropped][peer] = rig.pipes.links_[peer][dropped] = up;
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 2'000); rig.run(20);
        link(rig, 2, false);
        for (unsigned round = 0; round < 40'000 && rig.matches[2]->view().phase != viewer::GalacticLanPhase::ended; ++round) {
            for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, peer == 2 || rig.games[peer]->completed_tick() < 60);
        }
        // The driver publishes the rejoin view on its next pass after the match failed.
        for (unsigned round = 0; round < 3; ++round) for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, false);
        const auto lost = rig.matches[2]->view();
        const std::string said = " [phase " + std::to_string(static_cast<int>(lost.phase)) + " reason " + std::to_string(static_cast<int>(lost.reason))
            + " offered " + std::to_string(lost.rejoin.offered) + " why '" + lost.rejoin.unavailable + "' stage " + std::to_string(static_cast<int>(lost.rejoin.stage))
            + " refusal '" + lost.recovery_refusal + "']";
        expect(lost.phase == viewer::GalacticLanPhase::ended && lost.reason == viewer::GalacticLanReason::link_lost,
            "the dropped player's match ends as a lost connection");
        expect(lost.rejoin.offered && lost.rejoin.unavailable.empty() && lost.rejoin.stage == Stage::none,
            "a lost connection of a three-player match offers Rejoin" + said);
        rig.run(60, false); // the two survivors agree the departure and play on
        expect(!rig.games.front()->galaxy().seats()[2].active, "the survivors applied the departure before the Rejoin");
        // Press while the links are still down: the match waits for them, bounded, and shows it.
        auto result = rig.matches[2]->request_rejoin();
        for (unsigned round = 0; round < 8; ++round) for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < 80);
        expect(rig.matches[2]->view().rejoin.stage == Stage::waiting && !rig.matches[2]->view().rejoin.offered,
            "a press with the links down waits for them and says so");
        expect(result.wait_for(0ms) == std::future_status::timeout, "the press has no result while it waits");
        link(rig, 2, true);
        std::set<Stage> seen;
        std::uint64_t fence = 0;
        // The survivors play on while the return is prepared (a retried attempt needs a later fence they can still reach); once the
        // returner is counted they play a little further and the equality is checked there.
        constexpr std::uint64_t open_ended = 1'000'000;
        std::uint64_t play_to = open_ended;
        std::vector<std::string> trace;
        std::array<std::string, 3> last_refusal;
        bool saved_mid_return = false;
        const auto dump = [&] {
            std::string text = " [";
            for (std::uint32_t peer = 0; peer < 3; ++peer) {
                const auto view = rig.matches[peer]->view();
                text += "peer " + std::to_string(peer) + " tick " + std::to_string(rig.games[peer]->completed_tick()) + " phase "
                    + std::to_string(static_cast<int>(view.phase)) + " reason " + std::to_string(static_cast<int>(view.reason)) + " '" + view.message + "' stage " + std::to_string(static_cast<int>(view.rejoin.stage))
                    + " synced " + std::to_string(view.rejoin.synced_count) + "@" + std::to_string(view.rejoin.synced_tick)
                    + " fence " + std::to_string(view.rejoin.fence_tick) + " refusal '" + view.recovery_refusal + "' pubs "
                    + std::to_string(rig.publications[peer]) + "; ";
            }
            text += "seen fence " + std::to_string(fence) + "; trace:";
            for (const auto& line : trace) text += " <" + line + ">";
            return text + "; last logs:" + [&] { std::string joined; for (std::size_t at = rig.logs.size() > 40 ? rig.logs.size() - 40 : 0; at < rig.logs.size(); ++at) joined += " | " + rig.logs[at]; return joined; }() + "]";
        };
        // The monitor's own outlier recovery may start the same return before the press is served; then the press answers busy
        // (an attempt already runs) and the progress screen shows that attempt. Either way the player is back in sync.
        // Until the returner counted its rejoin, the press has its answer (the incident's release) and the survivors play on past the fence.
        const auto settled = [&] {
            return play_to != open_ended && rig.matches[2]->view().rejoin.synced_count != 0 && result.wait_for(0ms) == std::future_status::ready
                && rig.games[0]->completed_tick() >= play_to && rig.games[1]->completed_tick() >= play_to && rig.games[2]->completed_tick() >= play_to;
        };
        for (std::uint64_t round = 0; round < 20'000 && !settled(); ++round) {
            // The returner only plays on once its rejoin is counted; until then it pumps the recovery without advancing.
            const bool returned = rig.matches[2]->view().rejoin.synced_count != 0;
            if (returned && play_to == open_ended) play_to = std::max(rig.games[0]->completed_tick(), rig.games[1]->completed_tick()) + 80;
            // A survivor's agreed save while the return is still being prepared refreshes the survivors' recovery base: the attempt goes
            // on, across that save (2 workers only).
            const auto live_stage = rig.matches[2]->view().rejoin.stage;
            const bool inject_save = workers == 2U && !saved_mid_return && !returned && live_stage != Stage::none && live_stage != Stage::waiting
                && rig.matches[2]->view().rejoin.fence_tick == 0;
            if (inject_save) saved_mid_return = true;
            const std::vector<LiveGameOrder> mid_save{LiveGameOrder{{2}, galactic::SaveRequest{1, false, false, false}, {}}};
            for (std::uint32_t peer = 0; peer < 3; ++peer)
                rig.step(peer, (peer != 2 || returned) && rig.games[peer]->completed_tick() < play_to,
                    inject_save && peer == 1 ? std::span<const LiveGameOrder>(mid_save) : std::span<const LiveGameOrder>{});
            const auto view = rig.matches[2]->view();
            seen.insert(view.rejoin.stage);
            if (view.rejoin.fence_tick) fence = view.rejoin.fence_tick;
            for (std::uint32_t peer = 0; peer < 3; ++peer) {
                const auto& refusal = rig.matches[peer]->view().recovery_refusal;
                if (refusal != last_refusal[peer] && trace.size() < 40) {
                    last_refusal[peer] = refusal;
                    trace.push_back("round " + std::to_string(round) + " peer " + std::to_string(peer) + " refusal '" + refusal + "' stage "
                        + std::to_string(static_cast<int>(view.rejoin.stage)) + " ticks " + std::to_string(rig.games[0]->completed_tick()) + "/"
                        + std::to_string(rig.games[1]->completed_tick()));
                }
            }
            std::this_thread::sleep_for(1ms);
        }
        expect(result.wait_for(0ms) == std::future_status::ready, "the Rejoin press has an answer once the player is back" + dump());
        const auto outcome = result.get();
        // The press answers with the attempt it started; a survivors' save during that attempt does not end it.
        expect(outcome == net::GalacticRecoveryRefusal::none || outcome == net::GalacticRecoveryRefusal::busy,
            std::string("the Rejoin press is served or finds the same attempt running: ") + std::string(net::galactic_recovery_reason(outcome)));
        for (unsigned drain = 0; drain < 4; ++drain) for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, false);
        expect(seen.contains(Stage::requesting) || seen.contains(Stage::receiving) || seen.contains(Stage::restoring),
            "the progress passes through the transfer");
        expect(seen.contains(Stage::catching_up), "the progress reaches the catch-up");
        const auto back = rig.matches[2]->view();
        expect(back.phase == viewer::GalacticLanPhase::running && !back.rejoin.offered && back.rejoin.stage == Stage::none
            && back.rejoin.synced_count == 1 && back.rejoin.synced_tick == fence && fence != 0,
            "back in sync: running, one rejoin counted at the agreed fence, no entry left" + dump());
        expect(rig.publications[2] == 1 && rig.publications[0] == 0 && rig.publications[1] == 0, "only the returner's game is replaced" + dump());
        try { rig.run(play_to + 60); } catch (const std::exception& error) { throw std::runtime_error(std::string(error.what()) + dump()); }
        for (const auto& game : rig.games) {
            expect(game->state_sha256() == rig.games.front()->state_sha256(), "all three games agree after the rejoin on 1/2/4/8 workers");
            expect(game->galaxy().seats()[2].active, "the returner's seat is active again");
        }
        expect(workers != 2U || saved_mid_return, "the survivors' save came while the return was in flight");
        expect(rig.matches[0]->view().phase == viewer::GalacticLanPhase::running && rig.matches[1]->view().phase == viewer::GalacticLanPhase::running,
            "a refreshed base never takes a survivor out of the match" + dump());
    }
    {
        // Two players: the guest gets the same entry (two_player_* covers it), the host keeps the campaign and has nothing to rejoin.
        RecoveryPeers rig(2, 1, 8U * 1024U * 1024U, 2'000); rig.run(20);
        link(rig, 1, false);
        for (unsigned round = 0; round < 200; ++round) for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, true);
        expect(rig.matches[1]->view().rejoin.offered && !rig.matches[0]->view().rejoin.offered, "only the guest of two is offered Rejoin");
        auto result = rig.matches[0]->request_rejoin();
        expect(result.wait_for(0ms) == std::future_status::ready && result.get() == net::GalacticRecoveryRefusal::unavailable,
            "the host's Rejoin press is refused at once");
    }
}

// Hot join PR S: the scenario that is running, named in the failure of a step that throws.
std::string s_scenario;
// Virtual milliseconds a test loop adds per round while it waits for a deadline and no worker thread is pending: the loops that wait
// for real threads (a vote, a candidate) sleep a millisecond per round instead, and virtual time barely moves there.
constexpr std::uint64_t s_deadline_skip_ms = 25;
template <class Run> void run_scenarios(const char* name, Run&& run) {
    const auto began = std::chrono::steady_clock::now();
    try { run(); } catch (const std::exception& error) { throw std::runtime_error(std::string(name) + " [" + s_scenario + "]: " + error.what()); }
    std::cout << "hot join S scenario \"" << name << "\" took "
        << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count() << " ms\n";
}
// Hot join PR S: all links of one peer go down (or come back), both directions.
void set_peer_links(RecoveryPeers& rig, const std::uint32_t peer, const bool up) {
    const std::lock_guard lock(rig.pipes.mutex);
    for (std::uint32_t other = 0; other < rig.games.size(); ++other)
        if (other != peer) rig.pipes.links_[peer][other] = rig.pipes.links_[other][peer] = up;
}
// Hot join PR S: a viewer-less peer is "out of the match" for these tests when its driver ended it for a recovery quarantine.
bool recovery_quarantined_view(const viewer::GalacticLanView& view) { return view.recovery_ended || view.reason == viewer::GalacticLanReason::local_left; }

// Hot join PR S: the returner as a real player is: its links die, its own match ends as a lost connection and listens, the
// survivors agree the departure and play on to `tick`, then the links are back.
void drop_returner_for_rejoin(RecoveryPeers& rig, const std::uint32_t returner, const std::uint64_t tick, const bool reconnect = true) {
    set_peer_links(rig, returner, false);
    const auto count = static_cast<std::uint32_t>(rig.games.size());
    for (unsigned round = 0; round < 40'000 && rig.matches[returner]->view().phase != viewer::GalacticLanPhase::ended; ++round) {
        for (std::uint32_t peer = 0; peer < count; ++peer) rig.step(peer, peer == returner || rig.games[peer]->completed_tick() < tick);
        rig.now += s_deadline_skip_ms; // the departure is agreed at a deadline: virtual time reaches it without more rounds
    }
    for (unsigned round = 0; round < 3; ++round) for (std::uint32_t peer = 0; peer < count; ++peer) rig.step(peer, false);
    rig.run(tick, false);
    if (reconnect) set_peer_links(rig, returner, true);
}

// #10108: a publication that fails on a survivor aborts the return before its release. Nobody who stayed leaves: each survivor
// keeps, or takes back, the core it ran and plays on, and only the returner ends, with the reason of the failure.
void recovery_failed_publication_costs_only_the_returner() {
    for (const auto failing : {0U, 1U, 2U}) for (const auto workers : {1U, 4U}) {
        const auto label = "publication fails on peer " + std::to_string(failing) + ", " + std::to_string(workers) + " workers: ";
        RecoveryPeers rig(4, workers); rig.run(20);
        drop_returner_for_rejoin(rig, 3, 40);
        rig.forced_publication[failing] = net::GalacticRecoveryRefusal::restore;
        auto result = rig.matches[3]->request_recovery(0);
        const auto drive = [&](const std::uint64_t limit, const LiveGameOrder* first = nullptr, const LiveGameOrder* second = nullptr) {
            for (std::uint32_t peer = 0; peer < 4; ++peer) {
                const auto* order = peer == 0 ? first : peer == 1 ? second : nullptr;
                rig.step(peer, peer != 3 && rig.games[peer]->completed_tick() < limit,
                    std::span<const LiveGameOrder>(order, order ? 1U : 0U));
            }
            std::this_thread::sleep_for(1ms);
        };
        // The fresh base and then the fence are named ahead of the survivors; once the fence is known the base tick has passed.
        std::uint64_t fence = 0;
        for (unsigned round = 0; round < 20'000 && fence == 0; ++round) {
            drive(2'000);
            fence = rig.matches[3]->view().rejoin.fence_tick;
        }
        expect(fence > rig.games[0]->completed_tick() + 20, label + "the fence leaves room for clock changes");
        // Clock changes after the base: the pause actor, the debounce and the speed history all move past what the base holds.
        const LiveGameOrder pause{eawr::sim::SeatId{1}, galactic::PauseGalaxy{}, {}}, resume{eawr::sim::SeatId{1}, galactic::ResumeGalaxy{}, {}};
        const LiveGameOrder faster{eawr::sim::SeatId{2}, galactic::SetSpeed{false, double_speed}, {}};
        const auto events = rig.matches[0]->clock_events();
        drive(fence, &pause);
        for (unsigned round = 0; round < 8; ++round) drive(fence);
        drive(fence, &resume, &faster);
        for (unsigned round = 0; round < 20'000 && result.wait_for(0ms) != std::future_status::ready; ++round) drive(fence + 60);
        expect(result.wait_for(0ms) == std::future_status::ready && result.get() == net::GalacticRecoveryRefusal::restore,
            label + "the returner is refused with the failure's reason");
        for (unsigned drain = 0; drain < 4; ++drain) for (std::uint32_t peer = 0; peer < 4; ++peer) rig.step(peer, false);
        expect(recovery_quarantined_view(rig.matches[3]->view()), label + "the returner ends");
        for (std::uint32_t peer = 0; peer < 3; ++peer)
            expect(!recovery_quarantined_view(rig.matches[peer]->view()), label + "survivor " + std::to_string(peer) + " stays in the match");
        rig.run(fence + 120, false);
        expect(rig.matches[0]->clock_events() >= events + 2, label + "the clock changes were executed");
        for (std::uint32_t peer = 0; peer < 3; ++peer) {
            const auto view = rig.matches[peer]->view();
            expect(view.phase != viewer::GalacticLanPhase::ended && view.reason != viewer::GalacticLanReason::desync,
                label + "survivor " + std::to_string(peer) + " is not desynchronized");
        }
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256() && rig.games[0]->state_sha256() == rig.games[2]->state_sha256(),
            label + "the survivors play on and stay equal");
        expect(rig.matches[0]->view().departed.size() == 1, label + "the returner's seat stays removed");
    }
}

// #10108: a returner whose seat was removed rejoins while the input delay in force (adaptive, 8 here) is above the offered one
// (3). The survivors reach the fence holding each other's seals up to one tick short of the last one they will send there, as on
// a network with latency. The agreed package has to wait for that last seal: a survivor that publishes without it refuses.
void adaptive_return_after_removal_publishes() {
    for (const auto workers : {1U, 8U}) {
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, true);
        rig.run(130);
        drop_returner_for_rejoin(rig, 2, 200);
        auto result = rig.matches[2]->request_recovery(0);
        const auto drive = [&](const std::uint64_t limit) {
            for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < limit);
            std::this_thread::sleep_for(1ms);
        };
        // The survivors play on meanwhile: the returner's fresh base and then the fence are named ahead of them.
        std::uint64_t fence = 0;
        for (unsigned round = 0; round < 20'000 && fence == 0; ++round) {
            drive(2'000);
            fence = rig.matches[2]->view().rejoin.fence_tick;
        }
        expect(fence > rig.games[0]->completed_tick() + 1, "a removed returner is fenced ahead of the survivors");
        for (unsigned round = 0; round < 2'000 && (rig.games[0]->completed_tick() + 1 < fence || rig.games[1]->completed_tick() + 1 < fence); ++round)
            drive(fence - 1);
        for (unsigned round = 0; round < 4; ++round) drive(fence - 1);
        drive(fence);
        expect(rig.games[0]->completed_tick() == fence && rig.games[1]->completed_tick() == fence, "both survivors reach the fence together");
        for (unsigned round = 0; round < 20'000 && result.wait_for(0ms) != std::future_status::ready; ++round) drive(fence + 60);
        expect(result.wait_for(0ms) == std::future_status::ready && result.get() == net::GalacticRecoveryRefusal::none,
            "a return after removal publishes while the input delay in force is above the offered one (" + std::to_string(workers) + " workers)");
        for (std::uint32_t peer = 0; peer < 2; ++peer)
            expect(!recovery_quarantined_view(rig.matches[peer]->view()), "survivor " + std::to_string(peer) + " stays in the match");
        rig.run(fence + 60);
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256() && rig.games[0]->state_sha256() == rig.games[2]->state_sha256(),
            "survivors and the returner converge after the adaptive return");
    }
}

// Hot join PR E (G4): over the relay a drop is repaired by a repair attempt each time. The match asks its transport for a new
// attempt (a fresh room reattachment, so fresh relay credentials) for every new drop of a link, for every Rejoin press, and every
// repair cycle while a link stays down, for as long as the relay holds a lost seat; never for a healthy match. When the room says
// it no longer holds the seat, the returner is told and stops asking. In-memory transport: the attempts are what the match asks.
void relay_repair_attempt_contracts() {
    for (const auto workers : {1U, 4U}) {
        RecoveryPeers rig(3, workers); rig.run(20);
        const auto attempts = [&](const std::uint32_t peer) { return rig.repair_attempts[peer]; };
        expect(attempts(0) == 0 && attempts(1) == 0 && attempts(2) == 0, "a healthy match never begins a repair attempt");
        expect(rig.repair_arms[0] != 0 && rig.repair_arms[2] != 0, "the match arms its repair credentials");
        const auto settle = [&](const unsigned rounds) {
            for (unsigned round = 0; round < rounds; ++round) for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, false);
        };
        // The first drop: one attempt on every side that sees a link go down, at once.
        set_peer_links(rig, 2, false); settle(3);
        expect(attempts(0) == 1 && attempts(1) == 1 && attempts(2) == 1, "the first drop begins one repair attempt per peer");
        settle(20);
        expect(attempts(0) == 1 && attempts(2) == 1, "an attempt is not repeated while the drop is fresh");
        // The links stay down: one attempt per repair cycle (30 s), no more.
        rig.now += 31'000; settle(3);
        expect(attempts(0) == 2 && attempts(2) == 2, "a link that stays down gets a new attempt every repair cycle");
        rig.now += 10'000; settle(3);
        expect(attempts(0) == 2 && attempts(2) == 2, "no attempt inside a cycle");
        // The relay's hold (300 s) runs out: the attempts end with it.
        rig.now += 31'000; settle(3);
        const auto before_end = attempts(0);
        for (unsigned cycle = 0; cycle < 14; ++cycle) { rig.now += 31'000; settle(3); }
        expect(attempts(0) >= before_end && attempts(0) <= before_end + 9,
            "attempts go on for the hold of the seat (about eleven cycles), and then stop");
        const auto after_hold = attempts(0);
        rig.now += 62'000; settle(3);
        expect(attempts(0) == after_hold, "after the hold no more attempts are begun");
        // The links come back: nothing more, and a second drop in the same match begins a fresh attempt again.
        set_peer_links(rig, 2, true); settle(3);
        const auto repaired = std::array{attempts(0), attempts(1), attempts(2)};
        rig.now += 62'000; settle(10);
        expect(attempts(0) == repaired[0] && attempts(1) == repaired[1] && attempts(2) == repaired[2], "repaired links begin no attempt");
        set_peer_links(rig, 2, false); settle(3);
        expect(attempts(0) == repaired[0] + 1 && attempts(1) == repaired[1] + 1 && attempts(2) == repaired[2] + 1,
            "a second drop in the same match begins a fresh repair attempt on every side");
        // The room releases the seat: the survivors make no further attempt on its behalf.
        rig.released_seat = 2;
        rig.now += 31'000; settle(3);
        rig.now += 31'000; settle(3);
        expect(attempts(0) == repaired[0] + 1 && attempts(1) == repaired[1] + 1, "a released seat gets no more repair attempts");
    }
}

// An attempt that fails for the network (this PC still offline) is tried again with a growing pause, and the screen is told the
// match is still trying; once the links are back there are no more attempts.
void relay_failed_attempt_is_retried_contracts() {
    RecoveryPeers rig(3, 1); rig.run(20);
    const auto attempts = [&] { return rig.repair_attempts[2]; };
    const auto after = [&](const std::uint64_t ms) {
        rig.now += ms;
        for (unsigned round = 0; round < 3; ++round) for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, false);
    };
    set_peer_links(rig, 2, false); after(0);
    expect(attempts() == 1 && !rig.matches[2]->view().rejoin.retrying, "the drop begins one attempt");
    rig.repair_refusal[2] = 1519; after(0);
    expect(rig.matches[2]->view().rejoin.retrying, "the failed attempt shows as still trying");
    after(4'000);
    expect(attempts() == 1, "no retry before the first pause (5 s)");
    after(1'500);
    expect(attempts() == 2, "retried after 5 s");
    after(5'000);
    expect(attempts() == 3, "the pause stays 5 s while the others may still keep the player");
    expect(rig.repair_attempts[0] == 1, "a survivor whose own attempt did not fail keeps the 30 s cycle");
    // #11147: a network that is back 40 to 50 s after the loss is tried before the others decide.
    for (unsigned expected = 4; expected <= 12; ++expected) {
        after(5'000);
        expect(attempts() == expected, "retried every 5 s through the window (attempt " + std::to_string(expected) + ")");
    }
    after(10'000);
    expect(attempts() == 12, "after the window the pause grows");
    after(21'000);
    expect(attempts() == 13, "and ends at the 30 s cycle");
    expect(rig.matches[2]->view().rejoin.unavailable != "seat_released", "a network failure is not a released seat");
    rig.repair_refusal[2] = 0;
    set_peer_links(rig, 2, true); after(0);
    const auto done = attempts();
    after(62'000);
    expect(attempts() == done && !rig.matches[2]->view().rejoin.retrying, "repaired links end the retries");
}

// Hot join PR E: the Rejoin press is its own attempt, even after the cycles ran out; and a returner whose relay hold ran out is told
// "the room no longer holds your seat" (the relay refuses the reattachment), offers no Rejoin and asks no more.
void relay_rejoin_press_and_expired_hold_contracts() {
    using Stage = viewer::GalacticLanRejoinStage;
    {
        RecoveryPeers rig(3, 1); rig.run(20);
        drop_returner_for_rejoin(rig, 2, 60, false);
        for (unsigned round = 0; round < 6; ++round) for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, false);
        expect(rig.matches[2]->view().rejoin.offered, "a returner whose room still holds the seat is offered Rejoin");
        // Much later than a cycle and than the hold: the press still begins its own attempt.
        rig.now += 400'000; rig.step(2, false);
        const auto before = rig.repair_attempts[2];
        auto result = rig.matches[2]->request_rejoin();
        rig.step(2, false); rig.step(2, false);
        expect(rig.repair_attempts[2] == before + 1, "a Rejoin press begins exactly one new repair attempt");
        rig.step(2, false);
        expect(rig.repair_attempts[2] == before + 1 && rig.matches[2]->view().rejoin.stage == Stage::waiting,
            "the press waits for the links without asking again");
        (void)result;
    }
    for (const auto refusal : {1773U, 1772U}) {
        RecoveryPeers rig(3, 1); rig.run(20);
        drop_returner_for_rejoin(rig, 2, 60, false);
        for (unsigned round = 0; round < 6; ++round) for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, false);
        auto waiting = rig.matches[2]->request_rejoin(); // pressed before the room answers
        for (unsigned round = 0; round < 3; ++round) rig.step(2, false);
        expect(rig.matches[2]->view().rejoin.stage == Stage::waiting, "the returner is reconnecting");
        rig.repair_refusal[2] = refusal; // the relay: your seat is no longer held
        for (unsigned round = 0; round < 3; ++round) rig.step(2, false);
        const auto& view = rig.matches[2]->view();
        expect(view.rejoin.unavailable == "seat_released" && !view.rejoin.offered && view.rejoin.stage == Stage::none,
            "a returner whose seat is no longer held is told so and offered no Rejoin (refusal " + std::to_string(refusal) + ")");
        expect(waiting.wait_for(0ms) == std::future_status::ready && waiting.get() == net::GalacticRecoveryRefusal::unavailable,
            "its waiting press ends as unavailable");
        const auto attempts = rig.repair_attempts[2];
        rig.now += 100'000; for (unsigned round = 0; round < 3; ++round) rig.step(2, false);
        expect(rig.repair_attempts[2] == attempts, "a returner whose seat is gone asks the relay no more");
        auto again = rig.matches[2]->request_rejoin();
        for (unsigned round = 0; round < 3; ++round) rig.step(2, false);
        expect(again.wait_for(0ms) == std::future_status::ready && again.get() == net::GalacticRecoveryRefusal::unavailable
            && rig.repair_attempts[2] == attempts, "a later press is refused without asking the relay");
        // The survivors are not told anything: they play on.
        rig.run(80, false);
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256(), "the survivors play on with equal hashes");
    }
}

// #11147: what the room transport answers for an online room of three: it never releases a seat, and every new repair attempt
// takes the "this pair failed" evidence back.
net::MeshIncidentOptions held_room_hooks() {
    net::MeshIncidentOptions mesh;
    mesh.relay_failed = [](net::PeerIndex) { return false; };
    mesh.relay_holds = [](net::PeerIndex) { return true; };
    mesh.repair_open = [] { return true; };
    return mesh;
}
// Quarter seconds of the driver's clock until `until`; the two survivors run up to `target`, the third peer only listens.
void drive_without_the_third(RecoveryPeers& rig, const std::uint64_t until, const std::uint64_t target) {
    while (rig.now < until) {
        rig.now += 250;
        for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < target);
    }
}

// #11147: a player of a match of three falls silent. The others are frozen only for the link watchdog and the repair time,
// not for the room's hold of the seat: both remove the seat at the same agreed tick and play on with equal hashes, and the
// player takes the Rejoin, also long after the old 300 s hold. (Two players have no mesh: closed_link_applies_fallback.)
void dropped_player_does_not_freeze_the_others() {
    constexpr std::uint64_t watchdog_ms = 15'000; // the transport gives a silent link up
    for (const auto workers : {1U, 8U}) for (const std::uint64_t back_after : {std::uint64_t{0}, std::uint64_t{100'000}, std::uint64_t{400'000}}) {
        const bool fixed = back_after != 0; // 0: the room-hold wait alone, without the new limit (the freeze as it was)
        const std::string label = "silent player, workers " + std::to_string(workers) + ", back after "
            + std::to_string(back_after / 1000) + " s: ";
        s_scenario = label;
        // The production switch (the lobby calls the same function); false is a room that goes on waiting, as before.
        const auto mesh = viewer::online_room_mesh(held_room_hooks(), fixed);
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false, mesh);
        rig.run(20);
        const auto dropped_at = rig.now;
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.silent_[2] = true; }
        drive_without_the_third(rig, dropped_at + watchdog_ms, 60);
        const auto stalled_tick = rig.games[0]->completed_tick();
        expect(stalled_tick < 30, label + "lockstep stands still while the silent link reads open");
        set_peer_links(rig, 2, false);
        rig.detached_seat = 2;
        if (!fixed) {
            drive_without_the_third(rig, dropped_at + 200'000, 60);
            expect(rig.games[0]->completed_tick() == stalled_tick && rig.games[1]->completed_tick() <= stalled_tick + 4,
                label + "while the room holds the seat the others stand still");
            continue;
        }
        while (rig.now < dropped_at + 300'000 && rig.games[0]->completed_tick() < 60)
            drive_without_the_third(rig, rig.now + 250, 60);
        expect(rig.games[0]->completed_tick() > stalled_tick && rig.now - dropped_at <= 90'000,
            label + "the others play on when the watchdog and the 60 s are over, not after " + std::to_string((rig.now - dropped_at) / 1000) + " s");
        rig.run(60, false);
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256(), label + "the survivors keep equal hashes");
        const auto first = rig.matches[0]->view(), second = rig.matches[1]->view();
        expect(first.departed == std::vector<eawr::sim::SeatId>{{3}} && first.departed == second.departed && first.message == second.message,
            label + "both removed the dropped seat at the same agreed tick");

        drive_without_the_third(rig, dropped_at + back_after, 120);
        expect(rig.games[0]->completed_tick() >= 120, label + "the match runs on without the player");
        const auto attempts = rig.repair_attempts[0];
        rig.detached_seat.reset(); // the room shows the player attached again, the pairs not open yet
        drive_without_the_third(rig, rig.now + 1'000, 120);
        if (back_after > 330'000)
            expect(rig.repair_attempts[0] == attempts + 1, label + "a player back after the attempts ended gets a new one");
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.silent_[2] = false; }
        set_peer_links(rig, 2, true);
        // Back within the returner's own wait it hears that it was removed; later its match has already ended as a lost
        // connection. Either way it offers the Rejoin. (These pipes name no link edges, so the player presses it.)
        const auto offered = [&] {
            const auto view = rig.matches[2]->view();
            return view.phase == viewer::GalacticLanPhase::ended && view.rejoin.offered;
        };
        for (unsigned round = 0; round < 400 && !offered(); ++round) drive_without_the_third(rig, rig.now + 250, 120);
        expect(offered(), label + "the dropped player is offered the Rejoin");
        if (!offered()) continue;
        auto pressed = rig.matches[2]->request_rejoin();
        for (unsigned round = 0; round < 20'000 && rig.publications[2] == 0; ++round) {
            rig.now += 5;
            for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < 2'000);
            std::this_thread::sleep_for(1ms);
        }
        expect(rig.publications[2] == 1, label + "the dropped player is back in the match");
        static_cast<void>(pressed);
        if (rig.publications[2] != 1) continue;
        for (unsigned drain = 0; drain < 4; ++drain) for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, false);
        const auto goal = rig.games[0]->completed_tick() + 40;
        rig.run(goal);
        for (std::uint32_t peer = 1; peer < 3; ++peer)
            expect(rig.games[peer]->state_sha256() == rig.games[0]->state_sha256(), label + "all three share one history again");
    }
    // A player who is back 48 s after the loss is seen, inside the window, keeps the seat: nothing to rejoin.
    for (const auto workers : {1U, 8U}) {
        s_scenario = "back inside the window, workers " + std::to_string(workers) + ": ";
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false,
            viewer::online_room_mesh(held_room_hooks(), true));
        rig.run(20);
        set_peer_links(rig, 2, false);
        const auto lost_at = rig.now;
        drive_without_the_third(rig, lost_at + 48'000, 60);
        set_peer_links(rig, 2, true);
        rig.run(60);
        expect(rig.matches[0]->view().departed.empty() && rig.matches[1]->view().departed.empty() && rig.publications[2] == 0,
            s_scenario + "nobody was removed");
        for (std::uint32_t peer = 1; peer < 3; ++peer)
            expect(rig.games[peer]->state_sha256() == rig.games[0]->state_sha256(), s_scenario + "all three play on with one history");
    }
    // A quit is unchanged: the seat goes with its agreed leave, with no wait for a return.
    {
        s_scenario = "quit in an online match of three: ";
        const auto mesh = viewer::online_room_mesh(held_room_hooks(), true);
        RecoveryPeers rig(3, 2, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false, mesh);
        rig.run(20);
        const auto left_at = rig.now;
        const std::array<LiveGameOrder, 1> leave{{{{3}, galactic::SeatLeave{}, {}}}};
        rig.step(2, true, leave);
        for (unsigned round = 0; round < 2'000 && rig.matches[2]->view().phase != viewer::GalacticLanPhase::ended; ++round)
            for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, true);
        expect(rig.matches[2]->view().reason == viewer::GalacticLanReason::local_left, s_scenario + "the player who quit left");
        rig.run(80, false);
        expect(rig.now - left_at < 10'000 && rig.matches[0]->view().departed == std::vector<eawr::sim::SeatId>{{3}}
            && rig.games[0]->state_sha256() == rig.games[1]->state_sha256(), s_scenario + "the others go on at once");
    }
}

// #11147 (owner 12-21): the disconnect dialog's choice. "Keep the seat open" chosen 10 s after the loss goes on at once;
// with no choice the others go on when the 60 s are over. Both remove the seat at the same agreed tick.
void kept_open_seat_goes_on_at_once() {
    constexpr std::uint64_t chosen_after_ms = 10'000;
    for (const auto workers : {1U, 8U}) for (const bool choose : {false, true}) {
        const std::string label = std::string(choose ? "Keep the seat open" : "nobody chooses") + ", workers "
            + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false,
            viewer::online_room_mesh(held_room_hooks(), true));
        rig.run(20);
        set_peer_links(rig, 2, false);
        rig.detached_seat = 2;
        const auto lost_at = rig.now;
        drive_without_the_third(rig, lost_at + chosen_after_ms, 60);
        const auto stalled_tick = rig.games[0]->completed_tick();
        for (std::uint32_t peer = 0; peer < 2; ++peer) {
            const auto view = rig.matches[peer]->view();
            const auto& facts = view.disconnect;
            expect(stalled_tick < 30 && facts.waited_ms > 3'000 && facts.waited_ms <= chosen_after_ms + 500,
                label + "the dialog has the time the match has stood still (tick " + std::to_string(stalled_tick) + ", waited "
                    + std::to_string(facts.waited_ms) + " ms)");
            expect(facts.peers.size() == 2 && std::count_if(facts.peers.begin(), facts.peers.end(),
                       [](const auto& row) { return row.lost && row.waited && row.peer == 2; }) == 1
                    && std::count_if(facts.peers.begin(), facts.peers.end(), [](const auto& row) { return row.lost; }) == 1,
                label + "only the dropped player is shown as lost (" + std::to_string(facts.peers.size()) + " rows, peer 2 lost "
                    + std::to_string(std::count_if(facts.peers.begin(), facts.peers.end(), [](const auto& row) { return row.peer == 2 && row.lost; }))
                    + " waited " + std::to_string(std::count_if(facts.peers.begin(), facts.peers.end(), [](const auto& row) { return row.peer == 2 && row.waited; })) + ")");
            expect(facts.can_keep_open && !facts.keeping_open && facts.remaining_ms && *facts.remaining_ms >= 49'000
                    && *facts.remaining_ms <= 51'000,
                label + "the choice is offered and the countdown runs from 60 s");
        }
        if (choose) rig.matches[1]->keep_seats_open(); // any player, not the host
        const auto removed = [&] { return !rig.matches[0]->view().departed.empty() && !rig.matches[1]->view().departed.empty(); };
        while (rig.now < lost_at + 90'000 && !removed()) drive_without_the_third(rig, rig.now + 250, 60);
        const auto after = rig.now - lost_at;
        expect(choose ? after <= chosen_after_ms + 8'000 : after >= 59'000 && after <= 66'000,
            label + "the seat was removed " + std::to_string(after / 1000) + " s after the loss");
        rig.run(60, false);
        expect(rig.games[0]->completed_tick() > stalled_tick, label + "the others play on");
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256(), label + "equal hashes");
        const auto first = rig.matches[0]->view(), second = rig.matches[1]->view();
        expect(first.departed == std::vector<eawr::sim::SeatId>{{3}} && first.departed == second.departed
                && first.message == second.message, label + "both removed the seat at the same agreed tick");
        expect(first.disconnect.waited_ms == 0 && !first.disconnect.can_keep_open && first.disconnect.peers.size() == 1,
            label + "the dialog's facts are clear again");
    }
}

// #11147: one broken pair between two players who both still reach the third. Nobody is offered "Keep the seat open", also not
// after the peer was silent for 30 s, and a choice made anyway removes nobody.
void one_broken_pair_keeps_every_seat() {
    for (const auto workers : {1U, 8U}) {
        const std::string label = "one broken pair, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false,
            viewer::online_room_mesh(held_room_hooks(), true));
        rig.run(20);
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.links_[1][2] = rig.pipes.links_[2][1] = false; }
        const auto drive = [&](const std::uint64_t until) {
            while (rig.now < until) {
                rig.now += 250;
                for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, rig.games[peer]->completed_tick() < 60);
            }
        };
        drive(rig.now + 35'000);
        bool silent = false;
        for (std::uint32_t peer = 0; peer < 3; ++peer) {
            const auto view = rig.matches[peer]->view();
            expect(!view.disconnect.can_keep_open && !view.disconnect.remaining_ms && view.departed.empty(),
                label + "no choice and no countdown");
            silent = silent || std::any_of(view.disconnect.peers.begin(), view.disconnect.peers.end(), [](const auto& row) {
                return row.waited && row.silent_ms >= viewer::galactic_lan_silent_ms;
            });
        }
        expect(silent, label + "the case holds a player silent for 30 s on one side (waited "
            + std::to_string(rig.matches[1]->view().disconnect.waited_ms) + " ms)");
        for (std::uint32_t peer = 0; peer < 3; ++peer) rig.matches[peer]->keep_seats_open();
        drive(rig.now + 40'000);
        for (std::uint32_t peer = 0; peer < 3; ++peer)
            expect(rig.matches[peer]->view().departed.empty(), label + "a seat somebody reaches keeps its place");
    }
}

// #11147 (owner 12-21): the host's Kick. A hung player whose links read open, a lost one, and one whose seat is already free are
// removed at the host's word: the others settle it at one tick with equal hashes, the room is told to deny that identity, the
// seat stays free and the removed player reads why and gets no Rejoin. A guest's press does nothing.
void host_removes_a_player() {
    enum class Case { hung, lost, free_seat };
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto which : {Case::hung, Case::lost, Case::free_seat}) {
        const std::string label = std::string(which == Case::hung ? "kick of a hung player" : which == Case::lost
            ? "kick of a lost player" : "remove from a free seat") + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false,
            viewer::online_room_mesh(held_room_hooks(), true));
        rig.run(20);
        for (std::uint32_t peer = 0; peer < 3; ++peer)
            expect(rig.matches[peer]->view().may_remove == (peer == 0), label + "only the host may remove");
        if (which != Case::hung) { set_peer_links(rig, 2, false); rig.detached_seat = 2; }
        // Quarter seconds of the driver's clock; the two others run up to `target`. A hung player is not stepped at all, any
        // other one only listens.
        const auto drive = [&](const std::uint64_t until, const std::uint64_t target) {
            while (rig.now < until) {
                rig.now += 250;
                for (std::uint32_t peer = 0; peer < (which == Case::hung ? 2U : 3U); ++peer)
                    rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < target);
            }
        };
        const auto began = rig.now;
        drive(began + 7'000, 60);
        if (which == Case::free_seat) {
            rig.matches[1]->keep_seats_open();
            drive(rig.now + 15'000, 60);
            expect(rig.matches[0]->view().departed.size() == 1 && rig.matches[0]->view().removed_by_host.empty(),
                label + "the seat is free and nobody was removed");
        } else {
            const auto facts = rig.matches[0]->view().disconnect;
            expect(std::count_if(facts.peers.begin(), facts.peers.end(), [](const auto& row) { return row.peer == 2 && row.can_kick; }) == 1,
                label + "the host is offered the Kick of the waited player (waited " + std::to_string(facts.waited_ms) + " ms)");
            const auto guest = rig.matches[1]->view().disconnect;
            expect(std::none_of(guest.peers.begin(), guest.peers.end(), [](const auto& row) { return row.can_kick; }),
                label + "a guest is not");
        }
        // A guest's press, and a guest's own order (a forged command), change nothing.
        rig.matches[1]->remove_player({3});
        const std::array<LiveGameOrder, 1> forged{{{{2}, galactic::SeatKick{{3}}, {}}}};
        rig.step(1, false, forged);
        expect(rig.refused[1].size() == 1, label + "a guest's forged removal order is refused");
        drive(rig.now + 3'000, 60);
        expect(rig.kicks.empty() && rig.matches[0]->view().removed_by_host.empty() && rig.matches[1]->view().removed_by_host.empty(),
            label + "a guest removes nobody");
        expect(which == Case::free_seat || rig.matches[0]->view().departed.empty(), label + "and the seat is still held");

        const auto pressed_at = rig.now;
        const auto goal = std::max<std::uint64_t>(rig.games[0]->completed_tick(), 60) + 40;
        rig.matches[0]->remove_player({3});
        const auto done = [&] {
            return rig.matches[0]->view().removed_by_host.size() == 1 && rig.matches[1]->view().removed_by_host.size() == 1
                && !rig.matches[0]->view().departed.empty() && !rig.matches[1]->view().departed.empty();
        };
        while (rig.now < pressed_at + 30'000 && !done()) drive(rig.now + 250, goal);
        expect(done() && rig.now - pressed_at <= 10'000, label + "both others removed the player after "
            + std::to_string((rig.now - pressed_at) / 1000) + " s");
        rig.run(goal, false);
        const auto first = rig.matches[0]->view(), second = rig.matches[1]->view();
        const std::vector<eawr::sim::SeatId> gone{{3}};
        expect(first.removed_by_host == gone && second.removed_by_host == gone && first.departed == gone && second.departed == gone
                && first.message == second.message, label + "one seat, removed at the same agreed tick");
        expect(rig.games[0]->completed_tick() == rig.games[1]->completed_tick() && rig.games[0]->state_sha256() == rig.games[1]->state_sha256(),
            label + "the others play on with equal hashes");
        const auto seats = rig.games[0]->galaxy().seats();
        expect(!seats[2].active && seats[2].kind == eawr::sim::SeatKind::human, label + "the seat stays free");
        expect(!rig.kicks.empty() && std::all_of(rig.kicks.begin(), rig.kicks.end(), [](const auto& kick) {
            return kick == std::pair<net::PeerIndex, net::PeerIndex>{0, 2};
        }), label + "the host's room is told to deny that player, nobody else's");

        // The removed player comes back to life. A hung one still has the host's word waiting; the others' room refuses them.
        if (which != Case::hung) rig.repair_refusal[2] = net::gns_repair_seat_removed;
        rig.detached_seat.reset();
        for (unsigned round = 0; round < 400 && rig.matches[2]->view().reason != viewer::GalacticLanReason::removed; ++round) {
            rig.now += 250;
            if (rig.matches[2]->view().phase == viewer::GalacticLanPhase::ended
                && rig.matches[2]->view().reason != viewer::GalacticLanReason::removed && !rig.matches[2]->view().rejoin.offered) break;
            rig.step_may_fail(2, true);
        }
        const auto out = rig.matches[2]->view();
        expect(out.phase == viewer::GalacticLanPhase::ended && out.reason == viewer::GalacticLanReason::removed && !out.rejoin.offered,
            label + "the removed player is told so and offered no Rejoin (" + out.diagnostic_code + ")");
    }
}

// #11147: Kick pressed while that player is on the way back is not lost. A return the host has not heard of yet ends with the
// removal; one under way is waited for, and the player it brought back is removed.
void host_removes_a_returning_player() {
    enum class Press { unheard, before_fence, at_fence };
    for (const auto workers : {1U, 8U}) for (const auto when : {Press::unheard, Press::before_fence, Press::at_fence}) {
        const std::string label = std::string(when == Press::unheard ? "kick before the host hears of the return"
            : when == Press::before_fence ? "kick during a return, before the fence" : "kick during a return, at the fence")
            + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false,
            viewer::online_room_mesh(held_room_hooks(), true));
        rig.run(20);
        drop_returner_for_rejoin(rig, 2, 40);
        const std::vector<eawr::sim::SeatId> gone{{3}};
        expect(rig.matches[0]->view().departed == gone, label + "the player dropped out");
        // The source is the host or, for the press it has not heard of, the other survivor.
        auto result = rig.matches[2]->request_recovery(when == Press::unheard ? 1U : 0U);
        const auto drive = [&](const std::uint64_t limit) {
            for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < limit);
            std::this_thread::sleep_for(1ms);
        };
        std::uint64_t goal = rig.games[0]->completed_tick() + 200;
        if (when == Press::unheard) {
            rig.step(2, false); // the request is on its way to the other survivor
            rig.matches[0]->remove_player({3});
            rig.step(0, true);
        } else {
            std::uint64_t fence = 0;
            for (unsigned round = 0; round < 20'000 && fence == 0; ++round) {
                drive(2'000);
                fence = rig.matches[2]->view().rejoin.fence_tick;
            }
            expect(fence > rig.games[0]->completed_tick() + 1, label + "the fence is ahead of the survivors");
            goal = fence + 200;
            if (when == Press::at_fence)
                for (unsigned round = 0; round < 2'000 && (rig.games[0]->completed_tick() < fence
                    || rig.games[1]->completed_tick() < fence); ++round) drive(fence);
            rig.matches[0]->remove_player({3});
            drive(when == Press::at_fence ? fence : rig.games[0]->completed_tick() + 1);
            expect(rig.kicks.empty(), label + "the room is not told while the player is on the way back");
        }
        for (unsigned round = 0; round < 20'000 && result.wait_for(0ms) != std::future_status::ready; ++round) {
            rig.now += 5;
            drive(goal);
        }
        expect(result.wait_for(0ms) == std::future_status::ready, label + "the return settles");
        if (result.wait_for(0ms) != std::future_status::ready) continue;
        const auto outcome = result.get();
        expect((outcome == net::GalacticRecoveryRefusal::none) == (when != Press::unheard),
            label + (when == Press::unheard ? "the removal ends the return" : "the return completes first"));
        const auto done = [&] {
            return rig.matches[0]->view().removed_by_host == gone && rig.matches[1]->view().removed_by_host == gone
                && rig.matches[0]->view().departed == gone && rig.matches[1]->view().departed == gone;
        };
        for (unsigned round = 0; round < 800 && !done(); ++round) {
            rig.now += 250;
            for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, rig.games[peer]->completed_tick() < goal);
            rig.step_may_fail(2, true);
        }
        expect(done(), label + "the player is removed all the same");
        rig.run(goal, false);
        expect(rig.games[0]->completed_tick() == rig.games[1]->completed_tick() && rig.games[0]->state_sha256() == rig.games[1]->state_sha256(),
            label + "the others play on with equal hashes");
        expect(!rig.games[0]->galaxy().seats()[2].active, label + "the seat stays free");
        for (std::uint32_t peer = 0; peer < 2; ++peer)
            expect(rig.matches[peer]->view().phase != viewer::GalacticLanPhase::ended, label + "nobody who stayed leaves");
        expect(!rig.kicks.empty() && std::all_of(rig.kicks.begin(), rig.kicks.end(), [](const auto& kick) {
            return kick == std::pair<net::PeerIndex, net::PeerIndex>{0, 2};
        }), label + "the host's room is told to deny that player");
    }
}

// Hot join PR S (G1): a failed rejoin never costs a healthy player. The survivors voted and the source has not committed (its
// commit waits for a vote that is held back); then the returner fails (it times out, or its vote disagrees). The source's abort
// goes to every voter and releases it: nobody leaves the match and every survivor plays on with equal hashes, long before the
// voted peer's own deadline could have quarantined it. 3 and 4 players on 1/2/4/8 workers. The test shows that the survivors
// had voted before the attempt failed, so a pass cannot come from survivors that never voted.
void recovery_source_abort_releases_voters_contracts() {
    for (const auto count : {3U, 4U}) for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool tampered : {false, true}) {
        const auto target = count - 1;
        const std::string label = std::string(tampered ? "refused vote" : "returner timeout") + ", " + std::to_string(count)
            + " players, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(count, workers, 8U * 1024U * 1024U, 30'000, true,
            tampered ? std::optional<std::uint64_t>{} : std::optional<std::uint64_t>{1500});
        rig.run(20);
        rig.pipes.open_[target] = false; rig.run(60, false); rig.pipes.open_[target] = true;
        std::vector<std::size_t> held;
        if (tampered) { rig.pipes.tamper_vote_from = target; held.push_back(rig.pipes.defer(target, 0, net::GalacticRecoveryStage::vote)); }
        else for (net::PeerIndex peer = 1; peer < target; ++peer) held.push_back(rig.pipes.defer(peer, 0, net::GalacticRecoveryStage::vote));
        auto result = rig.matches[target]->request_recovery(0);
        const auto survivors_voted = [&] {
            for (net::PeerIndex peer = 1; peer < target; ++peer) if (rig.pipes.votes_sent[peer] == 0) return false;
            return std::all_of(held.begin(), held.end(), [&](auto index) { return rig.pipes.held[index].blocked; });
        };
        // Real worker threads build the candidates here: one millisecond per round, and virtual time barely moves.
        for (std::uint64_t round = 0; round < 20'000 && !survivors_voted(); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 400);
            std::this_thread::sleep_for(1ms);
        }
        expect(survivors_voted(), label + "every surviving voter had voted and the source has no commit to send");
        if (!survivors_voted()) return;
        if (tampered) { for (const auto index : held) rig.pipes.release(index); held.clear(); } // the disagreeing vote reaches the source now
        // No worker is pending any more: the returner's deadline (or the refused vote) ends the attempt, in virtual time.
        bool settled = false;
        for (std::uint64_t round = 0; round < 20'000 && !settled; ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 400);
            settled = result.wait_for(0ms) == std::future_status::ready;
            rig.now += s_deadline_skip_ms;
        }
        expect(settled, label + "the failed attempt settles");
        if (!settled) return;
        const auto refusal = result.get();
        expect(refusal != net::GalacticRecoveryRefusal::none, label + "the attempt fails (" + std::string(net::galactic_recovery_reason(refusal)) + ")");
        rig.pipes.tamper_vote_from.reset();
        for (const auto index : held) rig.pipes.release(index);
        const auto held_tick = rig.games[1]->completed_tick();
        // The voted survivors must carry on at once: their own deadline (30 s) is far away.
        for (std::uint64_t round = 0; round < 3000; ++round) {
            bool all = true;
            for (net::PeerIndex peer = 0; peer + 1 < count; ++peer) {
                rig.step(peer, rig.games[peer]->completed_tick() < held_tick + 40);
                all = all && rig.games[peer]->completed_tick() >= held_tick + 40;
            }
            if (all) break;
        }
        for (net::PeerIndex peer = 0; peer + 1 < count; ++peer) {
            expect(rig.games[peer]->completed_tick() >= held_tick + 40, label + "survivor " + std::to_string(peer) + " plays on after the failed attempt");
            expect(!recovery_quarantined_view(rig.matches[peer]->view()), label + "survivor " + std::to_string(peer) + " did not leave the match");
            expect(rig.publications[peer] == 0, label + "no survivor swapped its game");
        }
        rig.run(held_tick + 80, false);
        for (net::PeerIndex peer = 0; peer + 1 < count; ++peer)
            expect(rig.games[peer]->state_sha256() == rig.games.front()->state_sha256(), label + "survivors keep equal hashes");
    }
}

// Hot join PR S (G1, the deadline race): the same timeout on every peer and a returner too slow to vote. The source's fence deadline
// comes one fence latency before a survivor's, and its abort needs another latency to reach the survivor, which has already voted. The
// abort notice is kept back here past the survivor's plain deadline: a voted survivor has to wait for the source's decision (the
// source link is open) and then play on; it must not quarantine itself first. 3 and 4 players on 1/2/4/8 workers.
void recovery_slow_returner_equal_timeouts_contracts() {
    for (const auto count : {3U, 4U}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        const auto target = count - 1;
        const std::string label = "slow returner, equal timeouts, " + std::to_string(count) + " players, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        constexpr std::uint64_t timeout = 8'000;
        RecoveryPeers rig(count, workers, 8U * 1024U * 1024U, timeout); rig.run(20);
        rig.pipes.open_[target] = false; rig.run(60, false); rig.pipes.open_[target] = true;
        const auto slow = rig.pipes.defer(target, 0, net::GalacticRecoveryStage::vote); // the returner is slow to vote
        auto result = rig.matches[target]->request_recovery(0);
        const auto survivors_voted = [&] {
            for (net::PeerIndex peer = 1; peer < target; ++peer) if (rig.pipes.votes_sent[peer] == 0) return false;
            return rig.pipes.held[slow].blocked;
        };
        for (std::uint64_t round = 0; round < 20'000 && !survivors_voted(); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 400);
            std::this_thread::sleep_for(1ms);
        }
        expect(survivors_voted(), label + "every surviving voter had voted and the returner's vote is still on its way");
        if (!survivors_voted()) return;
        const auto held_tick = rig.games[1]->completed_tick();
        {
            const std::lock_guard lock(rig.pipes.mutex);
            rig.pipes.hold_refusals_from = 0; // the source's abort notice is slow
        }
        const auto aborted = [&] { const std::lock_guard lock(rig.pipes.mutex); return !rig.pipes.held_refusals.empty(); };
        for (std::uint64_t round = 0; round < 20'000 && !aborted(); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 400);
            rig.now += s_deadline_skip_ms;
        }
        expect(aborted(), label + "the source gave the attempt up at its own deadline");
        if (!aborted()) return;
        // Past the survivors' own deadline (they started their fence a little after the source) and well inside the wait for the source.
        for (std::uint64_t waited = 0; waited < timeout / 4; waited += s_deadline_skip_ms + count) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 400);
            rig.now += s_deadline_skip_ms;
        }
        for (net::PeerIndex peer = 1; peer < target; ++peer) {
            expect(!recovery_quarantined_view(rig.matches[peer]->view()), label + "voted survivor " + std::to_string(peer) + " waits for the source's decision");
            expect(rig.games[peer]->completed_tick() == held_tick, label + "voted survivor " + std::to_string(peer) + " still holds its fence");
        }
        rig.pipes.release_refusals(); // the abort notice arrives
        for (std::uint64_t round = 0; round < 3000; ++round) {
            bool all = true;
            for (net::PeerIndex peer = 0; peer + 1 < count; ++peer) {
                rig.step(peer, rig.games[peer]->completed_tick() < held_tick + 40);
                all = all && rig.games[peer]->completed_tick() >= held_tick + 40;
            }
            if (all) break;
        }
        for (net::PeerIndex peer = 0; peer + 1 < count; ++peer) {
            expect(rig.games[peer]->completed_tick() >= held_tick + 40, label + "survivor " + std::to_string(peer) + " plays on");
            expect(!recovery_quarantined_view(rig.matches[peer]->view()), label + "survivor " + std::to_string(peer) + " did not leave the match");
            expect(rig.publications[peer] == 0, label + "no survivor swapped its game");
        }
        rig.pipes.release(slow);
        rig.run(rig.games.front()->completed_tick() + 40, false);
        for (net::PeerIndex peer = 1; peer + 1 < count; ++peer)
            expect(rig.games[peer]->state_sha256() == rig.games.front()->state_sha256(), label + "survivors keep equal hashes");
    }
}

// Hot join PR S (G6): the source is lost after every participant voted and before any commit. Each participant that still reaches
// the others says it saw no commit; when all of them say so they drop the attempt together instead of leaving at the deadline.
// A commit that reached one voter keeps the others from aborting on their own (they cannot know what that voter does).
void recovery_lost_source_settles_together_contracts() {
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto count : {3U, 4U}) {
        const auto target = count - 1;
        const std::string label = "lost source, " + std::to_string(count) + " players, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(count, workers, 8U * 1024U * 1024U, 8'000); rig.run(20);
        drop_returner_for_rejoin(rig, target, 60);
        std::vector<std::size_t> held;
        for (net::PeerIndex peer = 1; peer < count; ++peer) held.push_back(rig.pipes.defer(peer, 0, net::GalacticRecoveryStage::vote));
        auto result = rig.matches[target]->request_recovery(0); // the monitor's own return may have started first: judged by the view below
        const auto all_voted = [&] { return std::all_of(held.begin(), held.end(), [&](auto index) { return rig.pipes.held[index].blocked; }); };
        for (std::uint64_t round = 0; round < 20'000 && !all_voted(); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 400);
            std::this_thread::sleep_for(1ms);
        }
        expect(all_voted(), label + "every participant voted and the source has no commit to send");
        if (!all_voted()) return;
        set_peer_links(rig, 0, false); // the source is gone
        const auto held_tick = rig.games[1]->completed_tick();
        bool dropped_together = false;
        // Two of three are left when the third is away: without the host the other one stands still and has its choices (#11439).
        const auto settled = [&](const net::PeerIndex peer) {
            return count == 3 ? rig.matches[peer]->view().rejoin.can_continue_alone : rig.games[peer]->completed_tick() >= held_tick + 40;
        };
        for (std::uint64_t round = 0; round < 20'000; ++round) {
            dropped_together = dropped_together || rig.matches[target]->view().recovery_refusal == "recovery_source_lost";
            bool all = dropped_together;
            for (net::PeerIndex peer = 1; peer + 1 < count; ++peer) all = all && settled(peer);
            if (all) break;
            for (net::PeerIndex peer = 1; peer < count; ++peer)
                rig.step(peer, peer != target && rig.games[peer]->completed_tick() < held_tick + 40);
            // No worker is pending: the lost source's departure is agreed at a deadline, which virtual time reaches without waiting.
            rig.now += s_deadline_skip_ms;
        }
        expect(dropped_together, label + "the returner drops the attempt with the named lost-source refusal");
        for (net::PeerIndex peer = 1; peer + 1 < count; ++peer) {
            expect(settled(peer), label + "voted survivor " + std::to_string(peer) + (count == 3 ? " chooses what to do without the host" : " plays on"));
            if (count == 3) expect(rig.games[peer]->completed_tick() < held_tick + 40 && !rig.matches[peer]->view().split, label + "and does not split by itself");
            expect(!recovery_quarantined_view(rig.matches[peer]->view()), label + "voted survivor " + std::to_string(peer) + " did not leave the match");
        }
        expect(!recovery_quarantined_view(rig.matches[target]->view()), label + "the returner stays able to try again");
        for (net::PeerIndex peer = 2; peer + 1 < count; ++peer)
            expect(rig.games[peer]->state_sha256() == rig.games[1]->state_sha256(), label + "the survivors keep equal hashes");
    }
    {
        // One voter got the source's commit before the source died: nobody else may abort on its own.
        s_scenario = "commit reached one voter";
        RecoveryPeers rig(4, 1, 8U * 1024U * 1024U, 8'000); rig.run(20);
        drop_returner_for_rejoin(rig, 3, 60);
        const auto commit_to_two = rig.pipes.defer(0, 2, net::GalacticRecoveryStage::commit);
        const auto commit_to_returner = rig.pipes.defer(0, 3, net::GalacticRecoveryStage::commit);
        auto result = rig.matches[3]->request_recovery(0);
        for (std::uint64_t round = 0; round < 20'000 && !(rig.pipes.held[commit_to_two].blocked && rig.pipes.held[commit_to_returner].blocked); ++round) {
            for (net::PeerIndex peer = 0; peer < 4; ++peer) rig.step(peer, peer != 3 && rig.games[peer]->completed_tick() < 400);
            std::this_thread::sleep_for(1ms);
        }
        expect(rig.pipes.held[commit_to_two].blocked && rig.pipes.held[commit_to_returner].blocked, "the commit reached only one voter");
        set_peer_links(rig, 0, false);
        const auto held_tick = rig.games[2]->completed_tick();
        for (unsigned round = 0; round < 600; ++round) for (net::PeerIndex peer = 1; peer < 4; ++peer) rig.step(peer, peer != 3);
        static_cast<void>(result);
        expect(rig.matches[3]->view().recovery_refusal != "recovery_source_lost" && rig.games[2]->completed_tick() == held_tick,
            "voters that did not see the commit keep their fence while another voter may have committed");
    }
}

// Hot join PR S (G10): orders given while the survivor is held at the fence (or between commit and release) are kept and sent when
// the hold ends, like during a save barrier. Nothing is refused, and the order takes effect on every peer.
void recovery_hold_keeps_orders_contracts() {
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const net::PeerIndex ordering : {0U, 1U}) {
        const std::string label = std::string(ordering == 0 ? "source" : "survivor") + " order at the fence, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers); rig.run(20);
        rig.pipes.open_[2] = false; rig.run(60, false); rig.pipes.open_[2] = true;
        const auto held = rig.pipes.defer(0, 1, net::GalacticRecoveryStage::commit);
        auto result = rig.matches[2]->request_recovery(0);
        for (std::uint64_t round = 0; round < 20'000 && !rig.pipes.held[held].blocked; ++round) {
            for (net::PeerIndex peer = 0; peer < 3; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < 400);
            std::this_thread::sleep_for(1ms);
        }
        expect(rig.pipes.held[held].blocked, label + "the survivors reached the fence with the commit held back");
        if (!rig.pipes.held[held].blocked) return;
        const std::array<LiveGameOrder, 1> pause{{{{ordering + 1}, galactic::PauseGalaxy{}, {}}}};
        const auto before = rig.games[ordering]->completed_tick();
        for (unsigned round = 0; round < 4; ++round) rig.step(ordering, true, round == 0 ? std::span<const LiveGameOrder>(pause) : std::span<const LiveGameOrder>{});
        expect(rig.games[ordering]->completed_tick() == before && rig.refused[ordering].empty(),
            label + "the held peer keeps its place at the fence and refuses nothing");
        rig.pipes.release(held);
        for (std::uint64_t round = 0; round < 20'000 && result.wait_for(0ms) != std::future_status::ready; ++round) {
            for (net::PeerIndex peer = 0; peer < 3; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < 400);
            std::this_thread::sleep_for(1ms);
        }
        expect(result.wait_for(0ms) == std::future_status::ready && result.get() == net::GalacticRecoveryRefusal::none, label + "the rejoin completes");
        for (unsigned drain = 0; drain < 4; ++drain) for (net::PeerIndex peer = 0; peer < 3; ++peer) rig.step(peer, false);
        rig.run(rig.games[0]->completed_tick() + 40);
        for (net::PeerIndex peer = 0; peer < 3; ++peer) {
            expect(rig.refused[peer].empty() && rig.rejected[peer].empty(), label + "peer " + std::to_string(peer) + " refused no order ("
                + (rig.refused_why.empty() ? std::string("none") : rig.refused_why.front()) + ")");
            expect(rig.games[peer]->galaxy().clock().pause_depth > 0, label + "the held order took effect on peer " + std::to_string(peer));
            expect(rig.games[peer]->state_sha256() == rig.games.front()->state_sha256(), label + "all peers agree afterwards");
        }
    }
}

// Hot join PR S (G11): a deliberate leave stays final. The source refuses a rejoin request for a seat that left by quit, and still
// takes the request of a seat that was only lost.
void recovery_refuses_a_quit_seat_contracts() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const std::string label = "quit seat, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(4, workers, 8U * 1024U * 1024U, 8'000); rig.run(20);
        drop_returner_for_rejoin(rig, 3, 60, false); // seat 4 is lost
        const std::array<LiveGameOrder, 1> leave{{{{3}, galactic::SeatLeave{}, {}}}}; // seat 3 leaves on purpose
        const auto quit_seen = [&](net::PeerIndex peer) {
            const auto view = rig.matches[peer]->view();
            return std::find(view.departed_quit.begin(), view.departed_quit.end(), eawr::sim::SeatId{3}) != view.departed_quit.end();
        };
        bool left = false;
        for (std::uint64_t round = 0; round < 20'000 && !(quit_seen(0) && quit_seen(1) && rig.games[0]->completed_tick() >= 100); ++round) {
            for (net::PeerIndex peer = 0; peer < 3; ++peer)
                rig.step(peer, rig.games[peer]->completed_tick() < 100 || !left, !left && peer == 2 ? std::span<const LiveGameOrder>(leave) : std::span<const LiveGameOrder>{});
            left = true;
        }
        expect(quit_seen(0) && quit_seen(1), label + "the survivors recorded seat 3 as a deliberate leave");
        auto refused = rig.matches[2]->request_recovery(0);
        for (std::uint64_t round = 0; round < 20'000 && refused.wait_for(0ms) != std::future_status::ready; ++round) {
            for (net::PeerIndex peer = 0; peer < 3; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < 140);
            std::this_thread::sleep_for(1ms);
        }
        expect(refused.wait_for(0ms) == std::future_status::ready && refused.get() == net::GalacticRecoveryRefusal::seat_binding,
            label + "the source refuses the leaver's rejoin request");
        for (unsigned round = 0; round < 40; ++round) for (net::PeerIndex peer = 0; peer < 2; ++peer) rig.step(peer, true);
        expect(rig.games[0]->completed_tick() > 140 && !recovery_quarantined_view(rig.matches[0]->view()) && !recovery_quarantined_view(rig.matches[1]->view()),
            label + "the refusal leaves the survivors playing");
        set_peer_links(rig, 3, true);
        // The control: a seat that was only lost is not refused as a leave (whether its whole return completes is the Rejoin
        // entry case's business). The monitor's own return may start first, then the press answers busy.
        const auto lost_outcome = rig.recover(0, rig.games[0]->completed_tick() + 500, 3);
        expect(lost_outcome != net::GalacticRecoveryRefusal::seat_binding,
            label + "a seat that was only lost is not refused as a deliberate leave (" + std::string(net::galactic_recovery_reason(lost_outcome)) + ")");
    }
}


// Hot join PR B: the base a returner is served is taken when it asks. Every survivor takes it at the tick the source named.
struct RebaseRow { std::uint32_t seat{}; std::uint64_t tick{}; };
std::vector<RebaseRow> rebase_rows(const RecoveryPeers& rig, const std::string_view event = "recovery-rebase-taken") {
    std::vector<RebaseRow> rows;
    const std::string key = "event=" + std::string(event) + " seat=";
    for (const auto& line : rig.logs) {
        const auto at = line.find(key);
        if (at == std::string::npos) continue;
        const auto tick = line.find(" tick=", at);
        if (tick == std::string::npos) continue;
        rows.push_back({static_cast<std::uint32_t>(std::stoul(line.substr(at + key.size()))), std::stoull(line.substr(tick + 6))});
    }
    return rows;
}
bool any_source_announced(const RecoveryPeers& rig) { return !rebase_rows(rig, "recovery-rebase-announced").empty(); }

// Review of hot join B (F1): the peers in `live` keep one history, and a save agreed among them works.
void expect_one_history_and_a_save(RecoveryPeers& rig, const std::vector<std::uint32_t>& live, const std::uint32_t writer,
    const std::string& label) {
    const auto same_history = [&](const std::string& when) {
        for (const auto peer : live) expect(rig.games[peer]->history_base() == rig.games[live.front()]->history_base(),
            label + when + "peer " + std::to_string(peer) + " has the same history base");
    };
    same_history("before the save: ");
    const std::vector<LiveGameOrder> save{LiveGameOrder{{writer + 1}, galactic::SaveRequest{1, false, false, false}, {}}};
    std::optional<eawr::platform::AgreedGameSave> agreed;
    for (unsigned round = 0; round < 4000 && !agreed; ++round) {
        for (const auto peer : live)
            rig.step(peer, true, peer == writer && round == 0 ? std::span<const LiveGameOrder>(save) : std::span<const LiveGameOrder>{});
        agreed = rig.drivers[writer]->take_agreed_save();
    }
    expect(agreed.has_value() && !agreed->failure && !agreed->bytes.empty(),
        label + "the save is agreed" + (agreed && agreed->failure ? ": " + agreed->failure->message : std::string{}));
    std::uint64_t target = 0;
    for (const auto peer : live) target = std::max(target, rig.games[peer]->completed_tick() + 20);
    for (unsigned round = 0; round < 4000; ++round) {
        bool all = true;
        for (const auto peer : live) {
            rig.step(peer, rig.games[peer]->completed_tick() < target);
            all = all && rig.games[peer]->completed_tick() >= target;
        }
        if (all) break;
    }
    for (unsigned drain = 0; drain < 4; ++drain) for (const auto peer : live) rig.step(peer, false);
    same_history("after the save: ");
}
// The whole checkpoint each peer would write now is the same, byte for byte.
void expect_equal_checkpoints(const RecoveryPeers& rig, const std::vector<std::uint32_t>& live, const std::string& label) {
    const auto identities = eawr::checkpoint::game_identities(rig.setup);
    const auto first = require(eawr::checkpoint::save_game_checkpoint(*rig.games[live.front()], identities));
    for (const auto peer : live) {
        expect(rig.games[peer]->completed_tick() == rig.games[live.front()]->completed_tick(), label + "the peers stand on one tick");
        expect(require(eawr::checkpoint::save_game_checkpoint(*rig.games[peer], identities)) == first,
            label + "peer " + std::to_string(peer) + " would write the same checkpoint, byte for byte");
    }
}

// Hot join PR B (items 1, 4): a rejoin late in a campaign that nobody saved. The retained history is a few hundred ticks long and the
// campaign is far past it, so without a fresh base the return is refused (`log_too_old`); with it the returner is served a base taken
// when it asked, every survivor takes it at one agreed tick, and the three games agree afterwards. 3 and 4 players on 1/2/4/8 workers.
void recovery_fresh_base_contracts() {
    for (const auto count : {3U, 4U}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        const auto target = count - 1;
        const std::string label = "fresh base, " + std::to_string(count) + " players, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(count, workers, 16U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, target, 600);
        expect(!rig.games.front()->galaxy().seats()[target].active, label + "the survivors applied the departure");
        const auto asked_at = rig.games[0]->completed_tick();
        expect(asked_at >= 600, label + "the campaign is far past the tick-zero base and no save was taken");
        const auto outcome = rig.recover(0, asked_at + 500);
        {
            std::string tail;
            for (std::size_t at = rig.logs.size() > 14 ? rig.logs.size() - 14 : 0; at < rig.logs.size(); ++at) tail += " | " + rig.logs[at];
            expect(outcome == net::GalacticRecoveryRefusal::none, label + "the late rejoin succeeds (" + std::string(net::galactic_recovery_reason(outcome)) + ")" + (outcome == net::GalacticRecoveryRefusal::none ? "" : tail));
        }
        expect(rig.publications[target] == 1 && rig.publications[0] == 0 && rig.publications[1] == 0, label + "only the returner's game is replaced");
        const auto rows = rebase_rows(rig);
        expect(rows.size() == count - 1, label + "every survivor took the fresh base, the returner did not (" + std::to_string(rows.size()) + ")");
        std::set<std::uint32_t> seats;
        for (const auto& row : rows) { seats.insert(row.seat); expect(row.tick == rows.front().tick, label + "all survivors rebased at the same tick"); }
        expect(seats.size() == count - 1 && !seats.contains(target), label + "each survivor took it once");
        expect(!rows.empty() && rows.front().tick > asked_at, label + "the base tick lies ahead of every survivor at the request");
        rig.run(rig.games[0]->completed_tick() + 60);
        for (std::uint32_t peer = 0; peer < count; ++peer) {
            const auto view = rig.matches[peer]->view();
            expect(!rows.empty() && view.recovery_anchor && view.recovery_anchor->completed_tick >= rows.front().tick,
                label + "peer " + std::to_string(peer) + " keeps a log past the fresh base");
            expect(rig.games[peer]->state_sha256() == rig.games.front()->state_sha256(), label + "peer " + std::to_string(peer) + " agrees after the return");
            expect(rig.games[peer]->galaxy().seats()[target].active, label + "the returner's seat is active again");
            expect(!recovery_quarantined_view(view), label + "nobody left the match");
        }
        // The base is in memory: the survivors' own recording holds no save request, so no command table or replay row was added.
        const auto commands = rig.games[0]->record().commands;
        expect(std::none_of(commands.begin(), commands.end(), [](const auto& command) {
            return std::holds_alternative<galactic::SaveRequest>(command.payload);
        }), label + "no save request was recorded");
        {
            std::vector<std::uint32_t> all;
            for (std::uint32_t peer = 0; peer < count; ++peer) all.push_back(peer);
            expect_equal_checkpoints(rig, all, label);
            expect_one_history_and_a_save(rig, all, 1, label);
            expect_equal_checkpoints(rig, all, label + "after the save: ");
        }
        expect(rig.pipes.progress_sent[target] >= 1, label + "the returner reported its replay progress");
        expect(rig.rejected[target].empty() && rig.refused[0].empty(), label + "nothing was refused or rejected");
    }
}

// Review of hot join B (F1, first repro): the announcement of a fresh base never reaches one survivor. The attempt fails, and the
// survivors still keep one history: the next save is agreed and the next rejoin succeeds.
void recovery_partial_base_keeps_one_history_contracts() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const std::string label = "one survivor misses the base, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 16U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, 2, 300);
        rig.pipes.drop_rebase_to = 1;
        auto first = rig.matches[2]->request_recovery(0);
        const auto limit = rig.games[0]->completed_tick() + 600;
        for (std::uint64_t round = 0; round < 20'000 && first.wait_for(0ms) != std::future_status::ready; ++round) {
            for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < limit);
            std::this_thread::sleep_for(1ms);
        }
        expect(first.wait_for(0ms) == std::future_status::ready, label + "the attempt ends");
        if (first.wait_for(0ms) != std::future_status::ready) return;
        expect(first.get() != net::GalacticRecoveryRefusal::none, label + "the attempt is refused");
        const auto rows = rebase_rows(rig);
        expect(rows.size() == 1 && rows.front().seat == 0, label + "only the source took the base");
        rig.pipes.drop_rebase_to.reset();
        for (unsigned drain = 0; drain < 40; ++drain) for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, true);
        expect_one_history_and_a_save(rig, {0, 1}, 1, label);
        const auto outcome = rig.recover(0, rig.games[0]->completed_tick() + 600);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the next rejoin succeeds (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
        rig.run(rig.games[0]->completed_tick() + 40);
        expect_one_history_and_a_save(rig, {0, 1, 2}, 1, label + "after the rejoin: ");
        expect_equal_checkpoints(rig, {0, 1, 2}, label);
    }
}

// Review of hot join B (F1, second repro): two returners ask two sources at the same time, each announcement arrives after the other
// source announced its own, and each source takes its own base at another tick. One history, a working save, and both return.
void recovery_two_sources_keep_one_history_contracts() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const std::string label = "two sources at once, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(4, workers, 16U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, 3, 100, false);
        set_peer_links(rig, 2, false);
        for (unsigned round = 0; round < 40'000 && rig.matches[2]->view().phase != viewer::GalacticLanPhase::ended; ++round) {
            for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, peer == 2 || rig.games[peer]->completed_tick() < 200);
            rig.now += s_deadline_skip_ms;
        }
        for (unsigned round = 0; round < 4000 && (rig.games[0]->completed_tick() < 200 || rig.games[1]->completed_tick() < 200); ++round)
            for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, rig.games[peer]->completed_tick() < 200);
        set_peer_links(rig, 2, true); set_peer_links(rig, 3, true);
        rig.pipes.hold_rebases = true;
        const auto announced = [&](const std::size_t count) { return rebase_rows(rig, "recovery-rebase-announced").size() >= count; };
        auto first = rig.matches[2]->request_recovery(0);
        for (unsigned round = 0; round < 200 && !announced(1); ++round) for (std::uint32_t peer = 0; peer < 4; ++peer) rig.step(peer, peer < 2);
        for (unsigned round = 0; round < 8; ++round) for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, true);
        auto second = rig.matches[3]->request_recovery(1);
        for (unsigned round = 0; round < 200 && !announced(2); ++round) for (std::uint32_t peer = 0; peer < 4; ++peer) rig.step(peer, peer < 2);
        expect(announced(2), label + "both sources announced a base");
        if (!announced(2)) return;
        rig.pipes.release_rebases();
        const auto limit = rig.games[0]->completed_tick() + 200;
        for (std::uint64_t round = 0; round < 20'000 && !(first.wait_for(0ms) == std::future_status::ready
                && second.wait_for(0ms) == std::future_status::ready && rig.games[0]->completed_tick() >= limit); ++round) {
            for (std::uint32_t peer = 0; peer < 4; ++peer) rig.step(peer, peer < 2 && rig.games[peer]->completed_tick() < limit);
        }
        expect(first.wait_for(0ms) == std::future_status::ready && second.wait_for(0ms) == std::future_status::ready, label + "both attempts end");
        const auto rows = rebase_rows(rig);
        expect(rows.size() == 2 && rows[0].tick != rows[1].tick, label + "the two sources took bases at different ticks ("
            + std::to_string(rows.size()) + ")");
        expect_one_history_and_a_save(rig, {0, 1}, 1, label);
        auto outcome = rig.recover(0, rig.games[0]->completed_tick() + 600, 2);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the first returner is back (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
        outcome = rig.recover(1, rig.games[0]->completed_tick() + 600, 3);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the second returner is back (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
        rig.run(rig.games[0]->completed_tick() + 40);
        expect_one_history_and_a_save(rig, {0, 1, 2, 3}, 1, label + "after both returns: ");
        expect_equal_checkpoints(rig, {0, 1, 2, 3}, label);
    }
}

// Hot join PR B (item 4, S kept): the returner fails after the survivors announced the base and before the base tick. The survivors still
// take the base at the tick (the announcement binds everybody), nobody leaves, and a second request is served from that base.
void recovery_returner_fails_during_rebase_contracts() {
    for (const auto count : {3U, 4U}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        const auto target = count - 1;
        const std::string label = "returner fails at the base, " + std::to_string(count) + " players, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(count, workers, 16U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, target, 300);
        auto first = rig.matches[target]->request_recovery(0);
        for (std::uint64_t round = 0; round < 20'000 && !any_source_announced(rig); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 1000);
            std::this_thread::sleep_for(1ms);
        }
        expect(any_source_announced(rig), label + "the source announced a fresh base");
        if (!any_source_announced(rig)) return;
        const auto announced_at = rebase_rows(rig, "recovery-rebase-announced").front().tick;
        set_peer_links(rig, target, false); // the returner is gone before the base tick
        bool ended = false;
        for (std::uint64_t round = 0; round < 40'000 && !ended; ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < announced_at + 150);
            rig.now += s_deadline_skip_ms;
            ended = first.wait_for(0ms) == std::future_status::ready && rebase_rows(rig).size() == count - 1;
        }
        expect(ended, label + "the attempt ends and every survivor took the base");
        if (!ended) return;
        expect(first.get() != net::GalacticRecoveryRefusal::none, label + "the failed attempt is refused by name");
        const auto rows = rebase_rows(rig);
        for (const auto& row : rows) expect(row.tick == rows.front().tick, label + "the survivors still rebased at one tick");
        for (net::PeerIndex peer = 0; peer + 1 < count; ++peer) {
            expect(!recovery_quarantined_view(rig.matches[peer]->view()), label + "survivor " + std::to_string(peer) + " did not leave the match");
            expect(rig.games[peer]->completed_tick() >= announced_at + 100, label + "survivor " + std::to_string(peer) + " plays on");
            expect(rig.games[peer]->state_sha256() == rig.games.front()->state_sha256() || rig.games[peer]->completed_tick() != rig.games.front()->completed_tick(),
                label + "the survivors keep equal hashes");
            expect(rig.publications[peer] == 0, label + "no survivor swapped its game");
        }
        set_peer_links(rig, target, true);
        const auto outcome = rig.recover(0, rig.games[0]->completed_tick() + 500);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the next request succeeds (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
        rig.run(rig.games[0]->completed_tick() + 60);
        for (const auto& game : rig.games) expect(game->state_sha256() == rig.games.front()->state_sha256(), label + "all peers agree after the second attempt");
    }
}

// Hot join PR B (G2): the fence deadline follows the returner's replay progress. The returner's vote is kept back (it is still
// replaying) and its real reports are dropped; the test sends the reports itself. Reports that keep arriving hold the fence far past
// the plain timeout; the cap (four times the timeout from the fence) ends it even then; and without reports the attempt ends at the
// plain timeout. The survivors voted in all three, and in all three nobody leaves the match.
void recovery_fence_follows_progress_contracts() {
    enum class Mode { follows, capped, silent, deaf };
    for (const auto mode : {Mode::follows, Mode::capped, Mode::silent, Mode::deaf}) for (const auto workers : {1U, 2U}) {
        constexpr std::uint32_t count = 3, target = 2;
        constexpr std::uint64_t timeout = 2'000;
        const std::string label = std::string(mode == Mode::follows ? "progress moves the fence" : mode == Mode::capped ? "the cap ends a steady report"
                : mode == Mode::deaf ? "a voted survivor hears no report" : "no report")
            + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        // The returner keeps the long timeout of a slow replay; the survivors' deadline is the one under test.
        RecoveryPeers rig(count, workers, 16U * 1024U, timeout, true, std::optional<std::uint64_t>{600'000}); rig.run(20);
        drop_returner_for_rejoin(rig, target, 200);
        rig.pipes.drop_progress_from = target;
        const auto slow = rig.pipes.defer(target, 0, net::GalacticRecoveryStage::vote);
        const auto slow_too = rig.pipes.defer(target, 1, net::GalacticRecoveryStage::vote);
        auto result = rig.matches[target]->request_recovery(0);
        const auto fenced = [&] {
            return rig.pipes.votes_sent[0] != 0 && rig.pipes.votes_sent[1] != 0 && rig.pipes.held[slow].blocked && rig.pipes.held[slow_too].blocked;
        };
        for (std::uint64_t round = 0; round < 20'000 && !fenced(); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 2000);
            std::this_thread::sleep_for(1ms);
        }
        expect(fenced(), label + "the survivors hold their fence and voted; the returner's vote is on its way");
        if (!fenced()) return;
        const auto held_tick = rig.games[1]->completed_tick();
        const auto fence = rig.matches[target]->view().rejoin.fence_tick;
        expect(fence != 0 && fence > 3, label + "the returner knows the fence tick");
        const auto report = [&](const std::uint64_t replayed) {
            net::GalacticRecoveryControl control{1, fence, 0, target, net::GalacticRecoveryStage::progress, {}, {}};
            control.frontier.epoch = 1; control.frontier.completed_tick = replayed; control.frontier.lineage.fill(3); control.frontier.state.fill(4);
            const auto bytes = require(net::encode_galactic_recovery_control(control));
            const std::lock_guard lock(rig.pipes.mutex);
            for (const net::PeerIndex to : {0U, 1U})
                if (to == 0 || mode != Mode::deaf) rig.pipes.inbox_[to].push_back({target, bytes});
        };
        const auto began = rig.now;
        std::uint64_t replayed = 1, next_report = rig.now;
        const std::uint64_t reports_until = mode == Mode::silent ? 0 : mode == Mode::capped ? 7 * timeout : 3 * timeout;
        bool settled = false;
        std::uint64_t ended_after = 0;
        for (std::uint64_t round = 0; round < 80'000 && !settled; ++round) {
            if (rig.now - began < reports_until && rig.now >= next_report && replayed + 1 < fence) { report(replayed++); next_report = rig.now + timeout / 3; }
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < held_tick + 40);
            rig.now += s_deadline_skip_ms;
            if ((mode == Mode::follows || mode == Mode::deaf) && rig.now - began < 3 * timeout)
                expect(result.wait_for(0ms) != std::future_status::ready && rig.games[1]->completed_tick() == held_tick
                    && !recovery_quarantined_view(rig.matches[1]->view()),
                    label + "the survivors still hold the fence, and none left, while the reports move");
            settled = result.wait_for(0ms) == std::future_status::ready;
            if (settled) ended_after = rig.now - began;
        }
        expect(settled, label + "the attempt ends");
        if (!settled) return;
        if (mode == Mode::follows || mode == Mode::deaf) expect(ended_after >= 3 * timeout, label + "the fence outlived the plain timeout by far (" + std::to_string(ended_after) + " ms)");
        if (mode == Mode::capped) expect(ended_after <= 5 * timeout, label + "the cap ended it (" + std::to_string(ended_after) + " ms)");
        if (mode == Mode::silent) expect(ended_after <= 2 * timeout + 500, label + "without a report it ends at the plain timeout (" + std::to_string(ended_after) + " ms)");
        expect(result.get() != net::GalacticRecoveryRefusal::none, label + "the returner did not finish");
        rig.pipes.release(slow); rig.pipes.release(slow_too);
        for (std::uint64_t round = 0; round < 4000; ++round) {
            bool all = true;
            for (net::PeerIndex peer = 0; peer + 1 < count; ++peer) {
                rig.step(peer, rig.games[peer]->completed_tick() < held_tick + 40);
                all = all && rig.games[peer]->completed_tick() >= held_tick + 40;
            }
            rig.now += 1;
            if (all) break;
        }
        for (net::PeerIndex peer = 0; peer + 1 < count; ++peer) {
            expect(rig.games[peer]->completed_tick() >= held_tick + 40, label + "survivor " + std::to_string(peer) + " plays on");
            expect(!recovery_quarantined_view(rig.matches[peer]->view()), label + "survivor " + std::to_string(peer) + " did not leave the match");
            expect(rig.publications[peer] == 0, label + "no survivor swapped its game");
        }
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256() || rig.games[0]->completed_tick() != rig.games[1]->completed_tick(),
            label + "the survivors keep equal hashes");
    }
}

// #11316: the rebuild of a big mod's campaign takes longer than the 30 s progress deadline (74 to 79 s measured with Remake). It is
// work, not silence: the attempt goes on while the others play, the returner catches up in rounds while they still play, and the
// return completes. A rebuild that never ends is still cut, at its 10 minute limit; nobody else leaves, and the next request succeeds.
// Virtual time, 1/2/4/8 workers.
void recovery_slow_restore_contracts() {
    for (const bool endless : {false, true}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        constexpr std::uint32_t count = 3, target = 2;
        const std::string label = std::string(endless ? "endless restore" : "slow restore") + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(count, workers, 512U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, target, 200);
        rig.restore_gate->set(true);
        auto result = rig.matches[target]->request_recovery(0);
        const auto settled = [&] { return result.wait_for(0ms) == std::future_status::ready; };
        for (std::uint64_t round = 0; round < 20'000 && !rig.restore_gate->count() && !settled(); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 1000);
            std::this_thread::sleep_for(1ms);
        }
        expect(rig.restore_gate->count() == 1 && !settled(), label + "the returner holds the whole base and rebuilds it");
        if (rig.restore_gate->count() != 1 || settled()) return;
        const auto began = rig.now;
        const auto from_tick = rig.games[0]->completed_tick();
        const std::uint64_t hold = endless ? 700'000 : 90'000, skip = endless ? 250 : s_deadline_skip_ms, played = 1500;
        while (rig.now - began < hold && !settled()) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < from_tick + played);
            rig.now += skip;
        }
        const auto held = rig.now - began;
        for (net::PeerIndex peer = 0; peer < target; ++peer)
            expect(rig.games[peer]->completed_tick() >= from_tick + played && !recovery_quarantined_view(rig.matches[peer]->view()),
                label + "survivor " + std::to_string(peer) + " plays on during the restore");
        if (endless) {
            expect(settled(), label + "the incident's own limit ends it");
            if (!settled()) return;
            expect(result.get() != net::GalacticRecoveryRefusal::none, label + "the attempt is refused by name");
            expect(held >= 570'000 && held <= 610'000, label + "it ends at the 10 minute limit of the rebuild (" + std::to_string(held) + " ms)");
            expect(rig.publications == std::vector<std::uint32_t>(count, 0), label + "no game was replaced");
            rig.restore_gate->set(false);
            for (unsigned round = 0; round < 200; ++round) { for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, false); std::this_thread::sleep_for(1ms); }
            const auto again = rig.recover(0, rig.games[0]->completed_tick() + 500);
            expect(again == net::GalacticRecoveryRefusal::none, label + "the next request succeeds (" + std::string(net::galactic_recovery_reason(again)) + ")");
        } else {
            expect(!settled(), label + "the attempt outlives the 30 s progress deadline");
            if (settled()) { expect(false, label + "refused: " + std::string(net::galactic_recovery_reason(result.get()))); continue; }
            rig.restore_gate->set(false);
            const auto limit = rig.games[0]->completed_tick() + 10'000;
            for (std::uint64_t round = 0; round < 20'000 && !settled(); ++round) {
                for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < limit);
                std::this_thread::sleep_for(1ms);
            }
            expect(settled(), label + "the return settles after the restore");
            if (!settled()) return;
            const auto outcome = result.get();
            expect(outcome == net::GalacticRecoveryRefusal::none, label + "the player is back (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
            // The ticks played during the rebuild were replayed in rounds before the fence, not while the others stood still.
            const auto rounds = rebase_rows(rig, "recovery-follow"); const auto fences = rebase_rows(rig, "recovery-fence");
            expect(!rounds.empty() && fences.size() == 1 && rounds.front().tick < fences.front().tick,
                label + "the returner caught up in " + std::to_string(rounds.size()) + " rounds before one fence");
            // While the others play the ticks up to the fence the returner goes on, so that they are held for little.
            expect(!rounds.empty() && !fences.empty() && rounds.back().tick > fences.back().tick,
                label + "the rounds go on after the fence is named");
        }
        rig.run(std::max({rig.games[0]->completed_tick(), rig.games[1]->completed_tick(), rig.games[2]->completed_tick()}));
        for (unsigned tick = 0; tick < 60; ++tick) {
            rig.run(rig.games[0]->completed_tick() + 1);
            for (const auto& game : rig.games)
                expect(game->completed_tick() == rig.games.front()->completed_tick() && game->state_sha256() == rig.games.front()->state_sha256(),
                    label + "all peers agree on tick " + std::to_string(rig.games.front()->completed_tick()) + " after the return");
        }
        expect(rig.publications[target] == 1 && rig.publications[0] == 0 && rig.publications[1] == 0, label + "only the returner's game is replaced");
        for (const auto& match : rig.matches) expect(!recovery_quarantined_view(match->view()), label + "nobody left the match");
        expect_equal_checkpoints(rig, {0, 1, 2}, label);
        expect_one_history_and_a_save(rig, {0, 1, 2}, 1, label);
        expect_equal_checkpoints(rig, {0, 1, 2}, label + "after the save: ");
    }
}

// #11427: two players ask the same source, and both requests are their first, so they carry the same number. The answer to the second
// one names that player, and a busy source costs it no attempt.
// - The rejoin loads when the desync is diagnosed: that rejoin cannot be agreed any more (the diverged player has to vote on it), so
//   the source lets it go and repairs the diverged player at once, however long the rejoin's rebuild takes. The player diverges before
//   the rejoin's base is taken (its own base is then wrong as well) or after it. The same holds when another player serves the rejoin
//   than the one the diverged player asks, and when the player that serves it is the diverged one.
// - The repair loads when the player presses Rejoin: it is told so at once and gets in by itself after the repair, however long that is.
void recovery_of_two_players_at_once_contracts() {
    enum class Order { diverged_after_the_base, diverged_before_the_base, other_source, diverged_source, repair_first };
    for (const auto order : {Order::diverged_after_the_base, Order::diverged_before_the_base, Order::other_source, Order::diverged_source, Order::repair_first})
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        constexpr std::uint32_t returner = 3;
        const std::uint32_t diverged = order == Order::diverged_source ? 0 : 2;
        const bool repair_first = order == Order::repair_first;
        const std::string label = std::string(repair_first ? "a rejoin during a repair" : order == Order::diverged_after_the_base
                ? "a repair during a rejoin" : order == Order::diverged_before_the_base ? "a repair during a rejoin, diverged before its base"
                : order == Order::other_source ? "a repair by another source than the rejoin's" : "a repair of the rejoin's source") + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(4, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 150, true); // the product's comparison: every 150 ticks
        rig.run(20); drop_returner_for_rejoin(rig, returner, 160, order != Order::other_source);
        const auto link = [&](const std::uint32_t peer) { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.links_[returner][peer] = rig.pipes.links_[peer][returner] = true; };
        if (order == Order::other_source) { link(1); link(2); } // the rejoin goes to player 1, the repair to player 0
        rig.restore_gate->only = repair_first ? diverged : returner;
        rig.restore_gate->set(true);
        std::uint64_t froze_at = 0;
        const auto drive = [&](const std::uint64_t ms = 36) {
            for (std::uint32_t peer = 0; peer < 4; ++peer) rig.step(peer, peer != returner || rig.publications[returner]);
            rig.now += ms;
            std::this_thread::sleep_for(1ms);
            if (!froze_at && rig.matches[1]->view().reason == viewer::GalacticLanReason::desync) froze_at = rig.now;
        };
        const auto diverge = [&] {
            require(rig.games[diverged]->submit({{rig.games[diverged]->completed_tick(), {1}, 999}, galactic::DebugSetPlanetOwner{rig.setup.planets.front().id, 3}}));
        };
        std::future<net::GalacticRecoveryRefusal> press;
        if (repair_first) {
            diverge();
            for (unsigned round = 0; round < 3000 && !rig.restore_gate->count(); ++round) drive();
            expect(froze_at && rig.restore_gate->count() == 1, label + "the diverged player's repair is loading");
            if (!froze_at || !rig.restore_gate->count()) continue;
            press = rig.matches[returner]->request_rejoin();
            const auto pressed_at = rig.now;
            while (rig.now - pressed_at < 5'000 && press.wait_for(0ms) != std::future_status::ready) drive();
            const bool answered = press.wait_for(0ms) == std::future_status::ready;
            expect(answered && press.get() == net::GalacticRecoveryRefusal::busy, label + "the player who presses Rejoin hears at once that the source is busy");
            while (rig.now - pressed_at < 40'000) drive(250); // longer than eight attempts with their pauses
            expect(!rig.publications[diverged] && !rig.publications[returner], label + "nobody's game is replaced while the repair loads");
            rig.restore_gate->set(false);
            for (unsigned round = 0; round < 1000 && !rig.publications[diverged]; ++round) drive();
            expect(rig.publications[diverged] == 1, label + "the diverged player is repaired (it says '" + rig.matches[diverged]->view().recovery_refusal + "')");
        } else {
            if (order == Order::diverged_before_the_base) diverge();
            press = rig.matches[returner]->request_rejoin();
            for (unsigned round = 0; round < 3000 && !rig.restore_gate->count(); ++round) drive();
            expect(!froze_at && rig.restore_gate->count() == 1 && rebase_rows(rig).size() == 3, label + "the rejoin is loading and every survivor took its base");
            if (froze_at || !rig.restore_gate->count()) continue;
            if (order == Order::other_source) link(0);
            if (order != Order::diverged_before_the_base) diverge();
            for (unsigned round = 0; round < 3000 && !(froze_at && (rig.publications[diverged] || rig.now - froze_at > 10'000)); ++round) drive();
            expect(froze_at && rig.publications[diverged] == 1, label + "the diverged player is repaired while the rejoin's rebuild still runs (it says '"
                + rig.matches[diverged]->view().recovery_refusal + "')");
            rig.restore_gate->set(false);
        }
        if (!rig.publications[diverged]) continue;
        for (unsigned round = 0; round < 3000 && !rig.publications[returner]; ++round) drive();
        expect(rig.publications[returner] == 1, label + "the player who pressed Rejoin once gets back in after it (it says '" + rig.matches[returner]->view().recovery_refusal + "')");
        if (!rig.publications[returner]) continue;
        std::uint64_t goal = 0;
        for (const auto& game : rig.games) goal = std::max(goal, game->completed_tick());
        rig.run(goal + 170); // past the next comparison
        for (std::uint32_t peer = 0; peer < 4; ++peer)
            expect(rig.games[peer]->completed_tick() == rig.games[0]->completed_tick() && rig.games[peer]->state_sha256() == rig.games[0]->state_sha256()
                && !recovery_quarantined_view(rig.matches[peer]->view()), label + "all four agree afterwards, player " + std::to_string(peer));
        for (std::uint32_t peer = 0; peer < returner; ++peer)
            expect(peer == diverged || rig.publications[peer] == 0, label + "player " + std::to_string(peer) + " keeps its running game");
    }
}

// #11316: a catch-up round that stands still is a stuck player, not a slow one. It ends after the ordinary 30 s without progress, not
// at the 30 minute limit of the attempt; the players who stayed are never held for it, and the next request succeeds.
void recovery_stuck_catch_up_contracts() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        constexpr std::uint32_t count = 3, target = 2;
        const std::string label = "stuck catch-up, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(count, workers, 512U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, target, 200);
        rig.restore_gate->set(true);
        auto result = rig.matches[target]->request_recovery(0);
        const auto settled = [&] { return result.wait_for(0ms) == std::future_status::ready; };
        for (std::uint64_t round = 0; round < 20'000 && !rig.restore_gate->count() && !settled(); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < 1000);
            std::this_thread::sleep_for(1ms);
        }
        expect(rig.restore_gate->count() == 1 && !settled(), label + "the returner rebuilds the base");
        if (rig.restore_gate->count() != 1 || settled()) return;
        // Enough is played meanwhile for a catch-up round; its replay then stops for good after 100 ticks.
        const auto missed = rig.games[0]->completed_tick() + 600;
        for (std::uint64_t round = 0; round < 5000 && rig.games[0]->completed_tick() < missed; ++round)
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target);
        rig.restore_gate->stop_replay_after(100);
        rig.restore_gate->set(false);
        for (std::uint64_t round = 0; round < 20'000 && !rig.restore_gate->replay_stopped() && !settled(); ++round) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target);
            std::this_thread::sleep_for(1ms);
        }
        expect(rig.restore_gate->replay_stopped() && !settled(), label + "the replay of the round stands still");
        if (!rig.restore_gate->replay_stopped() || settled()) return;
        const auto began = rig.now;
        const auto from_tick = rig.games[0]->completed_tick();
        while (rig.now - began < 120'000 && !settled()) {
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target);
            rig.now += 50;
        }
        const auto ended_after = rig.now - began;
        expect(settled(), label + "the attempt ends");
        if (!settled()) return;
        expect(result.get() != net::GalacticRecoveryRefusal::none, label + "it is refused by name");
        expect(ended_after >= 25'000 && ended_after <= 35'000, label + "it ends after 30 s without progress (" + std::to_string(ended_after) + " ms)");
        expect(!rebase_rows(rig, "recovery-follow").empty() && rebase_rows(rig, "recovery-fence").empty(), label + "it stood still in a round, before any fence");
        for (net::PeerIndex peer = 0; peer < target; ++peer)
            expect(rig.games[peer]->completed_tick() >= from_tick + 300 && !recovery_quarantined_view(rig.matches[peer]->view()) && rig.publications[peer] == 0,
                label + "survivor " + std::to_string(peer) + " was never held");
        rig.restore_gate->stop_replay_after(std::numeric_limits<std::uint64_t>::max());
        for (unsigned round = 0; round < 200; ++round) { for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, false); std::this_thread::sleep_for(1ms); }
        const auto again = rig.recover(0, rig.games[0]->completed_tick() + 500);
        expect(again == net::GalacticRecoveryRefusal::none, label + "the next request succeeds (" + std::string(net::galactic_recovery_reason(again)) + ")");
        rig.run(rig.games[0]->completed_tick() + 60);
        expect_equal_checkpoints(rig, {0, 1, 2}, label);
    }
}

// Review of #11420 (F1): the first round after the fence's announcement can be the longest replay of the return. Everybody's 30 s fence
// deadline runs by then, so everybody must hear that the returner moves; else a player who stayed cancels a return that succeeds.
// That round takes over 45 s here while the others stand at the fence tick. Virtual time, 1/2/4/8 workers.
void recovery_slow_round_after_the_fence_contracts() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        constexpr std::uint32_t count = 3, target = 2;
        const std::string label = "slow round after the fence, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(count, workers, 512U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, target, 200);
        rig.restore_gate->set(true);
        auto result = rig.matches[target]->request_recovery(0);
        const auto settled = [&] { return result.wait_for(0ms) == std::future_status::ready; };
        // The others play 120 ticks past the base: a gap short enough for a fence at once, long enough for a slow round after it.
        const auto drive_until = [&](const std::uint64_t past_base, const auto& done) {
            for (std::uint64_t round = 0; round < 20'000 && !done() && !settled(); ++round) {
                const auto taken = rebase_rows(rig);
                const auto limit = taken.empty() ? std::uint64_t{1000} : taken.front().tick + past_base;
                for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target && rig.games[peer]->completed_tick() < limit);
                std::this_thread::sleep_for(1ms);
            }
            return done() && !settled();
        };
        const auto played = [&] {
            const auto taken = rebase_rows(rig);
            return !taken.empty() && rig.games[0]->completed_tick() == taken.front().tick + 120 && rig.games[1]->completed_tick() == taken.front().tick + 120;
        };
        const bool rebuilding = drive_until(120, [&] { return rig.restore_gate->count() == 1 && played(); });
        expect(rebuilding, label + "the returner rebuilds the base while the others play on");
        if (!rebuilding) return;
        rig.restore_gate->stop_replay_after(0);
        rig.restore_gate->set(false);
        const bool fenced = drive_until(120, [&] { return !rebase_rows(rig, "recovery-fence").empty() && !rebase_rows(rig, "recovery-follow").empty(); });
        expect(fenced, label + "the fence is named and a round follows it");
        if (!fenced) return;
        const auto fence_tick = rebase_rows(rig, "recovery-fence").front().tick;
        expect(rebase_rows(rig, "recovery-follow").front().tick >= fence_tick, label + "no round came before the fence");
        // Two ticks a second: the round needs about a minute, the others reach the fence tick at once and wait there.
        const auto began = rig.now;
        std::uint64_t next_ticks = rig.now;
        while (rig.now - began < 45'000 && !settled()) {
            if (rig.now >= next_ticks) {
                for (unsigned wait = 0; wait < 5000 && !rig.restore_gate->replay_stopped(); ++wait) std::this_thread::sleep_for(1ms);
                rig.restore_gate->stop_replay_after(1); // the waiting tick and one more
                next_ticks += 1000;
            }
            for (net::PeerIndex peer = 0; peer < count; ++peer) rig.step(peer, peer != target);
            rig.now += s_deadline_skip_ms;
        }
        expect(!settled(), label + "nobody cancels the return while the returner moves (" + std::to_string(rig.now - began) + " ms)");
        if (settled()) {
            expect(false, label + "refused: " + std::string(net::galactic_recovery_reason(result.get())));
            rig.restore_gate->stop_replay_after(std::numeric_limits<std::uint64_t>::max());
            continue;
        }
        expect(rebase_rows(rig, "recovery-follow").size() == 1, label + "it is still the first round after the fence");
        const auto held_at = rig.games[0]->completed_tick();
        expect(held_at > fence_tick && rig.games[1]->completed_tick() == held_at, label + "the others wait at the fence tick");
        rig.restore_gate->stop_replay_after(std::numeric_limits<std::uint64_t>::max());
        static_cast<void>(drive_until(1'000'000, settled));
        expect(settled(), label + "the return settles");
        if (!settled()) return;
        const auto outcome = result.get();
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the player is back (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
        if (outcome != net::GalacticRecoveryRefusal::none) continue;
        rig.run(std::max({rig.games[0]->completed_tick(), rig.games[1]->completed_tick(), rig.games[2]->completed_tick()}) + 60);
        for (const auto& game : rig.games) expect(game->state_sha256() == rig.games.front()->state_sha256(), label + "equal hashes after the return");
        expect(rig.publications[target] == 1 && rig.publications[0] == 0 && rig.publications[1] == 0, label + "only the returner's game is replaced");
        for (const auto& match : rig.matches) expect(!recovery_quarantined_view(match->view()), label + "nobody left the match");
        expect_equal_checkpoints(rig, {0, 1, 2}, label);
    }
}

// An agreed save of the players who stayed replaces their recovery base. The return under way goes on: the returner replays across
// the save and takes the same base from its own game. Saves during the rebuild, during a catch-up round, in both (two in the rebuild)
// and between the fence and its tick; with two players the host saves alone. Virtual time, 1/2/4/8 workers.
RecoveryFixture two_player_ai_turns();
void recovery_save_during_return_contracts() {
    enum class When { rebuild, round, both, fence, alone };
    for (const auto when : {When::rebuild, When::round, When::both, When::fence, When::alone}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        const bool alone = when == When::alone;
        const std::uint32_t count = alone ? 2U : 3U, target = count - 1, writer = alone ? 0U : 1U;
        const std::string label = std::string(when == When::rebuild ? "save during the rebuild" : when == When::round ? "save during a round"
            : when == When::both ? "saves during the rebuild and a round" : when == When::fence ? "save before the fence tick" : "the host of two saves")
            + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(count, workers, 512U * 1024U, 30'000, true, {}, false, 10, false, alone, {}, alone ? two_player_ai_turns() : RecoveryFixture{});
        rig.run(20);
        drop_returner_for_rejoin(rig, target, 200);
        const auto carried = [&] { return rebase_rows(rig, "recovery-carry-save").size(); };
        const auto tail = [&] {
            std::string text = " [last logs:";
            for (std::size_t at = rig.logs.size() > 16 ? rig.logs.size() - 16 : 0; at < rig.logs.size(); ++at) text += " | " + rig.logs[at];
            return text + "]";
        };
        rig.restore_gate->set(true);
        auto result = rig.matches[target]->request_recovery(0);
        const auto settled = [&] { return result.wait_for(0ms) == std::future_status::ready; };
        const auto drive = [&](const std::uint64_t limit, std::span<const LiveGameOrder> orders = {}) {
            for (std::uint32_t peer = 0; peer < count; ++peer)
                rig.step(peer, peer != target && rig.games[peer]->completed_tick() < limit, peer == writer ? orders : std::span<const LiveGameOrder>{});
        };
        const auto drive_until = [&](const auto& done) {
            for (unsigned round = 0; round < 20'000 && !done() && !settled(); ++round) { drive(1'000'000); std::this_thread::sleep_for(1ms); }
            return done();
        };
        // One agreed save of the survivors; the players who stayed go on afterwards.
        const auto save = [&](const std::string& where) {
            const std::vector<LiveGameOrder> order{LiveGameOrder{{writer + 1}, galactic::SaveRequest{1, false, false, false}, {}}};
            const auto before = carried();
            std::optional<eawr::platform::AgreedGameSave> agreed;
            for (unsigned round = 0; round < 4000 && !agreed; ++round) {
                drive(1'000'000, round == 0 ? std::span<const LiveGameOrder>(order) : std::span<const LiveGameOrder>{});
                agreed = rig.drivers[writer]->take_agreed_save();
            }
            expect(agreed && !agreed->failure && !agreed->bytes.empty(), label + where + "the save is agreed" + tail());
            expect(carried() == before + 1 && !settled(), label + where + "the return goes on across it" + tail());
        };
        expect(drive_until([&] { return rig.restore_gate->count() == 1; }) && !settled(), label + "the returner rebuilds the base" + tail());
        if (rig.restore_gate->count() != 1 || settled()) return;
        const auto play = [&](const std::uint64_t ticks) {
            const auto to = rig.games[0]->completed_tick() + ticks;
            for (unsigned round = 0; round < 10'000 && rig.games[0]->completed_tick() < to; ++round) drive(to);
        };
        std::size_t saves = 0;
        play(150);
        if (when != When::round && when != When::fence) { save("in the rebuild: "); ++saves; play(150); }
        if (when == When::both || alone) { save("again in the rebuild: "); ++saves; play(150); }
        if (when == When::round || when == When::both) rig.restore_gate->stop_replay_after(60);
        rig.restore_gate->set(false);
        if (when == When::round || when == When::both) {
            expect(drive_until([&] { return rig.restore_gate->replay_stopped(); }) && !settled(), label + "the returner is in the middle of a round" + tail());
            if (settled()) return;
            save("in the round: "); ++saves;
            rig.restore_gate->stop_replay_after(std::numeric_limits<std::uint64_t>::max());
        }
        if (when == When::fence) {
            expect(drive_until([&] { return !rebase_rows(rig, "recovery-fence").empty(); }) && !settled(), label + "the fence is named" + tail());
            if (settled()) return;
            save("before the fence tick: "); ++saves;
        }
        expect(drive_until(settled), label + "the return settles" + tail());
        if (!settled()) return;
        const auto outcome = result.get();
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the player is back at the first request ("
            + std::string(net::galactic_recovery_reason(outcome)) + ")" + tail());
        if (outcome != net::GalacticRecoveryRefusal::none) continue;
        expect(carried() == saves && rebase_rows(rig, "recovery-fence").size() == 1, label + "every save was carried and one fence held");
        // The writer's line waits for its disk write; the publication of the return must not swallow it.
        for (std::uint32_t peer = 0; peer < target; ++peer) {
            const auto lines = std::count_if(rig.logs.begin(), rig.logs.end(), [&](const std::string& line) {
                return line.find("EAWR-SAVE-0201 seat=" + std::to_string(peer) + ' ') != std::string::npos;
            });
            expect(static_cast<std::size_t>(lines) == saves, label + "peer " + std::to_string(peer) + " logged each of the " + std::to_string(saves)
                + " agreed saves (" + std::to_string(lines) + " lines)");
        }
        std::vector<std::uint32_t> all; std::uint64_t latest = 0;
        for (std::uint32_t peer = 0; peer < count; ++peer) { all.push_back(peer); latest = std::max(latest, rig.games[peer]->completed_tick()); }
        rig.run(latest);
        const auto anchor = rig.matches[0]->view().recovery_anchor;
        expect(anchor && anchor->completed_tick > 200, label + "the survivors hold the base of the save");
        for (const auto& match : rig.matches) expect(match->view().recovery_anchor == anchor, label + "everybody holds the same base");
        for (const auto peer : all) expect(rig.games[peer]->history_base() == rig.games[0]->history_base(), label + "everybody has the same history base");
        expect_equal_checkpoints(rig, all, label + "at the return: ");
        for (unsigned tick = 0; tick < 60; ++tick) {
            rig.run(rig.games[0]->completed_tick() + 1);
            for (const auto& game : rig.games)
                expect(game->completed_tick() == rig.games[0]->completed_tick() && game->state_sha256() == rig.games[0]->state_sha256(),
                    label + "all peers agree on every tick after the return");
        }
        expect(rig.publications[target] == 1 && rig.publications[0] == 0, label + "only the returner's game is replaced");
        for (const auto& match : rig.matches) expect(!recovery_quarantined_view(match->view()), label + "nobody left the match");
        for (const std::uint32_t by : {target, 0U}) expect_one_history_and_a_save(rig, all, by, label + "writer " + std::to_string(by) + ": ");
        expect_equal_checkpoints(rig, all, label + "after two more saves: ");
    }
}

// #11426: a save asked for on each of the last ticks before the fence. Its own tick lies about one input delay after it takes effect, so
// it can lie before the fence, at it or after it. Up to the fence the save goes first and the return carries it. After the fence nobody
// could reach it, while the return's last log would wait for it: then the return goes first and the save is agreed right after it.
// Either way both succeed at once, long before any deadline. Player 0 leads the save and serves the return; both players ask in turn.
void recovery_save_at_the_fence_contracts() {
    constexpr std::uint32_t count = 3, target = 2;
    const std::uint64_t delay = net::SetupOffer{}.input_delay;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        unsigned save_first = 0, return_first = 0;
        for (std::uint64_t before = 1; before <= 2 * delay + 5; ++before) {
            const std::uint32_t writer = before % 2;
            const std::string label = "save asked " + std::to_string(before) + " ticks before the fence by player " + std::to_string(writer)
                + ", workers " + std::to_string(workers) + ": ";
            s_scenario = label;
            RecoveryPeers rig(count, workers, 512U * 1024U, 30'000); rig.run(20);
            drop_returner_for_rejoin(rig, target, 100);
            auto result = rig.matches[target]->request_recovery(0);
            const auto settled = [&] { return result.wait_for(0ms) == std::future_status::ready; };
            const auto drive = [&](const std::uint64_t limit, std::span<const LiveGameOrder> orders = {}) {
                for (std::uint32_t peer = 0; peer < count; ++peer)
                    rig.step(peer, (peer != target || rig.publications[target]) && rig.games[peer]->completed_tick() < limit,
                        peer == writer ? orders : std::span<const LiveGameOrder>{});
            };
            std::uint64_t fence = 0;
            for (unsigned round = 0; round < 20'000 && !fence && !settled(); ++round) {
                drive(1'000'000); std::this_thread::sleep_for(1ms);
                fence = rig.matches[target]->view().rejoin.fence_tick;
            }
            expect(fence != 0 && !settled(), label + "the fence is named");
            if (!fence || settled()) return;
            const auto at = fence - before;
            expect(rig.games[0]->completed_tick() <= at && rig.games[1]->completed_tick() <= at, label + "the match has not come that far yet");
            for (unsigned round = 0; round < 1'000 && !(rig.games[0]->completed_tick() == at && rig.games[1]->completed_tick() == at); ++round) drive(at);
            expect(rig.games[0]->completed_tick() == at && rig.games[1]->completed_tick() == at && !settled(), label + "everybody stands where the save is asked");
            if (settled()) return;

            const std::vector<LiveGameOrder> order{LiveGameOrder{{writer + 1}, galactic::SaveRequest{1, false, false, false}, {}}};
            const auto asked_at = rig.now;
            bool ask = true;
            unsigned refusals = 0;
            std::optional<eawr::platform::AgreedGameSave> agreed;
            while (rig.now - asked_at < 20'000 && !(agreed && settled())) { // no deadline of the save or of the return is shorter than 30 s
                drive(1'000'000, ask ? std::span<const LiveGameOrder>(order) : std::span<const LiveGameOrder>{});
                ask = false;
                if (auto answer = rig.drivers[writer]->take_agreed_save()) {
                    if (answer->failure && answer->retry) { ask = true; ++refusals; } // the live session asks again with the same request
                    else agreed = std::move(answer);
                }
                std::this_thread::sleep_for(1ms);
            }
            expect(settled(), label + "the return does not wait for a deadline");
            expect(agreed && !agreed->failure && !agreed->bytes.empty(), label + "the save is agreed without waiting for one"
                + (agreed && agreed->failure ? ": " + agreed->failure->message : std::string{}));
            if (!settled() || !agreed || agreed->failure) return;
            const auto outcome = result.get();
            expect(outcome == net::GalacticRecoveryRefusal::none && rebase_rows(rig, "recovery-fence").size() == 1,
                label + "the player is back at the first request (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
            expect(refusals <= 1 && rig.refused[0].empty() && rig.refused[1].empty(), label + "the save is asked for again at most once and never refused for good");
            expect((agreed->completed_tick <= fence) == (rebase_rows(rig, "recovery-carry-save").size() == 1), label + "a save up to the fence is carried into the return");
            expect(refusals == 0 || agreed->completed_tick > fence, label + "a save that was let go follows the return");
            ++(agreed->completed_tick <= fence ? save_first : return_first);

            std::uint64_t latest = 0;
            for (const auto& game : rig.games) latest = std::max(latest, game->completed_tick());
            rig.run(latest + 30);
            const auto anchor = rig.matches[0]->view().recovery_anchor;
            for (std::uint32_t peer = 0; peer < count; ++peer) {
                expect(rig.games[peer]->completed_tick() == rig.games[0]->completed_tick() && rig.games[peer]->state_sha256() == rig.games[0]->state_sha256()
                    && rig.games[peer]->history_base() == rig.games[0]->history_base(), label + "all three share one history, player " + std::to_string(peer));
                expect(anchor && rig.matches[peer]->view().recovery_anchor == anchor && !recovery_quarantined_view(rig.matches[peer]->view()),
                    label + "player " + std::to_string(peer) + " plays on with the same base");
            }
            expect(rig.publications[target] == 1 && rig.publications[0] == 0 && rig.publications[1] == 0, label + "only the returner's game is replaced");
        }
        expect(save_first > 0 && return_first > 0, "saves at the fence, workers " + std::to_string(workers) + ": both orders happened");
    }
}

// The base a returner kept does not matter for a return that is served a fresh one, also not when a save is carried across: here it
// names a later tick than the source has and another state, as a player that diverged may. Only the source's side runs.
void recovery_save_over_a_foreign_anchor_contracts() {
    for (const auto workers : {1U, 4U}) {
        const std::string label = "a save during the return of a player with a foreign base, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 512U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, 2, 200);
        const auto own = rig.matches[0]->view().recovery_anchor;
        expect(own.has_value(), label + "the source holds a base");
        if (!own) return;
        auto foreign = *own; foreign.completed_tick = 5000; foreign.state.fill(9);
        require(rig.transports[2]->send(0, require(net::encode_galactic_recovery_request({foreign, {3}, 1}))));
        const auto drive = [&](std::span<const LiveGameOrder> orders = {}) {
            for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, rig.games[peer]->completed_tick() < 1000, peer == 1 ? orders : std::span<const LiveGameOrder>{});
        };
        for (unsigned round = 0; round < 4000 && rebase_rows(rig, "recovery-serve").empty(); ++round) drive();
        expect(rebase_rows(rig, "recovery-serve").size() == 1, label + "a fresh base is served");
        const std::vector<LiveGameOrder> order{LiveGameOrder{{2}, galactic::SaveRequest{1, false, false, false}, {}}};
        std::optional<eawr::platform::AgreedGameSave> agreed;
        for (unsigned round = 0; round < 4000 && !agreed; ++round) {
            drive(round == 0 ? std::span<const LiveGameOrder>(order) : std::span<const LiveGameOrder>{});
            agreed = rig.drivers[1]->take_agreed_save();
        }
        expect(agreed && !agreed->failure, label + "the save is agreed");
        expect(rebase_rows(rig, "recovery-carry-save").size() == 1, label + "the return goes on across it (refusal '"
            + rig.matches[0]->view().recovery_refusal + "')");
    }
}

// #11178: the mid-match recovery checkpoint is paced like the lobby's save transfer. The source limits the returner's link while
// the checkpoint is on the wire, and no other link; the return ends as it does unpaced.
void recovery_transfer_is_paced_contracts() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const std::string label = "paced recovery transfer, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 16U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, 2, 200);
        rig.pipes.rate_control = true;
        const auto asked_at = rig.games[0]->completed_tick();
        expect(rig.recover(0, asked_at + 300) == net::GalacticRecoveryRefusal::none, label + "the return succeeds");
        const auto logged = [&](const std::string_view reason, const std::string_view detail) {
            return std::any_of(rig.logs.begin(), rig.logs.end(), [&](const std::string& line) {
                return line.find("event=recovery-transfer") != std::string::npos
                    && line.find("reason=" + std::string(reason)) != std::string::npos && line.find(detail) != std::string::npos;
            });
        };
        expect(logged("first-chunk", "controlled=yes"), label + "the pacer controls the returner's link");
        expect(logged("chunk-ack", "ping_ms=7"), label + "the pacer reads the real link's statistics");
        expect(logged("floor-released", "peer=1"), label + "the link's bounds come back when the returner has the file");
        {
            const std::lock_guard lock(rig.pipes.mutex);
            expect(rig.pipes.rate_limits.size() == 1 && rig.pipes.rate_limits.contains({0, 2}), label + "only the source's link to the returner was limited");
        }
        expect(!rig.pipes.limited(0, 2), label + "no link stays limited");
        for (unsigned step = 0; step < 40; ++step) {
            rig.run(rig.games[0]->completed_tick() + 1);
            for (std::uint32_t peer = 1; peer < 3; ++peer)
                expect(rig.games[peer]->completed_tick() == rig.games[0]->completed_tick()
                    && rig.games[peer]->state_sha256() == rig.games[0]->state_sha256(), label + "equal hashes on every tick after the return");
        }
        const std::vector<std::uint32_t> all{0, 1, 2};
        expect_equal_checkpoints(rig, all, label);
        expect_one_history_and_a_save(rig, all, 1, label);
    }
}

// #11178: an attempt that ends while the checkpoint is on the wire leaves no limited link behind and no pointer into the dropped
// incident: the returner's link closes, the returner goes silent until the source gives up, the source's live session ends, or its
// match is destroyed outright.
void recovery_abort_releases_the_paced_link_contracts() {
    enum class Cut { link_closed, silent, session_ended, destroyed };
    for (const auto cut : {Cut::link_closed, Cut::silent, Cut::session_ended, Cut::destroyed}) for (const auto workers : {1U, 4U}) {
        const std::string label = std::string(cut == Cut::link_closed ? "the returner's link closes" : cut == Cut::silent
                ? "the returner goes silent" : cut == Cut::session_ended ? "the source's session ends" : "the source's match is destroyed")
            + " mid-transfer, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 16U * 1024U, 30'000); rig.run(20);
        drop_returner_for_rejoin(rig, 2, 200);
        rig.pipes.rate_control = true;
        const auto goal = rig.games[0]->completed_tick() + 1'000'000; // the survivors never run out of ticks to play
        const auto pending = rig.matches[2]->request_recovery(0);
        const auto drive = [&](const std::uint32_t peers) {
            for (std::uint32_t peer = 0; peer < peers; ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < goal);
            std::this_thread::sleep_for(1ms);
        };
        for (unsigned round = 0; round < 20'000 && !rig.pipes.limited(0, 2); ++round) drive(3);
        expect(rig.pipes.limited(0, 2), label + "the transfer limits the returner's link");
        if (!rig.pipes.limited(0, 2)) continue;
        // From here the returner is not stepped: no acknowledgement arrives and the transfer stays on the wire.
        for (unsigned round = 0; round < 5; ++round) drive(2);
        expect(rig.pipes.limited(0, 2), label + "the link stays limited while the transfer waits");
        if (cut == Cut::session_ended || cut == Cut::destroyed) {
            if (cut == Cut::session_ended) rig.drivers[0]->session_ended();
            else { rig.matches[0].reset(); rig.drivers[0].reset(); }
            expect(!rig.pipes.limited(0, 2), label + "the link's bounds are back");
            continue;
        }
        if (cut == Cut::link_closed) set_peer_links(rig, 2, false);
        for (unsigned round = 0; round < 8'000 && rig.pipes.limited(0, 2); ++round) { rig.now += s_deadline_skip_ms; drive(2); }
        expect(!rig.pipes.limited(0, 2), label + "the source gives up and the link's bounds are back");
        const auto from = rig.games[0]->completed_tick();
        for (unsigned round = 0; round < 8'000 && rig.games[0]->completed_tick() < from + 40; ++round) drive(2);
        expect(rig.games[0]->completed_tick() >= from + 40 && !recovery_quarantined_view(rig.matches[0]->view())
            && !recovery_quarantined_view(rig.matches[1]->view()), label + "the survivors play on");
    }
}

// #10113: a fresh base that reached only some survivors leaves them on different recovery bases. The next return is one that finds the
// match waiting or frozen (the returner has not departed): a stalled peer, or the diverged one of a diagnosed desync. It gets a base
// taken for it, at a tick every survivor reaches, so it succeeds; the player whose attempt failed can return after it.
void recovery_after_a_partial_base_contracts() {
    for (const bool diagnosed : {false, true}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        const std::string label = std::string(diagnosed ? "a desync" : "a stall") + " after a partly delivered base, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(4, workers, 16U * 1024U, 30'000); rig.run(20);
        const std::vector<std::uint32_t> active{0, 1, 2}, all{0, 1, 2, 3};
        const auto reach = [&](const std::uint64_t tick) {
            const auto there = [&] { return std::all_of(active.begin(), active.end(), [&](const auto peer) { return rig.games[peer]->completed_tick() >= tick; }); };
            for (unsigned round = 0; round < 20'000 && !there(); ++round) {
                for (const auto peer : active) rig.step(peer, rig.games[peer]->completed_tick() < tick);
                std::this_thread::sleep_for(1ms);
            }
            for (unsigned drain = 0; drain < 4; ++drain) for (const auto peer : active) rig.step(peer, false);
            return there();
        };
        drop_returner_for_rejoin(rig, 3, 100);
        rig.pipes.drop_rebase_to = 1;
        auto first = rig.matches[3]->request_recovery(0);
        const auto limit = rig.games[0]->completed_tick() + 600;
        for (std::uint64_t round = 0; round < 20'000 && first.wait_for(0ms) != std::future_status::ready; ++round) {
            for (const auto peer : all) rig.step(peer, peer != 3 && rig.games[peer]->completed_tick() < limit);
            std::this_thread::sleep_for(1ms);
        }
        const bool ended = first.wait_for(0ms) == std::future_status::ready;
        expect(ended && first.get() != net::GalacticRecoveryRefusal::none, label + "the attempt with the lost announcement is refused");
        if (!ended) return;
        std::set<std::uint32_t> took;
        for (const auto& row : rebase_rows(rig)) took.insert(row.seat);
        expect(took == std::set<std::uint32_t>{0, 2}, label + "two of the three survivors hold the new base");
        rig.pipes.drop_rebase_to.reset();
        set_peer_links(rig, 3, false); // that player is away again
        for (unsigned drain = 0; drain < 40; ++drain) for (const auto peer : active) rig.step(peer, false);
        const auto from = std::max({rig.games[0]->completed_tick(), rig.games[1]->completed_tick(), rig.games[2]->completed_tick()});
        expect(reach(from + 5), label + "the survivors play on after the failed attempt");
        if (diagnosed) {
            require(rig.games[2]->submit({{rig.games[2]->completed_tick(), {1}, 999}, galactic::DebugSetPlanetOwner{rig.setup.planets.front().id, 3}}));
            expect(reach(from + 60) && rig.publications[2] == 1, label + "the diverged peer is restored from the majority");
        } else {
            for (unsigned stall = 0; stall < 12; ++stall) for (const auto peer : {0U, 1U}) rig.step(peer, true);
            const auto outcome = rig.recover(0, from + 60, 2);
            expect(outcome == net::GalacticRecoveryRefusal::none, label + "the stalled peer returns (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
            expect(rig.publications[2] == 1, label + "the stalled peer's game is replaced once");
        }
        expect(rig.publications[0] == 0 && rig.publications[1] == 0, label + "the survivors keep their running games");
        const auto after = std::max({rig.games[0]->completed_tick(), rig.games[1]->completed_tick(), rig.games[2]->completed_tick()});
        for (std::uint64_t tick = after; tick < after + 30; ++tick) {
            const bool reached = reach(tick);
            expect(reached, label + "the match goes on after the return");
            if (!reached) return;
            for (const auto peer : active) expect(rig.games[peer]->state_sha256() == rig.games[0]->state_sha256(), label + "equal hashes on every tick after the return");
        }
        expect_equal_checkpoints(rig, active, label);
        expect_one_history_and_a_save(rig, active, 1, label);
        set_peer_links(rig, 3, true);
        const auto outcome = rig.recover(0, rig.games[0]->completed_tick() + 600, 3);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the first player returns as well (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
        rig.run(rig.games[0]->completed_tick() + 40);
        expect_equal_checkpoints(rig, all, label + "all four: ");
    }
}

// #10113: a fresh base also reaches a player that has diverged unnoticed (the product compares hashes every 150 ticks), and it takes that
// base from its own wrong state. The return fails on the vote. When the desync is diagnosed, that player is still repaired from the
// majority: its repair gets a base of its own, so what it kept does not matter. The return is a stalled player's, or a departed
// player's Rejoin whose source is the diverged one. That Rejoin has its fence at a tick the frozen match never reaches, so the repair
// first waits until the attempt runs out at the 30 s fence timeout.
void recovery_over_a_hidden_divergence_contracts() {
    for (const bool rejoin : {false, true}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        if (rejoin && workers % 3 != 1) continue; // 1 and 4 workers
        const std::string label = std::string(rejoin ? "a rejoin" : "a stalled return") + " over a hidden divergence, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        const std::uint32_t diverged = rejoin ? 0 : 2;
        RecoveryPeers rig(4, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 150, true);
        const auto diverge = [&] {
            require(rig.games[diverged]->submit({{rig.games[diverged]->completed_tick(), {1}, 999}, galactic::DebugSetPlanetOwner{rig.setup.planets.front().id, 3}}));
        };
        const auto returned = [&] { return rig.publications[3] != 0; };
        if (rejoin) {
            rig.run(20); drop_returner_for_rejoin(rig, 3, 160); diverge();
            for (unsigned round = 0; round < 2000 && rig.games[0]->completed_tick() < 223; ++round) for (std::uint32_t peer = 0; peer < 4; ++peer) rig.step(peer, peer != 3);
            static_cast<void>(rig.matches[3]->request_rejoin());
        } else {
            rig.run(170); diverge(); rig.run(180);
            for (unsigned stall = 0; stall < 12; ++stall) for (const auto peer : {0U, 1U, 2U}) rig.step(peer, true);
            const auto outcome = rig.recover(0, 1000, 3);
            expect(outcome == net::GalacticRecoveryRefusal::state_hash, label + "the return is refused by the vote (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
            set_peer_links(rig, 3, false);
        }
        std::uint64_t froze_at = 0;
        const std::uint64_t limit = rejoin ? 75'000 : 10'000;
        const auto drive = [&] {
            for (std::uint32_t peer = 0; peer < (rejoin ? 4U : 3U); ++peer) rig.step(peer, peer != 3 || returned());
            rig.now += 36;
            std::this_thread::sleep_for(1ms);
        };
        for (unsigned round = 0; round < 6000 && !rig.publications[diverged] && !(froze_at && rig.now - froze_at > limit); ++round) {
            drive();
            if (!froze_at && rig.matches[1]->view().reason == viewer::GalacticLanReason::desync) froze_at = rig.now;
        }
        std::cout << label << "repaired " << (rig.publications[diverged] ? std::to_string(rig.now - froze_at) + " ms after the diagnosis" : std::string("never")) << '\n';
        std::set<std::uint32_t> took;
        for (const auto& row : rebase_rows(rig)) took.insert(row.seat);
        expect(froze_at && took.contains(diverged), label + "the diverged player took a base before the desync was diagnosed");
        expect(rig.publications[diverged] == 1, label + "the diverged player is repaired after the diagnosis (it says '" + rig.matches[diverged]->view().recovery_refusal + "')");
        if (!rig.publications[diverged]) continue;
        const std::vector<std::uint32_t> stayed{0, 1, 2};
        const auto goal = std::max({rig.games[0]->completed_tick(), rig.games[1]->completed_tick(), rig.games[2]->completed_tick()}) + 170; // past the next comparison
        const auto there = [&] { return std::all_of(stayed.begin(), stayed.end(), [&](const auto peer) { return rig.games[peer]->completed_tick() >= goal; }); };
        for (unsigned round = 0; round < 6000 && !there(); ++round) {
            for (std::uint32_t peer = 0; peer < (rejoin ? 4U : 3U); ++peer) rig.step(peer, (peer != 3 || returned()) && rig.games[peer]->completed_tick() < goal);
            rig.now += 36;
            std::this_thread::sleep_for(1ms);
        }
        expect(there(), label + "the match goes on after the repair");
        for (const auto peer : stayed) expect(rig.games[peer]->completed_tick() == rig.games[0]->completed_tick()
            && rig.games[peer]->state_sha256() == rig.games[0]->state_sha256() && !recovery_quarantined_view(rig.matches[peer]->view()), label + "all three agree after the repair");
        expect(rig.publications[1] == 0 && rig.publications[diverged] == 1, label + "only the diverged player's game was replaced");
    }
}

// #11593: a player can stall short of a tick whose hashes are compared, with input sealed past it. Nobody passes that comparison without
// its hash, so the fresh base is taken where the match really stops. Every distance to the comparison (each 10 ticks here), with
// both kinds of comparison: the one that holds everybody at its tick, and the one that lets the match run on by the input delay.
void recovery_of_a_stall_near_a_comparison_contracts() {
    for (const bool deferred : {false, true}) for (std::uint64_t stalled_at = 40; stalled_at < 50; ++stalled_at) {
        const std::size_t workers = stalled_at % 2 ? 1 : 4;
        const std::string label = std::string(deferred ? "deferred" : "immediate") + " comparison, stalled at tick " + std::to_string(stalled_at) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, deferred);
        rig.run(stalled_at);
        for (unsigned stall = 0; stall < 12; ++stall) for (const auto peer : {0U, 1U}) rig.step(peer, true);
        expect(rig.games[2]->completed_tick() == stalled_at && rig.games[0]->completed_tick() == rig.games[1]->completed_tick()
            && rig.games[0]->completed_tick() < stalled_at + 12, label + "the match waits for the stalled peer");
        const auto outcome = rig.recover(0, 100, 2);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the stalled peer returns (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
        if (outcome != net::GalacticRecoveryRefusal::none) return; // each failure costs the whole completeness timeout
        rig.run(100);
        expect(rig.publications == std::vector<std::uint32_t>{0, 0, 1}, label + "only the returner's game is replaced");
        expect_equal_checkpoints(rig, {0, 1, 2}, label);
    }
}

// #10113: a stalled peer of three returns although the source's history has long expired: it gets a base of its own. A log budget too small for
// any catch-up refuses by name, and the match goes on.
void recovery_over_an_expired_history_contracts() {
    for (const auto workers : {1U, 4U}) {
        const std::string label = "expired history, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 16U * 1024U); rig.run(600); // about 370 empty ticks fit
        for (unsigned stall = 0; stall < 12; ++stall) for (const auto peer : {0U, 1U}) rig.step(peer, true);
        const auto outcome = rig.recover(0, 700);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the stalled peer returns (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
        rig.run(720);
        expect(rig.publications == std::vector<std::uint32_t>{0, 0, 1}, label + "only the returner's game is replaced");
        for (const auto& game : rig.games) expect(game->state_sha256() == rig.games[0]->state_sha256(), label + "all players agree after it");
        expect_equal_checkpoints(rig, {0, 1, 2}, label);
    }
    RecoveryPeers rig(3, 1, 44); rig.run(20);
    const auto outcome = rig.recover(0, 100);
    expect(outcome == net::GalacticRecoveryRefusal::limit, "a log budget no catch-up fits in has a named refusal (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
    rig.run(140);
    expect(rig.publications == std::vector<std::uint32_t>{0, 0, 0}, "that refusal never publishes a partial owner");
    for (const auto& game : rig.games) expect(game->state_sha256() == rig.games[0]->state_sha256(), "all players agree after that refusal");
}

// The co-op child campaign with the least movement rules an ordinary fleet order needs.
galactic::GalacticSetup coop_child_setup_with_movement() {
    auto setup = coop_child_setup();
    const auto one = math::Fixed::from_integer(1).value();
    setup.rules.maximum_fleet_movement_distance = math::Fixed{}; // the authored routes only
    std::set<galactic::TypeId> types;
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) types.insert(member.type);
    setup.fleet_control.emplace(); setup.movement.emplace();
    setup.movement->mode_modifier = one;
    for (const auto type : types) {
        setup.fleet_control->types.push_back({type, false, true, false});
        setup.movement->types.push_back({type, one, one, 0, true, false, false, false});
    }
    for (const auto& player : setup.players) {
        setup.movement->players.push_back({player.player_id, one, one, false});
        for (const auto& planet : setup.planets) setup.movement->access.push_back({player.player_id, planet.id, true, false});
    }
    for (const auto& planet : setup.planets) setup.movement->planets.push_back({planet.id, one, false});
    return setup;
}

// A return, then orders of an AI seat and a space battle against the AI faction, with equal whole-game hashes on every tick, the
// battle's own included. The campaign AI itself needs game data, so its orders are given here through its own way in (the engine
// command source every peer runs); in the battle the tactical AI host plays its side.
void recovery_then_ai_orders_and_a_battle_contracts() {
    for (const bool away : {true, false}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        const std::string label = std::string(away ? "a rejoin" : "a stalled return") + ", then an AI turn and a battle, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(3, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false, {}, {coop_child_setup_with_movement(), {}, {}});
        const std::vector<std::uint32_t> all{0, 1, 2};
        rig.run(20);
        if (away) drop_returner_for_rejoin(rig, 2, 100);
        else for (unsigned stall = 0; stall < 12; ++stall) for (const auto peer : {0U, 1U}) rig.step(peer, true);
        const auto outcome = rig.recover(0, rig.games[0]->completed_tick() + 300);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the return succeeds (" + std::string(net::galactic_recovery_reason(outcome)) + ")");
        if (outcome != net::GalacticRecoveryRefusal::none) return;
        rig.run(std::max({rig.games[0]->completed_tick(), rig.games[1]->completed_tick(), rig.games[2]->completed_tick()}) + 1);
        const auto advance = [&] {
            rig.run(rig.games[0]->completed_tick() + 1);
            for (const auto peer : all) expect(rig.games[peer]->completed_tick() == rig.games[0]->completed_tick()
                && rig.games[peer]->state_sha256() == rig.games[0]->state_sha256(), label + "equal hashes on tick " + std::to_string(rig.games[0]->completed_tick()));
        };
        // The AI turn: faction 3's fleet leaves along a trade route.
        const auto fleet = std::find_if(rig.setup.fleets.begin(), rig.setup.fleets.end(), [](const auto& row) { return row.owner == 3; });
        const auto route = std::find_if(rig.setup.routes.begin(), rig.setup.routes.end(), [&](const auto& row) { return row.from == fleet->orbit || row.to == fleet->orbit; });
        expect(route != rig.setup.routes.end(), label + "the AI fleet has a route");
        if (route == rig.setup.routes.end()) return;
        const auto turn = rig.games[0]->completed_tick() + 2;
        rig.engine = [&](const galactic::GalacticSetup&, const std::uint64_t tick) {
            std::vector<galactic::GameCommand> orders;
            if (tick == turn) orders.push_back({{tick, {6}, 9000}, galactic::MoveFleet{fleet->id, {fleet->orbit, route->from == fleet->orbit ? route->to : route->from}, {}}});
            return orders;
        };
        for (unsigned tick = 0; tick < 12; ++tick) advance();
        for (const auto peer : all) {
            const auto snapshot = rig.games[peer]->galaxy().snapshot();
            const auto moved = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& row) { return row.id == fleet->id; });
            expect(moved != snapshot->fleets().end() && (moved->motion.transit || moved->orbit != fleet->orbit), label + "the AI's fleet is on its way on peer " + std::to_string(peer));
        }
        // The battle: staged at one agreed tick on every peer, armed, with the tactical AI on the other side.
        const auto services = child_services(rig.setup, false, false, 450, true, true, false, false, false, true);
        for (const auto& game : rig.games) require(services->configure(*game));
        bool opened = false, ready = false, over = false;
        for (unsigned tick = 0; tick < 2000 && !over; ++tick) {
            advance();
            const auto* conflict = rig.games[0]->conflict();
            if (conflict && rig.games[0]->battle()) {
                opened = true;
                for (const auto peer : all) expect(rig.games[peer]->battle() && rig.games[peer]->battle()->state_sha256() == rig.games[0]->battle()->state_sha256(),
                    label + "the battle is the same on every peer");
                if (!ready) {
                    ready = true;
                    const auto id = conflict->id;
                    for (const auto peer : all) {
                        const std::array<LiveGameOrder, 1> here{{{{peer + 1}, galactic::BattleViewReady{id}, {}}}};
                        rig.step(peer, false, here);
                    }
                }
            } else over = opened;
        }
        expect(opened && over, label + (opened ? "the battle ends" : "the battle opens"));
        if (!over) return;
        for (const auto& game : rig.games) expect(game->latest_tactical_result() != nullptr, label + "the battle came back with a result");
        for (unsigned tick = 0; tick < 30; ++tick) advance();
        expect_equal_checkpoints(rig, all, label);
        expect_one_history_and_a_save(rig, all, 1, label);
    }
}

// Hot join D1: two players, one campaign. The host always keeps the campaign when the guest's connection is lost; the guest's match
// freezes with Rejoin and "continue alone".
enum class TwoPlayerCut { both, from_host, from_guest, silent };
void cut_two_players(RecoveryPeers& rig, const TwoPlayerCut cut, const bool up) {
    const std::lock_guard lock(rig.pipes.mutex);
    if (cut == TwoPlayerCut::silent) { rig.pipes.silent_[1] = !up; return; } // every link still reads open
    if (up || cut != TwoPlayerCut::from_guest) rig.pipes.links_[0][1] = up;
    if (up || cut != TwoPlayerCut::from_host) rig.pipes.links_[1][0] = up;
}
std::string two_player_state(const RecoveryPeers& rig) {
    std::string text = " [";
    for (std::uint32_t peer = 0; peer < rig.games.size(); ++peer) {
        const auto view = rig.matches[peer]->view();
        text += "peer " + std::to_string(peer) + " tick " + std::to_string(rig.games[peer]->completed_tick()) + " phase "
            + std::to_string(static_cast<int>(view.phase)) + " reason " + std::to_string(static_cast<int>(view.reason)) + " stage "
            + std::to_string(static_cast<int>(view.rejoin.stage)) + " offered " + std::to_string(view.rejoin.offered) + " alone "
            + std::to_string(view.rejoin.can_continue_alone) + " why '" + view.rejoin.unavailable + "' refusal '" + view.recovery_refusal
            + "' code '" + view.diagnostic_code + "' '" + view.message + "'; ";
    }
    for (std::size_t at = rig.logs.size() > 12 ? rig.logs.size() - 12 : 0; at < rig.logs.size(); ++at) text += " | " + rig.logs[at];
    return text + "]";
}
// The connection breaks at the current tick. The host plays on to `tick`, the guest's match freezes with its two choices.
void drop_guest_of_two(RecoveryPeers& rig, const TwoPlayerCut cut, const std::uint64_t tick, const std::string& label) {
    cut_two_players(rig, cut, false);
    const auto settled = [&] {
        return rig.matches[1]->view().phase == viewer::GalacticLanPhase::ended && rig.games[0]->completed_tick() >= tick;
    };
    for (unsigned round = 0; round < 40'000 && !settled(); ++round) {
        rig.step(0, rig.games[0]->completed_tick() < tick); rig.step(1, true);
        rig.now += s_deadline_skip_ms;
    }
    for (unsigned drain = 0; drain < 4; ++drain) { rig.step(0, false); rig.step(1, true); }
    const auto host = rig.matches[0]->view(), guest = rig.matches[1]->view();
    const auto said = two_player_state(rig);
    expect(rig.games[0]->completed_tick() >= tick && host.phase == viewer::GalacticLanPhase::departed
        && viewer::galactic_lan_gameplay_enabled(host), label + "the host plays on" + said);
    expect(host.departed == std::vector<eawr::sim::SeatId>{{2}} && host.departed_lost == host.departed && !host.split && host.recovery_anchor
        && host.recovery_refusal.empty(), label + "the host names the lost player and keeps its base and history, with no split" + said);
    expect(!rig.games[0]->galaxy().seats()[1].active, label + "the guest's seat is free");
    expect(guest.phase == viewer::GalacticLanPhase::ended && !viewer::galactic_lan_gameplay_enabled(guest)
        && (guest.reason == viewer::GalacticLanReason::link_lost || guest.reason == viewer::GalacticLanReason::stalled),
        label + "the guest's match freezes as a lost connection" + said);
    expect(guest.rejoin.offered && guest.rejoin.can_continue_alone && guest.rejoin.unavailable.empty() && guest.departed.empty() && !guest.split,
        label + "the guest is offered Rejoin and continue alone" + said);
    const auto stands = rig.games[1]->completed_tick();
    for (unsigned round = 0; round < 40; ++round) rig.step(1, true);
    expect(rig.games[1]->completed_tick() == stands && stands < tick, label + "a frozen guest runs no tick");
}
// One Rejoin press of the guest, with the host playing on until the attempt ends.
net::GalacticRecoveryRefusal rejoin_guest_of_two(RecoveryPeers& rig, const std::string& label) {
    auto result = rig.matches[1]->request_rejoin();
    const auto limit = rig.games[0]->completed_tick() + 600;
    for (unsigned round = 0; round < 20'000 && result.wait_for(0ms) != std::future_status::ready; ++round) {
        rig.step(0, rig.games[0]->completed_tick() < limit); rig.step(1, false);
        std::this_thread::sleep_for(1ms);
    }
    if (result.wait_for(0ms) != std::future_status::ready) throw std::runtime_error(label + "the Rejoin press never ended" + two_player_state(rig));
    for (unsigned drain = 0; drain < 4; ++drain) for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, false);
    return result.get();
}
void expect_one_campaign_of_two(RecoveryPeers& rig, const std::string& label, const std::uint32_t returns = 1, const bool saves = true) {
    const auto host = rig.matches[0]->view(), guest = rig.matches[1]->view();
    const auto said = two_player_state(rig);
    expect(rig.publications[1] == returns && rig.publications[0] == 0, label + "only the guest's game is replaced");
    expect(host.phase == viewer::GalacticLanPhase::running && guest.phase == viewer::GalacticLanPhase::running && host.departed.empty()
        && guest.departed.empty() && !host.split && !guest.split, label + "both players are in the one match again" + said);
    expect(host.departed_lost.empty() && guest.departed_lost.empty() && guest.waiting_for.empty(), label + "nobody is named as lost or waited for any more" + said);
    expect(guest.rejoin.synced_count == returns && !guest.rejoin.offered && !guest.rejoin.can_continue_alone, label + "the return is counted, no choice is left" + said);
    const std::vector<std::uint32_t> all{0, 1};
    // Without a return only the host's game retained the network state of the shared base (RecoveryPeers captures it once), so the raw
    // bytes are compared after the saves, which make both retain it. The state hashes below are compared on every tick either way.
    if (returns) expect_equal_checkpoints(rig, all, label + "at the return: ");
    for (unsigned step = 0; step < 60; ++step) {
        rig.run(rig.games[0]->completed_tick() + 1);
        expect(rig.games[0]->completed_tick() == rig.games[1]->completed_tick() && rig.games[0]->state_sha256() == rig.games[1]->state_sha256(),
            label + "equal hashes on every tick after the return");
    }
    const auto host_anchor = rig.matches[0]->view().recovery_anchor, guest_anchor = rig.matches[1]->view().recovery_anchor;
    expect(host_anchor && guest_anchor && *host_anchor == *guest_anchor, label + "both keep the same base lineage, tick and state");
    expect(rig.games[0]->galaxy().seats()[1].active && rig.games[1]->galaxy().seats()[1].active, label + "the guest holds the seat again");
    if (returns) expect_equal_checkpoints(rig, all, label + "60 ticks later: ");
    if (!saves) return;
    for (const std::uint32_t writer : {1U, 0U}) expect_one_history_and_a_save(rig, all, writer, label + "writer " + std::to_string(writer) + ": ");
    expect_equal_checkpoints(rig, all, label + "after two saves: ");
}
RecoveryFixture two_player_ai_turns() {
    RecoveryFixture fixture;
    // The computer player's turns, as the engine source gives them on every peer: from the tick alone, never over the wire.
    fixture.engine = [](const galactic::GalacticSetup& setup, const std::uint64_t tick) {
        std::vector<galactic::GameCommand> commands;
        if (tick % 8 == 5) commands.push_back({{tick, {5}, 9000 + tick},
            galactic::DebugSetPlanetOwner{setup.planets[tick / 8 % setup.planets.size()].id, tick % 16 == 5 ? 3U : 2U}});
        return commands;
    };
    return fixture;
}
constexpr std::uint64_t two_player_timeout = 4'000;

// The guest asks while the host still waits for it: the host gives it up first and answers busy, so no base is served with the guest
// still in the match. What the host plays on alone during the rebuild is caught up in rounds, like for any other returner, not at a
// fence that holds the host for all of it. Virtual time, 1/2/4/8 workers.
void two_player_dropped_during_the_rebuild() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const std::string label = "two players, dropped during the rebuild, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(2, workers, 512U * 1024U, 30'000, true, {}, false, 10, false, true, {}, two_player_ai_turns());
        rig.run(20);
        for (unsigned stall = 0; stall < 12; ++stall) rig.step(0, true);
        expect(rig.games[0]->galaxy().seats()[1].active, label + "the host still waits for the guest");
        rig.restore_gate->set(true);
        const auto stood = rig.games[0]->completed_tick();
        expect(rig.recover(0, stood + 40) == net::GalacticRecoveryRefusal::busy, label + "the first request only gives the guest up" + two_player_state(rig));
        rig.run(stood + 40, false);
        expect(!rig.games[0]->galaxy().seats()[1].active && !rig.restore_gate->count(), label + "the guest departed and no base was served" + two_player_state(rig));
        auto result = rig.matches[1]->request_recovery(0);
        const auto settled = [&] { return result.wait_for(0ms) == std::future_status::ready; };
        for (unsigned round = 0; round < 10'000 && !rig.restore_gate->count() && !settled(); ++round) {
            rig.step(0, true); rig.step(1, false);
            std::this_thread::sleep_for(1ms);
        }
        expect(rig.restore_gate->count() == 1 && !settled(),
            label + "the guest rebuilds the fresh base" + two_player_state(rig));
        if (rig.restore_gate->count() != 1 || settled()) return;
        const auto began = rig.now;
        const auto from_tick = rig.games[0]->completed_tick();
        constexpr std::uint64_t played = 1500;
        while (rig.now - began < 120'000 && !settled()) {
            rig.step(0, rig.games[0]->completed_tick() < from_tick + played); rig.step(1, false);
            rig.now += s_deadline_skip_ms;
        }
        expect(!settled() && rig.games[0]->completed_tick() >= from_tick + played && !rig.games[0]->galaxy().seats()[1].active
            && rig.matches[0]->view().phase == viewer::GalacticLanPhase::departed,
            label + "the host plays on during the rebuild" + two_player_state(rig));
        if (settled()) return;
        rig.restore_gate->set(false);
        const auto limit = rig.games[0]->completed_tick() + 10'000;
        for (unsigned round = 0; round < 20'000 && !settled(); ++round) {
            rig.step(0, rig.games[0]->completed_tick() < limit); rig.step(1, false);
            std::this_thread::sleep_for(1ms);
        }
        expect(settled(), label + "the return settles after the rebuild" + two_player_state(rig));
        if (!settled()) return;
        const auto outcome = result.get();
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the guest is back (" + std::string(net::galactic_recovery_reason(outcome)) + ")" + two_player_state(rig));
        const auto rounds = rebase_rows(rig, "recovery-follow"); const auto fences = rebase_rows(rig, "recovery-fence");
        expect(!rounds.empty() && fences.size() == 1, label + "the guest caught up in " + std::to_string(rounds.size()) + " rounds before "
            + std::to_string(fences.size()) + " fence(s)");
        if (outcome != net::GalacticRecoveryRefusal::none) continue;
        rig.run(std::max(rig.games[0]->completed_tick(), rig.games[1]->completed_tick()));
        expect_one_campaign_of_two(rig, label);
    }
}

void two_player_drop_and_return() {
    for (const auto cut : {TwoPlayerCut::both, TwoPlayerCut::silent, TwoPlayerCut::from_host, TwoPlayerCut::from_guest}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        if ((cut == TwoPlayerCut::from_host || cut == TwoPlayerCut::from_guest) && workers % 3 != 1) continue; // 1 and 4 workers
        const std::string label = std::string("two players, ") + (cut == TwoPlayerCut::both ? "both ways cut" : cut == TwoPlayerCut::silent ? "silent links"
            : cut == TwoPlayerCut::from_host ? "host to guest cut" : "guest to host cut") + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, two_player_timeout, true, {}, false, 10, false, true, {}, two_player_ai_turns());
        rig.run(20);
        drop_guest_of_two(rig, cut, 80, label);
        auto by_host = rig.matches[0]->request_rejoin();
        expect(by_host.wait_for(0ms) == std::future_status::ready && by_host.get() == net::GalacticRecoveryRefusal::unavailable
            && !rig.matches[0]->view().rejoin.can_continue_alone, label + "the host has nothing to return to");
        rig.matches[0]->continue_alone(); // not a choice of the host's: nothing happens
        cut_two_players(rig, cut, true);
        const auto outcome = rejoin_guest_of_two(rig, label);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the guest returns (" + std::string(net::galactic_recovery_reason(outcome)) + ")" + two_player_state(rig));
        if (outcome != net::GalacticRecoveryRefusal::none) continue;
        const auto rows = rebase_rows(rig);
        expect(rows.size() == 1 && rows.front().seat == 0 && rows.front().tick > 80, label + "the host alone took the fresh base");
        expect_one_campaign_of_two(rig, label);
        if (cut != TwoPlayerCut::both || workers > 2) continue;
        // The same match drops and returns once more, on the cores the first return built.
        drop_guest_of_two(rig, cut, rig.games[0]->completed_tick() + 60, label + "second drop: ");
        cut_two_players(rig, cut, true);
        expect(rejoin_guest_of_two(rig, label) == net::GalacticRecoveryRefusal::none, label + "the guest returns a second time" + two_player_state(rig));
        expect_one_campaign_of_two(rig, label + "second return: ", 2);
    }
}

// Away far longer than the retained history, with and without a save by the host meanwhile.
void two_player_long_absence() {
    for (const bool saved : {false, true}) for (const auto workers : {1U, 8U}) {
        const std::string label = std::string("two players, long absence") + (saved ? " and a host save" : "") + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(2, workers, 16U * 1024U, two_player_timeout, true, {}, false, 10, false, true, {}, two_player_ai_turns());
        rig.run(20);
        drop_guest_of_two(rig, TwoPlayerCut::both, 600, label);
        if (saved) expect_one_history_and_a_save(rig, {0}, 0, label + "the host saves alone: ");
        cut_two_players(rig, TwoPlayerCut::both, true);
        const auto outcome = rejoin_guest_of_two(rig, label);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the guest returns (" + std::string(net::galactic_recovery_reason(outcome)) + ")" + two_player_state(rig));
        if (outcome == net::GalacticRecoveryRefusal::none) expect_one_campaign_of_two(rig, label);
    }
}

// The host's save barrier is open when the connection breaks: the host has committed it, the guest never hears the release.
void two_player_drop_inside_a_save() {
    for (const bool alone : {false, true}) for (const auto workers : {1U, 4U}) {
        const std::string label = std::string("two players, drop inside a save, ") + (alone ? "continue alone" : "rejoin") + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, two_player_timeout, true, {}, false, 10, false, true);
        rig.run(20);
        rig.pipes.hold_release_from = 0;
        const std::vector<LiveGameOrder> save{LiveGameOrder{{1}, galactic::SaveRequest{1, false, false, false}, {}}};
        const auto committed = [&] { const std::lock_guard lock(rig.pipes.mutex); return !rig.pipes.held_release.empty(); };
        for (unsigned round = 0; round < 4000 && !committed(); ++round)
            for (std::uint32_t peer = 0; peer < 2; ++peer)
                rig.step(peer, true, peer == 0 && round == 0 ? std::span<const LiveGameOrder>(save) : std::span<const LiveGameOrder>{});
        expect(committed(), label + "the host committed the save, its release is on the way");
        const auto agreed = rig.drivers[0]->take_agreed_save();
        expect(agreed && !agreed->failure && !agreed->bytes.empty(), label + "the host has its save");
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.hold_release_from.reset(); rig.pipes.held_release.clear(); }
        drop_guest_of_two(rig, TwoPlayerCut::both, rig.games[0]->completed_tick() + 60, label);
        if (alone) {
            rig.matches[1]->continue_alone();
            const auto from = rig.games[1]->completed_tick();
            for (unsigned round = 0; round < 4000 && rig.games[1]->completed_tick() < from + 60; ++round) rig.step(1, true);
            expect(rig.games[1]->completed_tick() >= from + 60 && rig.matches[1]->view().split, label + "the guest leaves the open barrier and plays on" + two_player_state(rig));
            continue;
        }
        cut_two_players(rig, TwoPlayerCut::both, true);
        const auto outcome = rejoin_guest_of_two(rig, label);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the guest returns on the newer base (" + std::string(net::galactic_recovery_reason(outcome)) + ")" + two_player_state(rig));
        if (outcome == net::GalacticRecoveryRefusal::none) expect_one_campaign_of_two(rig, label);
    }
}

// A battle is running when the guest drops and still when they are back.
void two_player_return_in_a_battle() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const std::string label = "two players, battle, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryFixture fixture;
        fixture.setup = multiplayer_child_setup(3);
        fixture.setup->seat_control.emplace();
        for (const auto& player : fixture.setup->players)
            fixture.setup->seat_control->controllers.push_back({player.player_id,
                player.player_id <= 2 ? galactic::FactionControl::human : galactic::FactionControl::ai, galactic::FactionControl::ai, {}, {}});
        fixture.services = [](const galactic::GalacticSetup& setup) { return child_services(setup, false, true); };
        RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, two_player_timeout, true, {}, false, 10, false, true, {}, std::move(fixture));
        rig.run(10);
        const auto* pending = rig.games[0]->pending_conflict();
        expect(pending != nullptr, label + "the battle vote is open");
        if (!pending) return;
        const auto conflict = pending->id;
        const auto order = [&](const std::uint32_t peer, const galactic::CommandPayload& payload) {
            const std::array<LiveGameOrder, 1> orders{{{{peer + 1}, payload, {}}}};
            rig.step(peer, false, orders);
        };
        order(1, galactic::BattleChoice{conflict, true});
        rig.run(20);
        for (const std::uint32_t peer : {0U, 1U}) order(peer, galactic::BattleViewReady{conflict});
        rig.run(40);
        expect(rig.games[0]->battle() && rig.games[1]->battle() && rig.games[0]->battle()->completed_tick() > 0, label + "the battle runs");
        if (!rig.games[0]->battle()) return;
        drop_guest_of_two(rig, TwoPlayerCut::both, 100, label);
        const auto away = rig.games[0]->battle() ? rig.games[0]->battle()->completed_tick() : 0;
        expect(away > 40, label + "the host's battle runs on without the guest");
        cut_two_players(rig, TwoPlayerCut::both, true);
        const auto outcome = rejoin_guest_of_two(rig, label);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the guest returns into the battle (" + std::string(net::galactic_recovery_reason(outcome)) + ")" + two_player_state(rig));
        if (outcome != net::GalacticRecoveryRefusal::none) continue;
        expect(rig.games[1]->battle() && rig.games[1]->conflict() && rig.games[1]->conflict()->id == conflict, label + "the same battle is on the guest's side");
        expect_one_campaign_of_two(rig, label);
        expect(rig.games[0]->battle() && rig.games[1]->battle() && rig.games[1]->battle()->completed_tick() > away
            && rig.games[0]->battle()->completed_tick() == rig.games[1]->battle()->completed_tick(), label + "and it runs on for both");
    }
}

// "Continue alone": two campaigns from then on. It works at once, while the Rejoin waits for the host, and out of a return under way.
void two_player_continue_alone() {
    enum class When { at_once, waiting, receiving, links_open };
    for (const auto when : {When::at_once, When::waiting, When::receiving, When::links_open}) for (const auto workers : {1U, 4U}) {
        const std::string label = std::string("two players, continue alone ") + (when == When::at_once ? "at once" : when == When::waiting ? "while waiting for the host"
            : when == When::receiving ? "during a return" : "with the links open") + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, two_player_timeout, true, {}, false, 10, false, true, {}, two_player_ai_turns());
        rig.run(20);
        const auto cut = when == When::links_open ? TwoPlayerCut::silent : TwoPlayerCut::both;
        drop_guest_of_two(rig, cut, 80, label);
        std::optional<std::future<net::GalacticRecoveryRefusal>> press;
        if (when == When::links_open) cut_two_players(rig, cut, true);
        if (when == When::waiting || when == When::receiving) {
            if (when == When::receiving) cut_two_players(rig, cut, true);
            press = rig.matches[1]->request_rejoin();
            const auto wanted = when == When::waiting ? viewer::GalacticLanRejoinStage::waiting : viewer::GalacticLanRejoinStage::receiving;
            for (unsigned round = 0; round < 20'000 && rig.matches[1]->view().rejoin.stage < wanted; ++round) {
                rig.step(0, rig.games[0]->completed_tick() < 700); rig.step(1, false);
                std::this_thread::sleep_for(1ms);
            }
            expect(rig.matches[1]->view().rejoin.stage >= wanted && rig.matches[1]->view().rejoin.can_continue_alone,
                label + "the choice stays while the return is under way" + two_player_state(rig));
        }
        const auto host_from = rig.games[0]->completed_tick(), guest_from = rig.games[1]->completed_tick();
        rig.matches[1]->continue_alone();
        rig.step(1, false);
        if (press) expect(press->wait_for(0ms) == std::future_status::ready && press->get() == net::GalacticRecoveryRefusal::cancelled,
            label + "the return ends by name");
        for (unsigned round = 0; round < 10'000 && (rig.games[0]->completed_tick() < host_from + 120 || rig.games[1]->completed_tick() < guest_from + 120); ++round)
            for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, rig.games[peer]->completed_tick() < (peer ? guest_from : host_from) + 120);
        const auto host = rig.matches[0]->view(), guest = rig.matches[1]->view();
        const auto said = two_player_state(rig);
        expect(rig.games[1]->completed_tick() >= guest_from + 120 && guest.phase == viewer::GalacticLanPhase::departed
            && viewer::galactic_lan_gameplay_enabled(guest), label + "the guest plays on" + said);
        expect(guest.split && guest.departed == std::vector<eawr::sim::SeatId>{{1}} && guest.departed_lost == guest.departed && !guest.recovery_anchor
            && !guest.rejoin.offered && !guest.rejoin.can_continue_alone, label + "the split is recorded and no return is offered" + said);
        expect(!rig.games[1]->galaxy().seats()[0].active && rig.games[1]->galaxy().seats()[1].active
            && rig.games[1]->galaxy().seat_control()->control.controllers[0].kind == galactic::FactionControl::ai,
            label + "the computer plays the host's faction in the guest's campaign");
        expect(rig.games[0]->completed_tick() >= host_from + 120 && host.phase == viewer::GalacticLanPhase::departed && !host.split
            && host.departed == std::vector<eawr::sim::SeatId>{{2}}, label + "the host's campaign goes on untouched" + said);
        // The links are back: a return is refused by name and hurts nobody.
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.links_[0][1] = rig.pipes.links_[1][0] = true; rig.pipes.silent_[1] = false; }
        for (const bool entry : {true, false}) {
            auto again = entry ? rig.matches[1]->request_rejoin() : rig.matches[1]->request_recovery(0);
            for (unsigned round = 0; round < 200 && again.wait_for(0ms) != std::future_status::ready; ++round) for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, true);
            expect(again.wait_for(0ms) == std::future_status::ready && again.get() == net::GalacticRecoveryRefusal::divergent_epoch,
                label + "a later rejoin is refused as a split campaign" + two_player_state(rig));
        }
        expect(rig.matches[1]->view().recovery_refusal == "divergent_epoch", label + "the refusal is named");
        for (const std::uint32_t peer : {0U, 1U}) expect_one_history_and_a_save(rig, {peer}, peer, label + "each saves its own campaign: ");
        expect(rig.publications[0] == 0 && rig.publications[1] == 0, label + "no game was replaced");
    }
}

// A return that fails, or a returner that is gone in the middle of one, never costs the host the campaign, and the guest keeps a choice.
void two_player_failed_return_costs_the_host_nothing() {
    enum class Failure { guest_publication, host_publication, lost_at_commit, lost_in_transfer };
    for (const auto failure : {Failure::guest_publication, Failure::host_publication, Failure::lost_at_commit, Failure::lost_in_transfer}) for (const auto workers : {1U, 4U}) {
        const std::string label = std::string("two players, ") + (failure == Failure::guest_publication ? "the guest cannot publish" : failure == Failure::host_publication
            ? "the host cannot publish" : failure == Failure::lost_at_commit ? "lost at the commit" : "lost in the transfer") + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, two_player_timeout, true, {}, false, 10, false, true, {}, two_player_ai_turns());
        rig.run(20);
        drop_guest_of_two(rig, TwoPlayerCut::both, 80, label);
        cut_two_players(rig, TwoPlayerCut::both, true);
        if (failure == Failure::guest_publication) rig.forced_publication[1] = net::GalacticRecoveryRefusal::restore;
        if (failure == Failure::host_publication) rig.forced_publication[0] = net::GalacticRecoveryRefusal::restore;
        if (failure == Failure::lost_at_commit) rig.pipes.drop_on_commit = 1;
        auto result = rig.matches[1]->request_rejoin();
        const auto ready = [&] { return result.wait_for(0ms) == std::future_status::ready; };
        const auto limit = rig.games[0]->completed_tick() + 600;
        for (unsigned round = 0; round < 20'000 && !ready(); ++round) {
            rig.step(0, rig.games[0]->completed_tick() < limit); rig.step(1, false);
            if (failure == Failure::lost_in_transfer && rig.matches[1]->view().rejoin.stage >= viewer::GalacticLanRejoinStage::receiving) break;
            std::this_thread::sleep_for(1ms);
        }
        if (failure == Failure::lost_in_transfer) {
            cut_two_players(rig, TwoPlayerCut::both, false);
            for (unsigned round = 0; round < 20'000 && !ready(); ++round) { rig.step(0, true); rig.step(1, false); rig.now += s_deadline_skip_ms; }
        }
        expect(ready() && result.get() != net::GalacticRecoveryRefusal::none, label + "the attempt ends with a named refusal" + two_player_state(rig));
        const auto from = rig.games[0]->completed_tick();
        for (unsigned round = 0; round < 10'000 && rig.games[0]->completed_tick() < from + 120; ++round) { rig.step(0, true); rig.step(1, false); rig.now += 1; }
        const auto host = rig.matches[0]->view();
        expect(rig.games[0]->completed_tick() >= from + 120 && host.phase == viewer::GalacticLanPhase::departed && !host.split
            && host.recovery_anchor && !recovery_quarantined_view(host), label + "the host plays on with the campaign" + two_player_state(rig));
        expect(rig.publications[0] == 0 && !rig.games[0]->galaxy().seats()[1].active, label + "on its own game, with the guest's seat free");
        expect(rig.matches[1]->view().rejoin.can_continue_alone, label + "the guest may still continue alone" + two_player_state(rig));
        if (failure == Failure::lost_in_transfer) {
            cut_two_players(rig, TwoPlayerCut::both, true);
            const auto outcome = rejoin_guest_of_two(rig, label);
            expect(outcome == net::GalacticRecoveryRefusal::none, label + "the next attempt succeeds (" + std::string(net::galactic_recovery_reason(outcome)) + ")" + two_player_state(rig));
            if (outcome == net::GalacticRecoveryRefusal::none) expect_one_campaign_of_two(rig, label);
            continue;
        }
        rig.matches[1]->continue_alone();
        const auto guest_from = rig.games[1]->completed_tick();
        for (unsigned round = 0; round < 4000 && rig.games[1]->completed_tick() < guest_from + 60; ++round) rig.step(1, true);
        expect(rig.games[1]->completed_tick() >= guest_from + 60 && rig.matches[1]->view().split
            && rig.matches[1]->view().phase == viewer::GalacticLanPhase::departed, label + "and does" + two_player_state(rig));
    }
}

// A deliberate leave is final for either player: nothing freezes, nothing is offered, and a return is refused.
void two_player_quit_stays_a_quit() {
    for (const std::uint32_t leaver : {1U, 0U}) for (const auto workers : {1U, 4U}) {
        const std::string label = std::string("two players, the ") + (leaver ? "guest" : "host") + " quits, workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, two_player_timeout, true, {}, false, 10, false, true);
        rig.run(20);
        const std::array<LiveGameOrder, 1> leave{{{{leaver + 1}, galactic::SeatLeave{}, {}}}};
        const auto stays = 1U - leaver;
        for (unsigned round = 0; round < 10'000 && rig.games[stays]->completed_tick() < 80; ++round)
            for (std::uint32_t peer = 0; peer < 2; ++peer)
                rig.step(peer, true, peer == leaver && round == 0 ? std::span<const LiveGameOrder>(leave) : std::span<const LiveGameOrder>{});
        const auto view = rig.matches[stays]->view(), left = rig.matches[leaver]->view();
        const auto said = two_player_state(rig);
        expect(rig.games[stays]->completed_tick() >= 80 && view.phase == viewer::GalacticLanPhase::departed && !view.split
            && view.departed_quit == std::vector<eawr::sim::SeatId>{{leaver + 1}} && !view.rejoin.can_continue_alone, label + "the other plays on at once" + said);
        expect(left.reason == viewer::GalacticLanReason::local_left && !left.rejoin.offered && !left.rejoin.can_continue_alone, label + "the leaver is offered nothing" + said);
        auto back = rig.matches[leaver]->request_recovery(stays);
        for (unsigned round = 0; round < 4000 && back.wait_for(0ms) != std::future_status::ready; ++round) for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, peer == stays);
        expect(back.wait_for(0ms) == std::future_status::ready && back.get() == net::GalacticRecoveryRefusal::seat_binding, label + "a return is refused as a deliberate leave" + two_player_state(rig));
        cut_two_players(rig, TwoPlayerCut::both, false);
        const auto from = rig.games[stays]->completed_tick();
        for (unsigned round = 0; round < 4000 && rig.games[stays]->completed_tick() < from + 60; ++round) rig.step(stays, true);
        expect(rig.games[stays]->completed_tick() >= from + 60 && !rig.matches[stays]->view().split, label + "the leaver's closed connection changes nothing");
    }
}

// Online the host agrees input-delay changes with the guest. A return runs at the delay in force, and a guest that goes silent before
// its vote holds the host no longer than the vote's own bounded wait.
void two_player_adaptive_delay() {
    for (const bool vote_lost : {false, true}) for (const auto workers : {1U, 8U}) {
        const std::string label = std::string("two players, adaptive delay") + (vote_lost ? ", the vote never comes" : "") + ", workers " + std::to_string(workers) + ": ";
        s_scenario = label;
        RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, two_player_timeout, true, {}, true, 10, false, true);
        if (vote_lost) { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.drop_timing_vote_from = 1; }
        rig.run(vote_lost ? 12 : 130);
        drop_guest_of_two(rig, vote_lost ? TwoPlayerCut::silent : TwoPlayerCut::both, vote_lost ? 120 : 200, label);
        cut_two_players(rig, vote_lost ? TwoPlayerCut::silent : TwoPlayerCut::both, true);
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.drop_timing_vote_from.reset(); }
        const auto outcome = rejoin_guest_of_two(rig, label);
        expect(outcome == net::GalacticRecoveryRefusal::none, label + "the guest returns (" + std::string(net::galactic_recovery_reason(outcome)) + ")" + two_player_state(rig));
        if (outcome == net::GalacticRecoveryRefusal::none) expect_one_campaign_of_two(rig, label, 1, false);
    }
}

// Hot join D2, step 2: a cut so short that only the guest sees its connection close. The guest's transport dials again and the host's
// takes the new connection in place of one that still reads open, so the host's link goes open, connecting, open and never closed.
// Everything sent in between is lost. The host's own input timeout is 30 s here, as in the product. `ahead`: the guest's last frames
// are lost first, so it has run past the first tick the host misses. `same_link`: no link ever changes, only the guest gave up.
enum class ShortCutReturn { by_itself, pressed, old_history, alone, ahead, same_link };
void two_player_short_cut(const ShortCutReturn how, const std::uint64_t cut_ms, const std::uint32_t workers) {
    const std::string label = std::string("two players, only the guest sees a ") + std::to_string(cut_ms) + " ms cut, "
        + (how == ShortCutReturn::by_itself ? "returns by itself" : how == ShortCutReturn::pressed ? "presses Rejoin"
            : how == ShortCutReturn::old_history ? "history too old" : how == ShortCutReturn::ahead ? "after it ran ahead"
            : how == ShortCutReturn::same_link ? "on an unchanged link" : "continues alone") + ", workers " + std::to_string(workers) + ": ";
    s_scenario = label;
    constexpr std::uint64_t timeout = 30'000, round_ms = 10;
    const bool old_history = how == ShortCutReturn::old_history;
    RecoveryPeers rig(2, workers, (old_history ? 16U : 8U * 1024U) * 1024U, timeout, true,
        how == ShortCutReturn::same_link ? std::optional<std::uint64_t>{2'000} : std::nullopt, false, 10, false, true, {}, two_player_ai_turns());
    const bool same_link = how == ShortCutReturn::same_link;
    const bool named = how != ShortCutReturn::pressed && !same_link; // a transport that names its connections starts the return without a press
    if (named) rig.pipes.generation_[0] = rig.pipes.generation_[1] = 1;
    rig.run(old_history ? 600 : 60);
    if (how == ShortCutReturn::ahead) {
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.swallowed.insert({1, 0}); }
        for (unsigned tail = 0; tail < 20; ++tail) { rig.step(0, true); rig.step(1, true); }
        expect(rig.games[1]->completed_tick() > rig.games[0]->completed_tick(), label + "the guest ran past the tick the host waits at" + two_player_state(rig));
    }
    const auto dropped = rig.games[0]->completed_tick();
    const auto from = rig.now;
    {
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.links_[1][0] = same_link; rig.pipes.swallowed.insert({0, 1}); rig.pipes.swallowed.insert({1, 0});
        rig.pipes.inbox_[0].clear(); rig.pipes.inbox_[1].clear();
    }
    bool host_saw_closed = false, host_departed = false;
    std::optional<std::uint64_t> departed_ms, moved_ms;
    const auto round = [&](const bool sleep) {
        rig.step(0, true); rig.step(1, true); rig.now += round_ms - 2;
        host_saw_closed = host_saw_closed || rig.transports[0]->link(1) == net::LinkState::closed;
        if (!host_departed && !rig.games[0]->galaxy().seats()[1].active) { host_departed = true; departed_ms = rig.now - from; }
        if (!moved_ms && rig.games[0]->completed_tick() > dropped + 8) moved_ms = rig.now - from;
        if (sleep) std::this_thread::sleep_for(1ms);
    };
    while (rig.now - from < cut_ms) round(false);
    const auto frozen = rig.matches[1]->view();
    expect(frozen.phase == viewer::GalacticLanPhase::ended && frozen.rejoin.can_continue_alone, label + "the guest froze with its choices" + two_player_state(rig));
    expect(!host_saw_closed && !host_departed, label + "the host has not noticed yet" + two_player_state(rig));
    if (how == ShortCutReturn::alone) rig.matches[1]->continue_alone();
    { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.connecting_[1] = !same_link; }
    for (unsigned handshake = 0; handshake < 5; ++handshake) round(false);
    if (how != ShortCutReturn::alone) {
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.connecting_[1] = false; rig.pipes.links_[1][0] = true; rig.pipes.swallowed.clear();
        rig.pipes.inbox_[0].clear(); rig.pipes.inbox_[1].clear();
        if (named) { ++rig.pipes.generation_[0]; ++rig.pipes.generation_[1]; }
    } else { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.connecting_[1] = false; }
    std::optional<std::future<net::GalacticRecoveryRefusal>> press;
    if (how == ShortCutReturn::pressed || same_link) press = rig.matches[1]->request_rejoin();
    const auto back = [&] { return rig.matches[1]->view().rejoin.synced_count == 1 && rig.matches[1]->view().phase != viewer::GalacticLanPhase::ended; };
    const auto finished = [&] { return how == ShortCutReturn::alone ? host_departed && rig.games[1]->completed_tick() > dropped + 60 : back(); };
    for (unsigned pass = 0; !finished() && rig.now - from < 100'000; ++pass) round(pass % 4 == 0); // real time for the private restore
    const auto said = two_player_state(rig);
    const auto text = [](const std::optional<std::uint64_t>& ms) { return ms ? std::to_string(*ms) : std::string("never"); };
    std::cout << "short cut | " << label << (finished() ? "settled after " : "NOT settled after ") << rig.now - from << " ms, host departed the guest at "
        << text(departed_ms) << ", host moved again at " << text(moved_ms) << ", publications " << rig.publications[0] << "/" << rig.publications[1] << "\n";
    expect(finished(), label + "it settles" + said);
    // A guest that continues alone closes the pair itself.
    expect(how == ShortCutReturn::alone || !host_saw_closed, label + "the host's link never read closed");
    const auto host = rig.matches[0]->view();
    expect(host.phase != viewer::GalacticLanPhase::ended && !host.split && !recovery_quarantined_view(host), label + "the host keeps its campaign" + said);
    if (!finished()) return;
    if (how == ShortCutReturn::alone) {
        expect(rig.matches[1]->view().split && host.departed == std::vector<eawr::sim::SeatId>{{2}}, label + "two campaigns, the host's is whole" + said);
        return;
    }
    for (unsigned drain = 0; drain < 6; ++drain) for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, false);
    if (press) expect(press->wait_for(0ms) == std::future_status::ready, label + "the press has an answer");
    rig.run(std::max(rig.games[0]->completed_tick(), rig.games[1]->completed_tick()));
    expect_one_campaign_of_two(rig, label);
}
void two_player_short_cut_contracts() {
    // Each case is reported even when an earlier one fails.
    const auto one = [](const ShortCutReturn how, const std::uint64_t cut_ms, const std::uint32_t workers) {
        try { two_player_short_cut(how, cut_ms, workers); }
        catch (const std::exception& error) { expect(false, s_scenario + "threw: " + error.what()); }
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) one(ShortCutReturn::by_itself, 7'000, workers);
    for (const auto workers : {1U, 4U}) {
        one(ShortCutReturn::pressed, 7'000, workers);
        one(ShortCutReturn::by_itself, 500, workers);
        one(ShortCutReturn::by_itself, 28'000, workers); // back just before the host's own timeout
        one(ShortCutReturn::old_history, 7'000, workers);
        one(ShortCutReturn::alone, 7'000, workers);
        one(ShortCutReturn::ahead, 7'000, workers);
        one(ShortCutReturn::same_link, 7'000, workers);
    }
}

// A short cut while the host is sending. `lead`: the host orders a save and the guest's frames are lost from that many rounds later,
// so the cut finds the save barrier at any of its stages. `falls_under`: the host's connection falls away under its next frame of
// that kind, in the middle of a pump. Either way the host's link reads connecting and refuses every frame until the guest is back.
struct BusyCut {
    unsigned lead{};
    std::uint8_t falls_under{};
    std::uint64_t cut_ms{2'000};
    bool handshake{true}; // false: the host only ever sees the replaced connection, never the opening one
    bool adaptive{};
    bool hold{}; // online (#11358): the match holds for the guest, so it goes on where it stopped unless the cut met a save
};
// The room of an online match of two, as the lobby configures it.
net::MeshIncidentOptions two_player_room() { return viewer::online_room_mesh(held_room_hooks(), true); }
void two_player_busy_cut(const BusyCut& cut, const std::uint32_t workers) {
    const std::string label = "two players, short cut " + (cut.falls_under ? "under a frame of kind " + std::to_string(cut.falls_under)
        : std::to_string(cut.lead) + " rounds into a save") + ", " + std::to_string(cut.cut_ms) + " ms" + (cut.handshake ? "" : ", no handshake seen")
        + (cut.hold ? ", held" : "") + ", workers " + std::to_string(workers) + ": ";
    s_scenario = label;
    constexpr std::uint64_t timeout = 30'000, round_ms = 10;
    RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, timeout, true, {}, cut.adaptive, 10, false, true,
        cut.hold ? std::optional{two_player_room()} : std::nullopt, two_player_ai_turns());
    rig.pipes.generation_[0] = rig.pipes.generation_[1] = 1;
    if (!cut.adaptive) rig.run(60); // an adaptive match proposes its first delay change early
    const std::vector<LiveGameOrder> save{LiveGameOrder{{1}, galactic::SaveRequest{1, false, false, false}, {}}};
    const auto orders = [&](const bool now) { return now ? std::span<const LiveGameOrder>(save) : std::span<const LiveGameOrder>{}; };
    if (cut.falls_under) {
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.falls_under = cut.falls_under; }
        const auto fell = [&] { const std::lock_guard lock(rig.pipes.mutex); return static_cast<bool>(rig.pipes.connecting_[1]); };
        const bool saves = cut.falls_under >= net::checkpoint_drain_kind && cut.falls_under <= net::checkpoint_release_kind;
        for (unsigned round = 0; round < 400 && !fell(); ++round) { rig.step(0, true, orders(saves && round == 0)); if (!fell()) rig.step(1, true); }
        expect(fell(), label + "the host sent such a frame" + two_player_state(rig));
    } else {
        for (unsigned round = 0; round < cut.lead; ++round) { rig.step(0, true, orders(round == 0)); rig.step(1, true); }
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.swallowed.insert({1, 0}); rig.pipes.inbox_[0].clear(); }
        for (unsigned tail = 0; tail < 30; ++tail) { rig.step(0, true); rig.step(1, true); }
        // A cut within the first two rounds comes before the tick that carries the order: the host saves after the departure.
        expect((rig.pipes.drains_sent[0] != 0) == (cut.lead > 2), label + "the save barrier was begun" + two_player_state(rig));
    }
    const auto from = rig.now;
    {
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.links_[1][0] = false; rig.pipes.swallowed.insert({0, 1}); rig.pipes.swallowed.insert({1, 0});
        rig.pipes.inbox_[0].clear(); rig.pipes.inbox_[1].clear();
    }
    bool host_saw_closed = false;
    std::optional<std::uint64_t> noticed_ms, departed_ms; // when the host could see the loss, and when it departed the guest
    const auto round = [&](const bool sleep) {
        if (!noticed_ms && (rig.transports[0]->link(1) != net::LinkState::open || rig.transports[0]->edge_identity(1) != 1)) noticed_ms = rig.now - from;
        rig.step(0, true); rig.step(1, true); rig.now += round_ms - 2;
        host_saw_closed = host_saw_closed || rig.transports[0]->link(1) == net::LinkState::closed;
        if (!departed_ms && !rig.games[0]->galaxy().seats()[1].active) departed_ms = rig.now - from;
        if (sleep) std::this_thread::sleep_for(1ms);
    };
    while (rig.now - from < cut.cut_ms) round(false);
    if (cut.handshake) {
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.connecting_[1] = true; }
        for (unsigned handshake = 0; handshake < 20; ++handshake) round(false);
    }
    {
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.connecting_[1] = false; rig.pipes.links_[1][0] = true; rig.pipes.swallowed.clear();
        rig.pipes.inbox_[0].clear(); rig.pipes.inbox_[1].clear(); ++rig.pipes.generation_[0]; ++rig.pipes.generation_[1];
    }
    const auto stood = std::max(rig.games[0]->completed_tick(), rig.games[1]->completed_tick());
    const auto back = [&] {
        const auto guest = rig.matches[1]->view();
        if (guest.rejoin.synced_count == 1 && guest.phase != viewer::GalacticLanPhase::ended) return true;
        // Held: both simply play on. A host alone would run past the guest.
        return cut.hold && guest.phase == viewer::GalacticLanPhase::running && !departed_ms && rig.games[0]->completed_tick() > stood + 20
            && rig.games[1]->completed_tick() > stood + 20;
    };
    for (unsigned pass = 0; !back() && rig.now - from < 60'000; ++pass) round(pass % 4 == 0); // real time for the private restore
    const auto said = two_player_state(rig);
    const auto text = [](const std::optional<std::uint64_t>& ms) { return ms ? std::to_string(*ms) : std::string("never"); };
    std::cout << "busy cut | " << label << (back() ? "back after " : "NOT back after ") << rig.now - from << " ms, the host could see the loss at "
        << text(noticed_ms) << " and departed the guest at " << text(departed_ms) << "\n";
    const auto host = rig.matches[0]->view();
    expect(host.phase != viewer::GalacticLanPhase::ended && !host.split && !recovery_quarantined_view(host), label + "the host keeps its campaign" + said);
    expect(!host_saw_closed, label + "the host's link never read closed");
    const bool met_a_save = cut.lead != 0 || (cut.falls_under >= net::checkpoint_drain_kind && cut.falls_under <= net::checkpoint_release_kind);
    if (cut.hold) expect(met_a_save || (!departed_ms && rig.publications[1] == 0), label + "the match goes on where it stopped" + said);
    else expect(noticed_ms && departed_ms && *departed_ms <= *noticed_ms + 500, label + "neither the save nor the send holds the departure back" + said);
    expect(back(), label + "the guest returns by itself" + said);
    if (!back()) return;
    for (unsigned drain = 0; drain < 6; ++drain) for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, false);
    // The player hears how the save that the cut met ended; taken here, so the saves below read their own results.
    const auto met = rig.drivers[0]->take_agreed_save();
    expect(met.has_value() == met_a_save && (!met || met->failure || !met->bytes.empty()), label + "the host's save ended with a result");
    rig.run(std::max(rig.games[0]->completed_tick(), rig.games[1]->completed_tick()));
    expect_one_campaign_of_two(rig, label, cut.hold ? rig.publications[1] : 1, !cut.adaptive);
}

// #11358: online the host of two waits up to 60 s for the guest, as rooms of three or more do. Virtual time.
struct HeldPairRig {
    HeldPairRig(const std::uint32_t workers, const std::string& what, const bool adaptive = false)
        : label("two players online, " + what + ", workers " + std::to_string(workers) + ": "),
          rig(2, workers, 8U * 1024U * 1024U, 30'000, true, {}, adaptive, 10, false, true, two_player_room(), two_player_ai_turns()) {
        s_scenario = label;
        rig.pipes.generation_[0] = rig.pipes.generation_[1] = 1; // an online room names its connections
        rig.run(60);
    }
    void link(const bool up) {
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.links_[0][1] = rig.pipes.links_[1][0] = up;
        rig.pipes.inbox_[0].clear(); rig.pipes.inbox_[1].clear();
        if (up) { ++rig.pipes.generation_[0]; ++rig.pipes.generation_[1]; }
        else lost_at = rig.now;
    }
    void round(const bool sleep = false) {
        rig.step(0, true); rig.step(1, true); rig.now += 8;
        if (sleep) std::this_thread::sleep_for(1ms);
    }
    void until(const std::uint64_t after_ms) { while (rig.now < lost_at + after_ms) round(); }
    template <class Done> bool wait(const Done& done, const std::uint64_t budget_ms) {
        const auto from = rig.now;
        for (unsigned pass = 0; !done() && rig.now - from < budget_ms; ++pass) round(pass % 4 == 0); // real time for a private restore
        return done();
    }
    [[nodiscard]] std::uint64_t tick(const unsigned peer) const { return rig.games[peer]->completed_tick(); }
    [[nodiscard]] bool guest_active() const { return rig.games[0]->galaxy().seats()[1].active; }
    [[nodiscard]] bool returned() const { return rig.matches[1]->view().rejoin.synced_count == 1 && rig.matches[1]->view().phase != viewer::GalacticLanPhase::ended; }
    void one_campaign(const std::uint32_t returns, const bool saves = true) {
        for (unsigned drain = 0; drain < 6; ++drain) for (std::uint32_t peer = 0; peer < 2; ++peer) rig.step(peer, false);
        rig.run(std::max(tick(0), tick(1)));
        expect_one_campaign_of_two(rig, label, returns, saves);
    }
    std::string label;
    RecoveryPeers rig;
    std::uint64_t lost_at{};
};

void two_player_hold_back_in_time(const std::uint32_t workers, const std::uint64_t away_ms, const bool adaptive) {
    HeldPairRig held(workers, "back after " + std::to_string(away_ms / 1000) + " s" + (adaptive ? ", adaptive delay" : ""), adaptive);
    auto& rig = held.rig; const auto& label = held.label;
    held.link(false);
    held.until(4'000);
    const auto stood = held.tick(0);
    const auto host = rig.matches[0]->view(), guest = rig.matches[1]->view();
    expect(host.phase != viewer::GalacticLanPhase::ended && host.disconnect.remaining_ms && *host.disconnect.remaining_ms <= 57'000
        && *host.disconnect.remaining_ms >= 54'000 && host.disconnect.can_keep_open && !host.rejoin.offered,
        label + "the host reads the countdown (" + (host.disconnect.remaining_ms ? std::to_string(*host.disconnect.remaining_ms) : std::string("none"))
            + " ms) and may keep the seat open (" + std::to_string(host.disconnect.can_keep_open) + ")" + two_player_state(rig));
    expect(host.disconnect.peers.size() == 1 && host.disconnect.peers[0].lost && !host.disconnect.peers[0].can_kick, label + "the guest is named as lost");
    expect(guest.phase != viewer::GalacticLanPhase::ended && guest.rejoin.offered && guest.rejoin.can_continue_alone && guest.rejoin.host_waits
        && !guest.disconnect.remaining_ms && !guest.disconnect.can_keep_open, label + "the guest reads its own choices while the host waits" + two_player_state(rig));
    held.until(away_ms);
    expect(held.tick(0) == stood && held.guest_active(), label + "the host stands still and keeps the seat" + two_player_state(rig));
    held.link(true);
    const auto healed = rig.now;
    expect(held.wait([&] { return held.tick(0) > stood + 20 && held.tick(1) > stood + 20; }, 15'000), label + "both play on" + two_player_state(rig));
    std::cout << "hold | " << label << "played on " << rig.now - healed << " ms after the link was back\n";
    held.one_campaign(0, !adaptive);
}

void two_player_hold_runs_out(const std::uint32_t workers, const std::optional<std::uint64_t> keep_open_ms) {
    HeldPairRig held(workers, keep_open_ms ? "the host keeps the seat open" : "nobody comes back in time");
    auto& rig = held.rig; const auto& label = held.label;
    held.link(false);
    held.until(keep_open_ms.value_or(58'000));
    const auto stood = held.tick(0);
    expect(held.guest_active(), label + "the seat is still held" + two_player_state(rig));
    if (keep_open_ms) rig.matches[0]->keep_seats_open();
    expect(held.wait([&] { return held.tick(0) > stood + 8; }, 6'000) && !held.guest_active(), label + "the host plays on" + two_player_state(rig));
    std::cout << "hold | " << label << "the host moved again " << rig.now - held.lost_at << " ms after the loss\n";
    const auto host = rig.matches[0]->view();
    expect(host.phase == viewer::GalacticLanPhase::departed && !host.split && host.departed_lost == std::vector<eawr::sim::SeatId>{{2}},
        label + "the host keeps its campaign and the seat is free" + two_player_state(rig));
    held.until(100'000);
    const auto guest = rig.matches[1]->view();
    expect(guest.rejoin.offered && guest.rejoin.can_continue_alone && !guest.rejoin.host_waits, label + "the guest still has its choices" + two_player_state(rig));
    held.link(true); // the pipes name the new connection: the return starts by itself
    expect(held.wait([&] { return held.returned(); }, 60'000), label + "the guest returns" + two_player_state(rig));
    if (held.returned()) held.one_campaign(1);
}

void two_player_hold_continue_alone(const std::uint32_t workers) {
    HeldPairRig held(workers, "the guest continues alone during the hold");
    auto& rig = held.rig; const auto& label = held.label;
    held.link(false);
    held.until(10'000);
    const auto stood = held.tick(1);
    rig.matches[1]->continue_alone();
    expect(held.wait([&] { return held.tick(1) > stood + 30; }, 5'000), label + "the guest plays on at once" + two_player_state(rig));
    auto guest = rig.matches[1]->view();
    expect(guest.split && guest.phase == viewer::GalacticLanPhase::departed && !guest.rejoin.offered && !guest.rejoin.can_continue_alone,
        label + "in a campaign of its own" + two_player_state(rig));
    expect(held.guest_active(), label + "the host does not know and still waits");
    const auto host_stood = held.tick(0);
    held.until(66'000);
    expect(held.tick(0) > host_stood + 8 && !rig.matches[0]->view().split && !held.guest_active(), label + "the host plays on after its 60 s, whole" + two_player_state(rig));
    held.link(true);
    const auto alone_at = held.tick(1), host_at = held.tick(0);
    held.wait([] { return false; }, 5'000);
    expect(held.tick(1) > alone_at + 30 && held.tick(0) > host_at + 30 && rig.publications[1] == 0 && rig.matches[1]->view().split
        && !rig.matches[0]->view().split, label + "a connection that is back joins nothing and stops nobody" + two_player_state(rig));
}

// A guest that leaves on purpose is not waited for.
void two_player_hold_quit(const std::uint32_t workers) {
    HeldPairRig held(workers, "the guest quits");
    auto& rig = held.rig; const auto& label = held.label;
    const std::array<LiveGameOrder, 1> leave{{{{2}, galactic::SeatLeave{}, {}}}};
    const auto from = held.tick(0); const auto pressed = rig.now;
    rig.step(0, true); rig.step(1, true, leave);
    for (unsigned round = 0; round < 40; ++round) held.round();
    held.link(false);
    expect(held.wait([&] { return held.tick(0) > from + 60; }, 5'000) && rig.now - pressed < 6'000, label + "the host plays on at once" + two_player_state(rig));
    expect(rig.matches[0]->view().departed_quit == std::vector<eawr::sim::SeatId>{{2}}, label + "as a deliberate leave");
}

// The guest's own match is over although the host still waits: its request ends the hold and it comes back on a fresh base.
void two_player_hold_guest_gave_up(const std::uint32_t workers) {
    HeldPairRig held(workers, "a save was open when the link broke");
    auto& rig = held.rig; const auto& label = held.label;
    const std::vector<LiveGameOrder> save{LiveGameOrder{{1}, galactic::SaveRequest{1, false, false, false}, {}}};
    const auto drains = rig.pipes.drains_sent[1];
    for (unsigned round = 0; round < 200 && rig.pipes.drains_sent[1] == drains; ++round) {
        rig.step(0, true, round == 0 ? std::span<const LiveGameOrder>(save) : std::span<const LiveGameOrder>{}); rig.step(1, true);
    }
    held.link(false);
    held.until(8'000);
    const auto host = rig.matches[0]->view();
    expect(host.phase != viewer::GalacticLanPhase::ended && held.guest_active() && host.disconnect.can_keep_open, label + "the host refuses the save and waits" + two_player_state(rig));
    const bool ended = rig.matches[1]->view().phase == viewer::GalacticLanPhase::ended;
    expect(rig.matches[1]->view().rejoin.can_continue_alone, label + "the guest keeps its choices" + two_player_state(rig));
    held.link(true);
    const auto stood = held.tick(0);
    expect(held.wait([&] { return ended ? held.returned() : held.tick(0) > stood + 20 && held.tick(1) > stood + 20; }, 40'000),
        label + "the guest is back" + two_player_state(rig));
    static_cast<void>(rig.drivers[0]->take_agreed_save());
    held.one_campaign(rig.publications[1]);
}

// Three short losses that only the guest sees: its end counts the pair as failing for good, the host's end reads it open. The two never
// agree on a restoration, and the host must not lose its match over that.
void two_player_hold_ends_disagree(const std::uint32_t workers) {
    HeldPairRig held(workers, "three losses only the guest sees");
    auto& rig = held.rig; const auto& label = held.label;
    for (unsigned loss = 0; loss < 3; ++loss) {
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.links_[1][0] = false; rig.pipes.swallowed.insert({0, 1}); }
        held.lost_at = rig.now;
        held.until(1'500);
        { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.links_[1][0] = true; rig.pipes.swallowed.clear(); ++rig.pipes.generation_[0]; ++rig.pipes.generation_[1]; }
        if (loss < 2) held.until(8'000);
    }
    const auto from = rig.now;
    const bool settled = held.wait([&] { return held.returned() || (!held.guest_active() && rig.now - from > 150'000); }, 240'000);
    std::cout << "hold | " << label << (held.returned() ? "the guest was back " : "the guest was NOT back ") << rig.now - from << " ms after the last loss\n";
    const auto host = rig.matches[0]->view();
    expect(settled && host.phase != viewer::GalacticLanPhase::ended && !host.split, label + "the host keeps its match" + two_player_state(rig));
    expect(held.returned(), label + "the guest returns" + two_player_state(rig));
    if (held.returned()) held.one_campaign(1);
}

void two_player_hold_contracts() {
    // Each case is reported even when an earlier one fails.
    const auto one = [](const auto& scenario) {
        try { scenario(); }
        catch (const std::exception& error) { expect(false, s_scenario + "threw: " + error.what()); }
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        one([&] { two_player_hold_back_in_time(workers, 20'000, false); });
        one([&] { two_player_hold_runs_out(workers, {}); });
        one([&] { two_player_hold_continue_alone(workers); });
    }
    for (const auto workers : {1U, 4U}) {
        one([&] { two_player_hold_back_in_time(workers, 5'000, false); });
        one([&] { two_player_hold_back_in_time(workers, 50'000, false); });
        one([&] { two_player_hold_back_in_time(workers, 20'000, true); });
        one([&] { two_player_hold_runs_out(workers, 5'000); });
        one([&] { two_player_hold_quit(workers); });
        one([&] { two_player_hold_guest_gave_up(workers); });
        one([&] { two_player_hold_ends_disagree(workers); });
    }
    // The short cuts of #11359 in a held match: the host's link never reads closed, or refuses a frame in the middle of a pump.
    for (const unsigned lead : {2U, 3U, 4U, 5U, 7U, 9U, 12U}) one([&] { two_player_busy_cut({.lead = lead, .hold = true}, lead % 2 ? 1U : 4U); });
    for (const unsigned lead : {4U, 8U}) one([&] { two_player_busy_cut({.lead = lead, .handshake = false, .hold = true}, 1U); });
    for (const auto kind : {net::sealed_batch_kind, net::desync_combined_kind, net::checkpoint_drain_kind, net::checkpoint_cutoff_kind,
             net::checkpoint_proof_kind, net::checkpoint_release_kind})
        one([&] { two_player_busy_cut({.falls_under = kind, .hold = true}, 1U); });
}

// #11439: a match that began with three or more players and is down to two follows the rules of two: the lower seat (the host while it is
// there) keeps the campaign, online after up to 60 s, and the other one may rejoin or continue alone. Virtual time.
struct DownToTwo {
    struct Case {
        bool online{};
        std::vector<net::PeerIndex> gone{2}; // who left before, in this order
        bool quits{};                        // they left on purpose
        bool adaptive{};
        std::uint32_t workers{1};
        bool latest_first{}; // who left last comes back first
    };
    static std::string named(const Case& room, const std::string& what) {
        std::string text = "down to two " + std::string(room.online ? "online" : "on a LAN") + " after";
        for (const auto peer : room.gone) text += " peer " + std::to_string(peer);
        return text + (room.quits ? " quit" : " was lost") + (room.adaptive ? ", adaptive delay" : "") + (room.latest_first ? ", latest back first" : "") + ", " + what + ", workers " + std::to_string(room.workers) + ": ";
    }
    static RecoveryFixture ai_turns(const std::uint32_t humans) {
        RecoveryFixture fixture;
        fixture.engine = [seat = humans + 3](const galactic::GalacticSetup& setup, const std::uint64_t tick) {
            std::vector<galactic::GameCommand> commands;
            if (tick % 8 == 5) commands.push_back({{tick, {seat}, 9000 + tick},
                galactic::DebugSetPlanetOwner{setup.planets[tick / 8 % setup.planets.size()].id, tick % 16 == 5 ? 3U : 2U}});
            return commands;
        };
        return fixture;
    }
    // The room lets go of the seat of a player who quit.
    static net::MeshIncidentOptions room_of(std::shared_ptr<std::set<net::PeerIndex>> left) {
        auto mesh = two_player_room();
        mesh.relay_released = [left = std::move(left)](const net::PeerIndex peer) { return left->contains(peer); };
        return mesh;
    }
    // `leave`: they are gone already when the scenario begins.
    DownToTwo(const Case& options, const std::string& what, const bool leave = true)
        : room(options), label(named(options, what)), count(static_cast<std::uint32_t>(options.gone.size()) + 2),
          rig(count, options.workers, 8U * 1024U * 1024U, 30'000, true, {}, options.adaptive, 10, false, true,
              options.online ? std::optional{room_of(left_room)} : std::nullopt, ai_turns(count)) {
        s_scenario = label;
        for (std::uint32_t peer = 0; peer < count; ++peer) {
            rig.pipes.generation_[peer] = 1;
            if (std::find(room.gone.begin(), room.gone.end(), peer) == room.gone.end()) two.push_back(peer);
            playing.push_back(peer);
        }
        host = two[0]; guest = two[1];
        rig.pipes.closes_for_good = room.online; // so a player who is still away must not be closed off by another one's return (#11472)
        rig.run(30);
        if (!leave) return;
        for (const auto peer : room.gone) {
            if (room.quits) quit(peer);
            else {
                lose(peer);
                if (room.online) { until(5'000); rig.matches[host]->keep_seats_open(); }
            }
            wait([&] { return std::all_of(playing.begin(), playing.end(), [&](const auto other) {
                return other == peer || std::find(room.gone.begin(), room.gone.end(), other) != room.gone.end() || !active(other, peer); }); }, 20'000);
            expect(!active(host, peer) && !active(guest, peer), label + "peer " + std::to_string(peer) + " is out" + two_player_state(rig));
        }
        plays_on(two, 20, "the two play on");
    }
    void set_pair(const net::PeerIndex a, const net::PeerIndex b, const bool up) {
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.links_[a][b] = rig.pipes.links_[b][a] = up;
        std::erase_if(rig.pipes.inbox_[a], [&](const auto& frame) { return frame.from == b; });
        std::erase_if(rig.pipes.inbox_[b], [&](const auto& frame) { return frame.from == a; });
    }
    void lose(const net::PeerIndex peer) {
        for (std::uint32_t other = 0; other < count; ++other) if (other != peer) set_pair(peer, other, false);
        lost_at = rig.now;
    }
    void cut() { set_pair(host, guest, false); lost_at = rig.now; }
    void heal() {
        set_pair(host, guest, true);
        const std::lock_guard lock(rig.pipes.mutex);
        ++rig.pipes.generation_[host]; ++rig.pipes.generation_[guest];
    }
    void quit(const net::PeerIndex peer) {
        const std::array<LiveGameOrder, 1> leave{{{{peer + 1}, galactic::SeatLeave{}, {}}}};
        rig.step(peer, true, leave);
        wait([&] { return rig.matches[peer]->view().phase == viewer::GalacticLanPhase::ended; }, 5'000);
        expect(rig.matches[peer]->view().reason == viewer::GalacticLanReason::local_left, label + "a player quits" + two_player_state(rig));
        std::erase(playing, peer);
        left_room->insert(peer);
        for (unsigned drain = 0; drain < 6; ++drain) round();
        for (std::uint32_t other = 0; other < count; ++other) if (other != peer) set_pair(peer, other, false);
        lost_at = rig.now;
    }
    void round(const bool sleep = false) {
        for (const auto peer : playing) rig.step(peer, true);
        rig.now += 8;
        if (sleep) std::this_thread::sleep_for(1ms);
    }
    void until(const std::uint64_t after_ms) { while (rig.now < lost_at + after_ms) round(); }
    template <class Done> bool wait(const Done& done, const std::uint64_t budget_ms) {
        const auto from = rig.now;
        for (unsigned pass = 0; !done() && rig.now - from < budget_ms; ++pass) round(pass % 4 == 0); // real time for a private restore
        return done();
    }
    // A long wait in which nobody restores a match: tenths of a second.
    template <class Done> bool skip(const Done& done, const std::uint64_t budget_ms) {
        const auto from = rig.now;
        while (!done() && rig.now - from < budget_ms) { round(); rig.now += 90; }
        return done();
    }
    [[nodiscard]] std::uint64_t tick(const net::PeerIndex peer) const { return rig.games[peer]->completed_tick(); }
    [[nodiscard]] bool active(const net::PeerIndex in, const net::PeerIndex peer) const { return rig.games[in]->galaxy().seats()[peer].active; }
    [[nodiscard]] viewer::GalacticLanView view(const net::PeerIndex peer) const { return rig.matches[peer]->view(); }
    [[nodiscard]] bool returned(const net::PeerIndex peer) const { return view(peer).rejoin.synced_count != 0 && view(peer).phase != viewer::GalacticLanPhase::ended; }
    [[nodiscard]] bool plays(const net::PeerIndex peer) const { return view(peer).phase != viewer::GalacticLanPhase::ended && !view(peer).split; }
    void plays_on(const std::vector<net::PeerIndex>& who, const std::uint64_t ticks, const std::string& what) {
        std::uint64_t goal{};
        for (const auto peer : who) goal = std::max(goal, tick(peer) + ticks);
        const bool reached = wait([&] { return std::all_of(who.begin(), who.end(), [&](const auto peer) { return tick(peer) >= goal; }); }, 20'000);
        expect(reached, label + what + two_player_state(rig));
    }
    // The players in `live` share one campaign: equal hashes on every tick, one history, and a save by each of them.
    void one_campaign(const std::vector<net::PeerIndex>& live, const std::string& what) {
        const auto run_to = [&](const std::uint64_t goal) {
            for (unsigned pass = 0; pass < 4'000; ++pass) {
                bool all = true;
                for (const auto peer : live) { rig.step(peer, tick(peer) < goal); all = all && tick(peer) >= goal; }
                if (all) break;
            }
            for (unsigned drain = 0; drain < 4; ++drain) for (const auto peer : live) rig.step(peer, false);
        };
        std::uint64_t level{};
        for (const auto peer : live) level = std::max(level, tick(peer));
        for (unsigned ahead = 0; ahead <= 50; ++ahead) {
            run_to(level + ahead);
            for (const auto peer : live) expect(tick(peer) == level + ahead && rig.games[peer]->state_sha256() == rig.games[live.front()]->state_sha256(),
                label + what + "equal hashes on tick " + std::to_string(level + ahead) + " of peer " + std::to_string(peer) + two_player_state(rig));
        }
        for (const auto peer : live) {
            const auto seen = view(peer);
            expect(seen.phase != viewer::GalacticLanPhase::ended && !seen.split && !seen.rejoin.offered && !seen.rejoin.can_continue_alone,
                label + what + "peer " + std::to_string(peer) + " simply plays" + two_player_state(rig));
            expect(seen.departed.size() == count - live.size(), label + what + "peer " + std::to_string(peer) + " names who is out" + two_player_state(rig));
            for (const auto other : live) expect(active(peer, other), label + what + "peer " + std::to_string(other) + " holds the seat");
        }
        if (!room.adaptive) for (const auto writer : {live.back(), live.front()}) expect_one_history_and_a_save(rig, live, writer, label + what + "writer " + std::to_string(writer) + ": ");
    }
    // Who was lost earlier comes back to whoever holds the campaign.
    void earlier_one_returns(std::vector<net::PeerIndex> live) {
        if (room.quits) return;
        auto order = room.gone;
        if (room.latest_first) std::reverse(order.begin(), order.end());
        for (const auto peer : order) {
            // Online any survivor of the removal can tell the removed player, also when the seat that decided it is gone (#12145).
            const bool told = room.online && std::any_of(live.begin(), live.end(), [&](const auto other) { return other == host || other == guest; });
            const auto linked = rig.now;
            const auto before = view(peer).rejoin.synced_count;
            // Everybody but a player who went on alone is reachable; that one shut its streams.
            for (const auto other : live) set_pair(peer, other, true);
            { const std::lock_guard lock(rig.pipes.mutex); ++rig.pipes.generation_[peer]; }
            const auto back = [&] { return view(peer).rejoin.synced_count > before && view(peer).phase != viewer::GalacticLanPhase::ended; };
            // Its own match may still be waiting for the others; the return itself takes real time. It is told that it was removed
            // as soon as its links are back, also when the others play in a new session since another player's return; without that
            // it stands there until its own wait of 330 s ends.
            skip([&] { return back() || view(peer).rejoin.stage != viewer::GalacticLanRejoinStage::none || view(peer).phase == viewer::GalacticLanPhase::ended; }, 420'000);
            const auto waited = rig.now - linked;
            std::cout << "down to two | " << label << "peer " << peer << " began its return " << waited << " ms after its links\n";
            expect(!told || waited <= 10'000, label + "peer " + std::to_string(peer) + ", lost earlier, is told at once, not after " + std::to_string(waited) + " ms");
            const bool came = wait(back, 60'000);
            expect(came, label + "peer " + std::to_string(peer) + ", lost earlier, returns" + two_player_state(rig));
            if (!came) return;
            live.push_back(peer); std::sort(live.begin(), live.end());
            one_campaign(live, "with peer " + std::to_string(peer) + " back: ");
        }
    }
    Case room;
    std::string label;
    std::uint32_t count{};
    std::shared_ptr<std::set<net::PeerIndex>> left_room = std::make_shared<std::set<net::PeerIndex>>();
    RecoveryPeers rig;
    std::vector<net::PeerIndex> two, playing;
    net::PeerIndex host{}, guest{};
    std::uint64_t lost_at{};
};

// One of the two drops: the host goes on whole, the other one has its choices, comes back, and so does who was lost before.
void down_to_two_and_back(const DownToTwo::Case& room, const std::optional<std::uint64_t> keep_open_ms) {
    DownToTwo match(room, !room.online ? "one drops" : keep_open_ms ? "one drops and the seat is kept open" : "one drops and nobody chooses");
    auto& rig = match.rig; const auto& label = match.label;
    const auto host = match.host, guest = match.guest;
    match.cut();
    if (room.online) {
        match.until(4'000);
        const auto stood = match.tick(host);
        const auto held = match.view(host), away = match.view(guest);
        expect(held.phase != viewer::GalacticLanPhase::ended && held.disconnect.remaining_ms && *held.disconnect.remaining_ms >= 54'000
            && *held.disconnect.remaining_ms <= 57'000 && held.disconnect.can_keep_open && !held.rejoin.offered && !held.rejoin.can_continue_alone,
            label + "the host reads the countdown and its choice" + two_player_state(rig));
        expect(held.disconnect.peers.size() == 1 && held.disconnect.peers[0].peer == guest && held.disconnect.peers[0].lost && !held.disconnect.peers[0].can_kick,
            label + "only the guest is waited for, with no Kick");
        expect(away.phase != viewer::GalacticLanPhase::ended && away.rejoin.offered && away.rejoin.can_continue_alone && away.rejoin.host_waits
            && away.rejoin.holder == host && !away.disconnect.remaining_ms && !away.disconnect.can_keep_open, label + "the guest reads its choices" + two_player_state(rig));
        match.until(keep_open_ms.value_or(58'000));
        expect(match.tick(host) == stood && match.active(host, guest), label + "the host stands still and holds the seat" + two_player_state(rig));
        if (keep_open_ms) rig.matches[host]->keep_seats_open();
    }
    const auto from = match.tick(host);
    const bool waited_1 = match.wait([&] { return match.tick(host) > from + 30 && !match.active(host, guest); }, 8'000);
    expect(waited_1, label + "the host plays on" + two_player_state(rig));
    std::cout << "down to two | " << label << "the host moved again " << rig.now - match.lost_at << " ms after the loss\n";
    const auto whole = match.view(host);
    expect(whole.phase == viewer::GalacticLanPhase::departed && !whole.split && whole.recovery_anchor && whole.recovery_refusal.empty()
        && std::count(whole.departed_lost.begin(), whole.departed_lost.end(), eawr::sim::SeatId{guest + 1}) == 1,
        label + "its campaign is whole and names the lost player" + two_player_state(rig));
    if (room.online) match.until(62'000); // the guest can not know that the host chose earlier
    else match.wait([] { return false; }, 2'000);
    const auto away = match.view(guest);
    const auto stands = match.tick(guest);
    expect(away.rejoin.offered && away.rejoin.can_continue_alone && !away.rejoin.host_waits && away.rejoin.holder == host && !away.split
        && away.rejoin.unavailable.empty(), label + "the guest may rejoin or continue alone" + two_player_state(rig));
    match.wait([] { return false; }, 2'000);
    expect(match.tick(guest) == stands, label + "and stands still until it chooses");
    match.heal();
    const auto healed = rig.now;
    const bool waited_2 = match.wait([&] { return match.returned(guest); }, 90'000);
    expect(waited_2, label + "the guest returns" + two_player_state(rig));
    if (!match.returned(guest)) return;
    std::cout << "down to two | " << label << "the guest was back " << rig.now - healed << " ms after the link\n";
    match.one_campaign(match.two, "after the return: ");
    match.earlier_one_returns(match.two);
}
void down_to_two_back_in_time(const DownToTwo::Case& room) {
    DownToTwo match(room, "back after 20 s");
    match.cut();
    match.until(20'000);
    match.heal();
    match.plays_on(match.two, 20, "both go on where they stopped");
    expect(match.rig.publications[match.guest] == 0 && match.rig.publications[match.host] == 0, match.label + "with no return");
    match.one_campaign(match.two, "after the hold: ");
    match.earlier_one_returns(match.two);
}
void down_to_two_continue_alone(const DownToTwo::Case& room) {
    DownToTwo match(room, "the guest continues alone");
    auto& rig = match.rig; const auto& label = match.label;
    const auto host = match.host, guest = match.guest;
    match.cut();
    const bool waited_3 = match.wait([&] { return match.view(guest).rejoin.can_continue_alone; }, 10'000);
    expect(waited_3, label + "the choice is offered" + two_player_state(rig));
    const auto stood = match.tick(guest);
    rig.matches[guest]->continue_alone();
    const bool waited_4 = match.wait([&] { return match.tick(guest) > stood + 30; }, 5'000);
    expect(waited_4, label + "the guest plays on at once" + two_player_state(rig));
    const auto alone = match.view(guest);
    expect(alone.split && alone.phase == viewer::GalacticLanPhase::departed && !alone.rejoin.offered && !alone.rejoin.can_continue_alone
        && !match.active(guest, host), label + "in a campaign of its own" + two_player_state(rig));
    match.until(66'000);
    expect(match.plays(host) && !match.active(host, guest), label + "the host's campaign stays whole" + two_player_state(rig));
    match.heal();
    const auto alone_at = match.tick(guest), host_at = match.tick(host);
    match.wait([] { return false; }, 5'000);
    expect(match.tick(guest) > alone_at + 30 && match.tick(host) > host_at + 30 && rig.publications[guest] == 0, label + "a connection that is back joins nothing" + two_player_state(rig));
    match.earlier_one_returns({host});
    expect(match.view(guest).split && match.view(guest).phase != viewer::GalacticLanPhase::ended, label + "the split campaign plays on" + two_player_state(rig));
}
// On a LAN the host may only see the connection replaced (#11359): what was in flight is lost, so the guest departs and returns.
void down_to_two_short_cut(const DownToTwo::Case& room) {
    DownToTwo match(room, "a short cut only the guest sees");
    auto& rig = match.rig; const auto& label = match.label;
    const auto host = match.host, guest = match.guest;
    { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.links_[guest][host] = false; rig.pipes.swallowed.insert({host, guest}); }
    match.lost_at = rig.now;
    match.until(3'000);
    { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.swallowed.clear(); }
    match.heal();
    const bool waited_5 = match.wait([&] { return match.returned(guest) || (room.online && match.tick(host) > 100 && match.tick(guest) > 100); }, 60'000);
    expect(waited_5, label + "the guest is back" + two_player_state(rig));
    expect(match.plays(host), label + "the host keeps its campaign" + two_player_state(rig));
    match.one_campaign(match.two, "after the cut: ");
}
void down_to_two_quit(const DownToTwo::Case& room, const bool host_quits) {
    DownToTwo match(room, host_quits ? "the host quits" : "the guest quits");
    const auto stays = host_quits ? match.guest : match.host, leaves = host_quits ? match.host : match.guest;
    const auto pressed = match.rig.now;
    match.quit(leaves);
    match.plays_on({stays}, 60, "the last player goes on");
    const auto view = match.view(stays);
    expect(match.plays(stays) && match.rig.now - pressed < 8'000 && std::count(view.departed_quit.begin(), view.departed_quit.end(), eawr::sim::SeatId{leaves + 1}) == 1
        && !view.rejoin.offered && !view.rejoin.can_continue_alone, match.label + "at once, in the whole campaign" + two_player_state(match.rig));
    match.earlier_one_returns({stays});
}
// The second player drops while the first one's departure is still being agreed. Whatever each side knew by then, there is never more
// than one whole campaign, and never a guest that plays on without having chosen to.
void down_to_two_overlapping_losses(const DownToTwo::Case& room, const unsigned lead) {
    DownToTwo match(room, "the second loss " + std::to_string(lead) + " rounds after the first", false);
    auto& rig = match.rig; const auto& label = match.label;
    match.lose(room.gone.front());
    if (room.online) { match.until(5'000); rig.matches[match.host]->keep_seats_open(); }
    for (unsigned round = 0; round < lead; ++round) match.round();
    match.cut();
    const auto from = std::max(match.tick(match.host), match.tick(match.guest));
    const auto both_out = [&] { return match.view(match.host).phase == viewer::GalacticLanPhase::ended && match.view(match.guest).phase == viewer::GalacticLanPhase::ended; };
    match.skip([&] { return both_out() || match.tick(match.host) > from + 40; }, 400'000);
    const bool host_plays = match.plays(match.host) && match.tick(match.host) > from + 40;
    std::cout << "down to two | " << label << (host_plays ? "the host plays on after " : "nobody plays on after ") << rig.now - match.lost_at << " ms\n";
    expect(host_plays || both_out(), label + "it settles" + two_player_state(rig));
    expect(match.tick(match.guest) <= from + 8 && !match.view(match.guest).split, label + "the guest never plays on by itself" + two_player_state(rig));
    if (!host_plays) return;
    match.skip([&] { return match.view(match.guest).phase == viewer::GalacticLanPhase::ended; }, 400'000);
    match.heal();
    const bool came = match.wait([&] { return match.returned(match.guest); }, 90'000);
    expect(came, label + "the guest returns" + two_player_state(rig));
    if (match.returned(match.guest)) match.one_campaign(match.two, "after the return: ");
}
// The one player who lost everybody at once is not the host of two: the others play on, and it comes back to them.
void down_to_two_not_when_everybody_is_lost(const DownToTwo::Case& room) {
    DownToTwo match(room, "the lower seat loses both others", false);
    auto& rig = match.rig; const auto& label = match.label;
    match.lose(room.gone.front());
    if (room.online) { match.until(5'000); rig.matches[match.host]->keep_seats_open(); }
    const auto from = match.tick(room.gone.front());
    match.plays_on(match.two, 60, "the two others play on");
    const bool ended = match.skip([&] { return match.view(room.gone.front()).phase == viewer::GalacticLanPhase::ended; }, 400'000);
    match.round(); // the choices are published at the start of a pass, the match ended later in the last one
    expect(ended && match.tick(room.gone.front()) <= from + 8 && match.view(room.gone.front()).rejoin.offered && !match.view(room.gone.front()).rejoin.can_continue_alone,
        label + "the lost one stands still and may only rejoin" + two_player_state(rig));
    match.earlier_one_returns(match.two);
}
void down_to_two_contracts(const bool online) {
    // Each case is reported even when an earlier one fails.
    const auto one = [](const auto& scenario) {
        try { scenario(); }
        catch (const std::exception& error) { expect(false, s_scenario + "threw: " + error.what()); }
    };
    using Case = DownToTwo::Case;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        one([&] { down_to_two_and_back(Case{.online = online, .workers = workers}, 5'000); });
        one([&] { down_to_two_continue_alone(Case{.online = online, .workers = workers}); });
    }
    for (const auto workers : {1U, 4U}) {
        one([&] { down_to_two_and_back(Case{.online = online, .gone = {0}, .workers = workers}, 5'000); }); // the host itself was lost first
        one([&] { down_to_two_and_back(Case{.online = online, .gone = {1}, .quits = true, .workers = workers}, {}); });
        one([&] { down_to_two_short_cut(Case{.online = online, .workers = workers}); });
        // #12145: after the host quit, the player it had removed is told by the one who stayed.
        for (const bool host_quits : {true, false}) one([&] { down_to_two_quit(Case{.online = online, .workers = workers}, host_quits); });
    }
    one([&] { down_to_two_continue_alone(Case{.online = online, .gone = {0}, .quits = true, .workers = 2}); });
    one([&] { down_to_two_and_back(Case{.online = online, .gone = {3, 1}, .workers = 2}, 5'000); });
    // #12145: the host removed the first one and was lost itself; the first one is back before it.
    for (const auto workers : {1U, 4U}) one([&] { down_to_two_and_back(Case{.online = online, .gone = {3, 0}, .workers = workers}, 5'000); });
    // The same with the host back first.
    one([&] { down_to_two_and_back(Case{.online = online, .gone = {3, 0}, .workers = 4, .latest_first = true}, 5'000); });
    one([&] { down_to_two_not_when_everybody_is_lost(Case{.online = online, .gone = {0}, .workers = 2}); });
    for (const unsigned lead : {0U, 1U, 2U, 3U, 5U, 8U, 200U}) one([&] { down_to_two_overlapping_losses(Case{.online = online, .workers = lead % 2 ? 1U : 4U}, lead); });
    if (!online) return;
    for (const auto workers : {1U, 4U}) one([&] { down_to_two_back_in_time(Case{.online = true, .workers = workers}); });
    one([&] { down_to_two_back_in_time(Case{.online = true, .gone = {0}, .workers = 2}); });
    one([&] { down_to_two_back_in_time(Case{.online = true, .adaptive = true, .workers = 2}); });
}
// #11421: without the online room's hold, the guest's own link goes from closed to connecting within one long step, so the first the guest
// hears of its loss is a refused frame of this kind. Its match freezes at once as a lost connection, with its two choices.
void two_player_guest_send_refused(const std::uint8_t kind, const std::uint32_t workers, const bool alone = false) {
    const std::string label = "two players, the guest's link opens again under a frame of kind " + std::to_string(kind)
        + (alone ? ", continues alone" : ", rejoins") + ", workers " + std::to_string(workers) + ": ";
    s_scenario = label;
    const bool adaptive = kind == net::timing_ready_kind;
    const bool saves = kind == net::checkpoint_drain_kind || kind == net::checkpoint_proof_kind;
    RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, 30'000, true, {}, adaptive, 10, false, true, {}, two_player_ai_turns());
    if (!adaptive) rig.run(60); // an adaptive match proposes its first delay change early
    { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.falls_from = 1; rig.pipes.falls_under = kind; }
    const auto fell = [&] { const std::lock_guard lock(rig.pipes.mutex); return static_cast<bool>(rig.pipes.connecting_[0]); };
    const std::vector<LiveGameOrder> save{LiveGameOrder{{1}, galactic::SaveRequest{1, false, false, false}, {}}};
    for (unsigned round = 0; round < 400 && !fell(); ++round) {
        rig.step(0, true, saves && round == 0 ? std::span<const LiveGameOrder>(save) : std::span<const LiveGameOrder>{});
        rig.step(1, true);
    }
    expect(fell(), label + "the guest sent such a frame" + two_player_state(rig));
    if (!fell()) return;
    {
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.links_[0][1] = rig.pipes.links_[1][0] = false;
        rig.pipes.inbox_[0].clear(); rig.pipes.inbox_[1].clear();
    }
    const auto from = rig.now;
    const auto frozen = [&] { return rig.matches[1]->view().phase == viewer::GalacticLanPhase::ended; };
    while (!frozen() && rig.now - from < 500) { rig.step(0, true); rig.step(1, true); }
    for (unsigned drain = 0; drain < 4; ++drain) rig.step(1, true);
    const auto guest = rig.matches[1]->view();
    const auto said = two_player_state(rig);
    expect(rig.transports[1]->link(0) == net::LinkState::connecting, label + "the guest's link never read closed");
    expect(guest.phase == viewer::GalacticLanPhase::ended
        && (guest.reason == viewer::GalacticLanReason::link_lost || guest.reason == viewer::GalacticLanReason::stalled),
        label + "the guest's match freezes at once as a lost connection" + said);
    expect(guest.rejoin.offered && guest.rejoin.can_continue_alone && guest.rejoin.unavailable.empty() && !guest.split,
        label + "the guest is offered Rejoin and continue alone" + said);
    const auto host_departed = [&] { return !rig.games[0]->galaxy().seats()[1].active; };
    for (unsigned round = 0; round < 4000 && !host_departed(); ++round) { rig.step(0, true); rig.step(1, true); }
    expect(host_departed() && rig.matches[0]->view().phase == viewer::GalacticLanPhase::departed, label + "the host plays on" + two_player_state(rig));
    if (!frozen() || !host_departed()) return;
    if (alone) {
        const auto stands = rig.games[1]->completed_tick();
        rig.matches[1]->continue_alone();
        for (unsigned round = 0; round < 4000 && rig.games[1]->completed_tick() < stands + 60; ++round) rig.step(1, true);
        expect(rig.games[1]->completed_tick() >= stands + 60 && rig.matches[1]->view().split
            && rig.matches[1]->view().phase == viewer::GalacticLanPhase::departed, label + "the guest plays on alone" + two_player_state(rig));
        return;
    }
    {
        const std::lock_guard lock(rig.pipes.mutex);
        rig.pipes.connecting_[0] = false;
        rig.pipes.links_[0][1] = rig.pipes.links_[1][0] = true;
        rig.pipes.inbox_[0].clear(); rig.pipes.inbox_[1].clear();
    }
    const auto outcome = rejoin_guest_of_two(rig, label);
    expect(outcome == net::GalacticRecoveryRefusal::none, label + "the guest returns (" + std::string(net::galactic_recovery_reason(outcome)) + ")" + two_player_state(rig));
    if (outcome != net::GalacticRecoveryRefusal::none) return;
    static_cast<void>(rig.drivers[0]->take_agreed_save()); // the result of the save the loss met; the saves below read their own
    expect_one_campaign_of_two(rig, label, 1, !adaptive);
}
// The other side of the rule: a frame refused by the same, still open link is a fault and no lost connection.
void two_player_guest_open_link_refuses(const std::uint8_t kind, const std::uint32_t workers) {
    const std::string label = "two players, the guest's open link refuses a frame of kind " + std::to_string(kind) + ", workers " + std::to_string(workers) + ": ";
    s_scenario = label;
    RecoveryPeers rig(2, workers, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, true);
    rig.run(60);
    { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.refuses_open_from = 1; rig.pipes.refused_kind = kind; }
    const auto ended = [&] { return rig.matches[1]->view().phase == viewer::GalacticLanPhase::ended; };
    for (unsigned round = 0; round < 200 && !ended(); ++round) { rig.step(0, true); rig.step_may_fail(1, true); }
    const auto guest = rig.matches[1]->view();
    const auto said = two_player_state(rig);
    expect(rig.transports[1]->link(0) == net::LinkState::open, label + "the link is open");
    expect(guest.phase == viewer::GalacticLanPhase::ended && guest.reason == viewer::GalacticLanReason::failed
        && guest.diagnostic_code == "EAWR-TEST-PIPE-REFUSED", label + "the refusal ends the guest's match as an error" + said);
    expect(!guest.rejoin.offered && !guest.rejoin.can_continue_alone, label + "no Rejoin is offered" + said);
}

void two_player_busy_cut_contracts() {
    // Each case is reported even when an earlier one fails.
    const auto one = [](const BusyCut& cut, const std::uint32_t workers) {
        try { two_player_busy_cut(cut, workers); }
        catch (const std::exception& error) { expect(false, s_scenario + "threw: " + error.what()); }
    };
    for (const unsigned lead : {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 12U, 14U}) one({.lead = lead}, lead % 2 ? 1U : 4U);
    for (const unsigned lead : {3U, 4U, 5U, 8U}) one({.lead = lead, .cut_ms = 12'000}, 1U);
    for (const unsigned lead : {2U, 4U, 5U, 8U, 12U}) one({.lead = lead, .handshake = false}, 1U);
    for (const auto kind : {net::sealed_batch_kind, net::desync_combined_kind, net::checkpoint_drain_kind, net::checkpoint_cutoff_kind,
             net::checkpoint_proof_kind, net::checkpoint_release_kind})
        for (const auto workers : {1U, 4U}) one({.falls_under = kind}, workers);
    one({.falls_under = net::timing_proposal_kind, .adaptive = true}, 1U);
    // #11421: the same on the guest's side.
    const auto guest = [](const auto& scenario) {
        try { scenario(); }
        catch (const std::exception& error) { expect(false, s_scenario + "threw: " + error.what()); }
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        for (const auto kind : {net::sealed_batch_kind, net::desync_combined_kind, net::checkpoint_drain_kind, net::checkpoint_proof_kind, net::timing_ready_kind})
            guest([&] { two_player_guest_send_refused(kind, workers); });
        guest([&] { two_player_guest_send_refused(net::sealed_batch_kind, workers, true); });
        for (const auto kind : {net::sealed_batch_kind, net::desync_combined_kind})
            guest([&] { two_player_guest_open_link_refuses(kind, workers); });
    }
}

// #11408: the named scenarios are a CTest entry of their own (--hot-join); a new one goes here.
void hot_join_scenarios() {
    // Hot join PR B first: the fresh base, then S's.
    run_scenarios("fresh base on a rejoin request", recovery_fresh_base_contracts);
    run_scenarios("returner fails at the base tick", recovery_returner_fails_during_rebase_contracts);
    run_scenarios("one survivor misses the base", recovery_partial_base_keeps_one_history_contracts);
    run_scenarios("two sources at once", recovery_two_sources_keep_one_history_contracts);
    run_scenarios("fence follows the replay progress", recovery_fence_follows_progress_contracts);
    // Hot join PR S: each of these stands on its own, apart from the Rejoin entry test below.
    run_scenarios("source abort releases voters", recovery_source_abort_releases_voters_contracts);
    run_scenarios("slow returner, equal timeouts", recovery_slow_returner_equal_timeouts_contracts);
    run_scenarios("lost source settles together", recovery_lost_source_settles_together_contracts);
    run_scenarios("hold keeps orders", recovery_hold_keeps_orders_contracts);
    run_scenarios("quit seat refused", recovery_refuses_a_quit_seat_contracts);
    run_scenarios("failed publication costs only the returner", recovery_failed_publication_costs_only_the_returner);
    run_scenarios("relay repair attempts", relay_repair_attempt_contracts);
    run_scenarios("relay failed attempt retried", relay_failed_attempt_is_retried_contracts);
    run_scenarios("relay rejoin press and expired hold", relay_rejoin_press_and_expired_hold_contracts);
    run_scenarios("dropped player", dropped_player_does_not_freeze_the_others);
    run_scenarios("kept open seat", kept_open_seat_goes_on_at_once);
    run_scenarios("one broken pair", one_broken_pair_keeps_every_seat);
    run_scenarios("host removes a player", host_removes_a_player);
    run_scenarios("host removes a returning player", host_removes_a_returning_player);
}

// #12715: a player who is out of the match, removed for a damaged message or after a lost connection, is back on a new connection and
// announces fences and bases for a player who never left. The others play on at full speed, and the real Rejoin still works.
void removed_player_speaks_only_for_itself(const bool room) {
    for (const bool damaged : {true, false}) {
        const auto label = std::string(damaged ? "removed for a damaged message" : "lost the connection") + (room ? ", online: " : ", LAN: ");
        std::optional<net::MeshIncidentOptions> mesh;
        if (room) mesh = viewer::online_room_mesh(held_room_hooks(), true);
        RecoveryPeers rig(3, 1, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false, mesh);
        rig.pipes.refusal_closes = true; rig.run(20);
        const auto drive = [&](const std::uint64_t ms, const std::uint64_t target, const bool third) {
            rig.now += ms;
            for (std::uint32_t peer = 0; peer < (third ? 3U : 2U); ++peer) rig.step(peer, peer != 2 && rig.games[peer]->completed_tick() < target);
        };
        if (damaged) {
            const std::array<std::uint8_t, 4> bytes{net::sealed_batch_kind, 1, 2, 3};
            for (const net::PeerIndex other : {0U, 1U}) require(rig.transports[2]->send(other, bytes));
        } else {
            const std::lock_guard lock(rig.pipes.mutex);
            for (const net::PeerIndex other : {0U, 1U}) rig.pipes.close_pair(other, 2);
        }
        const auto removed = [&] {
            for (const auto peer : {0U, 1U}) if (rig.matches[peer]->view().departed.empty() || rig.games[peer]->completed_tick() < 60) return false;
            // Online the removed player's own game goes on waiting for the room; it hears of the removal when its links are back.
            return room || rig.matches[2]->view().phase == viewer::GalacticLanPhase::ended;
        };
        const auto state = [&] {
            std::string text;
            for (std::uint32_t peer = 0; peer < 3; ++peer) {
                const auto view = rig.matches[peer]->view();
                text += " | peer " + std::to_string(peer) + " tick " + std::to_string(rig.games[peer]->completed_tick()) + " phase "
                    + std::to_string(static_cast<int>(view.phase)) + " departed " + std::to_string(view.departed.size()) + " '" + view.recovery_refusal + "'";
            }
            return text;
        };
        for (unsigned round = 0; round < 12'000 && !removed(); ++round) drive(24, 60, true);
        expect(removed(), label + "the others remove the player and play on" + state());
        if (!removed()) continue;
        for (unsigned drain = 0; drain < 4; ++drain) drive(0, 0, true);
        {
            const std::lock_guard lock(rig.pipes.mutex);
            for (const net::PeerIndex other : {0U, 1U}) rig.pipes.reopen_pair(other, 2);
        }
        std::uint64_t epoch = 1'000;
        for (const auto stage : {net::GalacticRecoveryStage::fence, net::GalacticRecoveryStage::rebase}) {
            const std::array<std::uint64_t, 2> before{rig.games[0]->completed_tick(), rig.games[1]->completed_tick()};
            constexpr unsigned messages = 8, rounds = 50; // one message in about 5 s of match time
            for (unsigned message = 0; message < messages; ++message) {
                ++epoch;
                for (const net::PeerIndex to : {0U, 1U}) {
                    const auto anchor = rig.matches[to]->view().recovery_anchor;
                    expect(anchor.has_value(), label + "the others hold a recovery base");
                    const net::GalacticRecoveryControl forged{epoch, rig.games[to]->completed_tick() + 10, 2, to == 0 ? 1U : 0U, stage,
                        anchor.value_or(net::GalacticRecoveryAnchor{}), {}};
                    require(rig.transports[2]->send(to, require(net::encode_galactic_recovery_control(forged))));
                }
                for (unsigned round = 0; round < rounds; ++round) drive(99, 1'000'000, false);
            }
            for (const auto peer : {0U, 1U}) {
                const auto played = rig.games[peer]->completed_tick() - before[peer];
                expect(played + 2 >= messages * rounds, label + "forged " + (stage == net::GalacticRecoveryStage::fence ? "fences" : "bases")
                    + " do not slow peer " + std::to_string(peer) + ": " + std::to_string(played) + " of " + std::to_string(messages * rounds) + " ticks");
            }
        }
        const auto target = std::max(rig.games[0]->completed_tick(), rig.games[1]->completed_tick()) + 4'000;
        const auto offered = [&] {
            const auto view = rig.matches[2]->view();
            return rig.publications[2] != 0 || (view.phase == viewer::GalacticLanPhase::ended && view.rejoin.offered);
        };
        for (unsigned round = 0; round < 2'000 && !offered(); ++round) { drive(4, target, true); std::this_thread::sleep_for(1ms); }
        auto pressed = rig.matches[2]->request_rejoin(); // busy when the new connection already started the return by itself
        for (unsigned round = 0; round < 5'000 && rig.publications[2] == 0; ++round) { drive(4, target, true); std::this_thread::sleep_for(1ms); }
        for (unsigned drain = 0; drain < 6; ++drain) drive(0, 0, true);
        expect(rig.publications[2] == 1, label + "the real Rejoin brings the player back" + state());
        if (rig.publications[2] != 1) continue;
        rig.run(std::max(rig.games[0]->completed_tick(), rig.games[1]->completed_tick()) + 40);
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256() && rig.games[0]->state_sha256() == rig.games[2]->state_sha256()
            && rig.games[0]->galaxy().seats()[2].active, label + "all three share one history");
    }
}

// #12715: of four players one returns. Everybody has voted, the votes to the source are held back, and then a voter refuses a damaged
// message of the source: its own session no longer listens to the source, whose decision it waits for. The link is repaired and the
// source gives the attempt up. The voter hears that and stays in the match.
void voter_stays_when_the_source_drops(const bool room) {
    const std::string label = room ? "source dropped after the vote, online: " : "source dropped after the vote, LAN: ";
    std::optional<net::MeshIncidentOptions> mesh;
    if (room) mesh = viewer::online_room_mesh(held_room_hooks(), true);
    RecoveryPeers rig(4, 1, 8U * 1024U * 1024U, 30'000, true, {}, false, 10, false, false, mesh);
    rig.pipes.refusal_closes = true; rig.run(20);
    {
        const std::lock_guard lock(rig.pipes.mutex);
        for (const net::PeerIndex other : {0U, 1U, 2U}) rig.pipes.close_pair(other, 3);
    }
    const auto removed = [&] {
        for (const auto peer : {0U, 1U, 2U}) if (rig.matches[peer]->view().departed.empty() || rig.games[peer]->completed_tick() < 60) return false;
        return room || rig.matches[3]->view().phase == viewer::GalacticLanPhase::ended;
    };
    for (unsigned round = 0; round < 12'000 && !removed(); ++round) {
        rig.now += 24;
        for (std::uint32_t peer = 0; peer < 4; ++peer) rig.step(peer, peer != 3 && rig.games[peer]->completed_tick() < 60);
    }
    expect(removed(), label + "the fourth player is removed");
    if (!removed()) return;
    for (unsigned drain = 0; drain < 4; ++drain) for (std::uint32_t peer = 0; peer < 4; ++peer) rig.step(peer, false);

    std::vector<std::size_t> held;
    for (const net::PeerIndex voter : {1U, 2U, 3U}) held.push_back(rig.pipes.defer(voter, 0, net::GalacticRecoveryStage::vote));
    {
        const std::lock_guard lock(rig.pipes.mutex);
        for (const net::PeerIndex other : {0U, 1U, 2U}) rig.pipes.reopen_pair(other, 3);
    }
    auto pressed = rig.matches[3]->request_rejoin();
    const auto voted = [&] { return std::all_of(held.begin(), held.end(), [&](const auto index) { return rig.pipes.held[index].blocked; }); };
    for (unsigned round = 0; round < 20'000 && !voted(); ++round) {
        for (std::uint32_t peer = 0; peer < 4; ++peer) rig.step(peer, peer != 3 && rig.games[peer]->completed_tick() < 4'000);
        std::this_thread::sleep_for(1ms);
    }
    expect(voted(), label + "everybody voted");
    if (!voted()) return;

    require(rig.transports[0]->send(1, std::array<std::uint8_t, 4>{net::sealed_batch_kind, 1, 2, 3}));
    const auto pass = [&](const std::uint64_t ms) {
        rig.now += ms;
        // The held votes also cost the source its attempt: what the other games make of that is not this test's question.
        for (std::uint32_t peer = 0; peer < 4; ++peer) { try { rig.step(peer, peer != 3); } catch (const std::exception&) {} }
    };
    pass(1);
    expect(rig.transports[1]->link(0) == net::LinkState::closed, label + "the voter refuses the source's damaged message");
    { const std::lock_guard lock(rig.pipes.mutex); rig.pipes.reopen_pair(0, 1); }
    const auto began = rig.now;
    std::uint64_t left = 0;
    while (rig.now - began < 200'000 && !left) { // a voter without a decision leaves after 134 s
        pass(99);
        if (recovery_quarantined_view(rig.matches[1]->view())) left = rig.now - began;
    }
    expect(!left, label + "the voter stays in the match, not pushed out after " + std::to_string(left / 1000) + " s");
}

void out_and_ended(DownToTwo& match, const net::PeerIndex gone, const std::vector<net::PeerIndex>& stayed) {
    match.lose(gone);
    if (match.room.online) { match.until(5'000); match.rig.matches[stayed.front()]->keep_seats_open(); }
    expect(match.wait([&] { return std::all_of(stayed.begin(), stayed.end(), [&](const auto peer) { return !match.active(peer, gone); }); }, 60'000),
        match.label + "peer " + std::to_string(gone) + " is out" + two_player_state(match.rig));
}
void linked_again(DownToTwo& match, const net::PeerIndex peer, const std::vector<net::PeerIndex>& others) {
    for (const auto other : others) match.set_pair(peer, other, true);
    const std::lock_guard lock(match.rig.pipes.mutex); ++match.rig.pipes.generation_[peer];
}
std::size_t aborted_returns(const RecoveryPeers& rig) {
    return static_cast<std::size_t>(std::count_if(rig.logs.begin(), rig.logs.end(), [](const auto& line) { return line.find("event=recovery-abort") != std::string::npos; }));
}
std::uint64_t voted_barrier(RecoveryPeers& rig, const net::PeerIndex peer) {
    const std::lock_guard lock(rig.pipes.mutex);
    const auto vote = rig.pipes.latest_vote.find(peer);
    return vote == rig.pipes.latest_vote.end() ? 0 : require(net::decode_galactic_recovery_control(vote->second)).barrier;
}
void nobody_who_stayed_is_out(const RecoveryPeers& rig, const std::vector<net::PeerIndex>& stayed, const std::uint64_t barrier, const std::string& label) {
    for (const auto peer : stayed) {
        const auto view = rig.matches[peer]->view();
        expect(!recovery_quarantined_view(view) && view.phase != viewer::GalacticLanPhase::ended && rig.games[peer]->completed_tick() > barrier,
            label + "peer " + std::to_string(peer) + " plays on" + two_player_state(rig));
        for (const auto other : stayed) expect(rig.games[peer]->galaxy().seats()[other].active, label + "peer " + std::to_string(other) + " keeps its seat on peer " + std::to_string(peer));
    }
}
// Between the commit and the release ordinary messages are kept for later. Somebody who sends more than may be kept loses its connection to
// the player it sent them to. That player, and everybody else, stays in the match.
void send_too_much(RecoveryPeers& rig, const net::PeerIndex from, const net::PeerIndex to, const bool in_parts) {
    const std::vector<std::uint8_t> bytes(net::max_batch_bytes + (in_parts ? 0U : 6U), net::sealed_batch_kind);
    for (unsigned part = 0; part < (in_parts ? 9U : 1U); ++part) require(rig.transports[from]->send(to, bytes));
}
// #13570: a player who stayed does it while somebody else returns: to the host, to another player who stayed, or to the returner.
void player_sends_too_much(const bool online, const net::PeerIndex to, const bool in_parts) {
    const net::PeerIndex returner = 2, sender = 3;
    DownToTwo match({.online = online, .gone = {2, 3}, .workers = 2}, std::string("one who stayed sends ") + (in_parts ? "too many messages" : "a message that is too long")
        + " to peer " + std::to_string(to) + " during a return", false);
    auto& rig = match.rig; const auto& label = match.label;
    rig.pipes.refusal_closes = true;
    out_and_ended(match, returner, {0, 1, 3});
    match.skip([&] { return match.view(returner).phase == viewer::GalacticLanPhase::ended; }, 400'000);
    const auto held = rig.pipes.defer(returner, 0, net::GalacticRecoveryStage::published); // so that the release waits
    linked_again(match, returner, {0, 1, 3});
    { const std::lock_guard lock(rig.pipes.mutex); for (const net::PeerIndex other : {0U, 1U, 3U}) ++rig.pipes.pair_connection[{std::min(other, returner), std::max(other, returner)}]; }
    const auto blocked = [&] { const std::lock_guard lock(rig.pipes.mutex); return rig.pipes.held.at(held).blocked; };
    expect(match.wait(blocked, 90'000), label + "everybody has the new core" + two_player_state(rig));
    if (!blocked()) return;
    for (unsigned pass = 0; pass < 10; ++pass) match.round();
    const auto barrier = voted_barrier(rig, returner);
    std::erase(match.playing, sender); // only its connection speaks from here on
    send_too_much(rig, sender, to, in_parts);
    for (unsigned pass = 0; pass < 12; ++pass) match.round();
    expect(!rig.pipes.link_up(to, sender), label + "its connection is closed" + two_player_state(rig));
    rig.pipes.release(held);
    for (unsigned pass = 0; pass < 10; ++pass) match.round();
    out_and_ended(match, sender, {0, 1, 2});
    nobody_who_stayed_is_out(rig, {0, 1, 2}, barrier, label);
    expect(match.returned(returner) && aborted_returns(rig) == 0, label + "the return completes" + two_player_state(rig));
    match.plays_on({0, 1, 2}, 40, "they play on");
    std::uint64_t level{}; for (const net::PeerIndex peer : {0U, 1U, 2U}) level = std::max(level, match.tick(peer));
    rig.run(level + 40, false); // everybody but the sender, to one tick
    expect_equal_checkpoints(rig, {0, 1, 2}, label);
}
void excess_input_contracts() {
    const auto one = [](const auto& scenario) {
        try { scenario(); }
        catch (const std::exception& error) { expect(false, s_scenario + "threw: " + error.what()); }
    };
    for (const bool online : {false, true}) for (const bool in_parts : {false, true})
        for (const net::PeerIndex to : {0U, 1U, 2U}) one([&] { player_sends_too_much(online, to, in_parts); });
}

void live_recovery_protocol_contracts() {
    // An abort inside the Rejoin entry case is a failure of its own and does not hide the contracts after it.
    try { rejoin_entry_contracts(); } catch (const std::exception& error) { expect(false, std::string("the Rejoin entry case aborted: ") + error.what()); }
    recovery_chat_rebind_before_first_pump();
    recovery_voted_refusal_interleaving_contracts();
    run_scenarios("a refusal without a reason", recovery_refusal_without_a_reason_contracts);
    {
        RecoveryPeers rig(2, 1, 8U * 1024U * 1024U, 30'000, false);
        rig.run(20);
        expect(!rig.matches[0]->view().recovery_anchor
            && rig.matches[0]->view().recovery_refusal == "checkpoint_unavailable",
            "an unavailable loading base allows the match to start normally");
        expect(rig.recover(0, 20) == net::GalacticRecoveryRefusal::unavailable,
            "rejoin without a loading base refuses with checkpoint_unavailable");
        rig.run(40);
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256()
            && rig.publications[0] == 0 && rig.publications[1] == 0,
            "optional recovery refusal leaves both live owners advancing equally");
    }
    {
        RecoveryPeers rig(2, 1); rig.run(20);
        require(rig.transports[1]->send(0, std::array<std::uint8_t, 1>{net::gc_recovery_request_kind}));
        rig.step(0, false);
        expect(rig.matches[0]->view().recovery_refusal == "malformed_catchup", "malformed live requests give a named candidate refusal");
        std::vector<std::uint8_t> oversized(net::save_chunk_bytes + 257, 0); oversized.front() = net::gc_recovery_log_kind;
        require(rig.transports[1]->send(0, oversized)); rig.step(0, false);
        expect(rig.matches[0]->view().recovery_refusal == "catchup_limit", "oversized live catch-up bypasses gameplay failure and refuses by name");
        rig.run(40);
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256(), "hostile recovery packets never abort or mutate the running match");
    }
    for (const auto outlier : {0U, 2U}) {
        RecoveryPeers rig(3, 2); rig.run(20);
        require(rig.games[outlier]->submit({{20, {1}, 999}, galactic::DebugSetPlanetOwner{rig.setup.planets.front().id, 3}}));
        bool recovered = false;
        for (unsigned round = 0; round < 20'000; ++round) {
            for (std::uint32_t peer = 0; peer < 3; ++peer) rig.step(peer, rig.games[peer]->completed_tick() < 60);
            if (rig.publications[outlier] && std::all_of(rig.games.begin(), rig.games.end(), [](const auto& game) { return game->completed_tick() == 60; })) {
                recovered = true; break;
            }
            std::this_thread::sleep_for(1ms);
        }
        expect(recovered && rig.publications[outlier] == 1, "diagnosed minority automatically restores from the authenticated three-peer majority, including a divergent host");
        for (const auto& game : rig.games) expect(game->state_sha256() == rig.games.front()->state_sha256(), "automatic outlier recovery converges without restarting the healthy owners");
    }
    // Three players: a returner that has not departed. Of two, the guest departs first (two_player_*).
    for (const auto peers : {3U}) for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool saved_first : {false, true}) {
        RecoveryPeers rig(peers, workers);
        rig.run(20);
        // The survivors' base before this return is the tick-zero capture or an agreed save.
        std::vector<std::uint32_t> all;
        for (std::uint32_t peer = 0; peer < peers; ++peer) all.push_back(peer);
        if (saved_first) expect_one_history_and_a_save(rig, all, 0, "save before a temporary drop: ");
        const auto from = rig.games[0]->completed_tick();
        const std::array<LiveGameOrder, 1> pause{{{{1}, galactic::PauseGalaxy{}, {}}}};
        rig.step(0, true, pause); rig.run(from + 12);
        for (unsigned stall = 0; stall < 12; ++stall)
            for (std::uint32_t peer = 0; peer + 1 < peers; ++peer) rig.step(peer, true);
        expect(rig.recover(0, from + 80) == net::GalacticRecoveryRefusal::none,
            "temporary open-stream drop recovers before D5 through real live recovery messages on 1/2/4/8 workers");
        expect(rig.publications.back() == 1 && rig.publications.front() == 0,
            "only the returning owner is replaced; survivors retain their running game");
        rig.run(from + 90);
        const auto state = rig.games.front()->state_sha256();
        for (const auto& game : rig.games) expect(game->state_sha256() == state, "live recovery peers converge at N+k during a player pause");
        const std::array<LiveGameOrder, 1> resume{{{{1}, galactic::ResumeGalaxy{}, {}}}};
        rig.step(0, true, resume); rig.run(from + 110);
        for (const auto& game : rig.games) expect(game->state_sha256() == rig.games.front()->state_sha256(), "recovered paused match resumes equally");
        expect_one_history_and_a_save(rig, all, 0, std::string("after a temporary drop") + (saved_first ? " over a saved base: " : ": "));
    }
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        RecoveryPeers rig(3, workers); rig.run(20);
        rig.pipes.open_[2] = false;
        rig.run(60, false); // the two survivors complete the original departure agreement
        expect(!rig.games.front()->galaxy().seats()[2].active, "three-peer drop applies the existing fallback before recovery");
        rig.pipes.open_[2] = true;
        expect(rig.recover(0, 600) == net::GalacticRecoveryRefusal::none, "departed third peer rejoins its authenticated saved seat");
        rig.run(220);
        for (const auto& game : rig.games) {
            expect(game->state_sha256() == rig.games.front()->state_sha256(), "departed rejoin converges after the recorded SeatRejoin");
            expect(game->galaxy().seats()[2].active, "saved human seat is active again after proof");
        }
    }
    {
        RecoveryPeers rig(3, 1, 8U * 1024U * 1024U, 1500); rig.run(20);
        rig.pipes.open_[2] = false; rig.run(60, false); rig.pipes.open_[2] = true;
        rig.pipes.drop_on_commit = 2;
        const auto lost_after_commit = rig.recover(0, 600);
        // The survivors close their links to the returner that did not publish; a returner that then reaches nobody drops the attempt
        // as lost-source (hot join PR S) instead of waiting for its own deadline. Either is a named refusal, never a rollback.
        expect(lost_after_commit == net::GalacticRecoveryRefusal::stale_barrier || lost_after_commit == net::GalacticRecoveryRefusal::source_lost,
            "a returner lost after commit has a named refusal without rolling back the published survivors ("
                + std::string(net::galactic_recovery_reason(lost_after_commit)) + ")");
        rig.run(220, false);
        expect(rig.games[0]->state_sha256() == rig.games[1]->state_sha256() && rig.publications[2] == 0,
            "survivors finish the new frontier and ordinary departure after a partial cutover delivery");
    }
    {
        RecoveryPeers rig(3, 2); rig.run(20); rig.pipes.open_[0] = false;
        for (unsigned round = 0; round < 2000 && (rig.games[1]->completed_tick() < 60 || rig.games[2]->completed_tick() < 60); ++round) {
            rig.step(1, rig.games[1]->completed_tick() < 60); rig.step(2, rig.games[2]->completed_tick() < 60);
        }
        expect(rig.games[1]->completed_tick() == 60 && rig.games[2]->completed_tick() == 60, "survivors retain the original policy after the host drops");
        rig.pipes.open_[0] = true;
        expect(rig.recover(1, 600, 0) == net::GalacticRecoveryRefusal::none, "a non-host source authenticates a returning saved host seat");
        rig.run(220);
        for (const auto& game : rig.games) expect(game->state_sha256() == rig.games.front()->state_sha256(), "returning host and both survivors converge");
        expect(rig.publications[0] == 1 && rig.publications[1] == 0, "host recovery swaps the returning owner only");
    }
    {
        RecoveryPeers rig(2, 1); rig.run(20); rig.pipes.open_[1] = false; rig.run(40, false);
        const auto host = rig.matches[0]->view();
        expect(host.recovery_anchor && !host.split && host.recovery_refusal.empty(), "the host of two keeps its recovery base when the guest drops");
    }
    {
        // Failed agreement: the source's vote reaches the returner with a different sealed-log digest. The
        // returner's own proof cannot match it, so no side commits, nothing is published, and the host goes on.
        RecoveryPeers rig(2, 1); rig.run(20);
        rig.pipes.open_[1] = false; rig.run(40, false); rig.pipes.open_[1] = true; // the guest departs, then asks
        rig.pipes.tamper_vote_from = 0;
        expect(rig.recover(0, 600) == net::GalacticRecoveryRefusal::state_hash,
            "a recovery vote that disagrees on the sealed log is refused by name");
        rig.pipes.tamper_vote_from.reset();
        expect(rig.publications[0] == 0 && rig.publications[1] == 0,
            "failed recovery agreement publishes no owner on either side");
        const auto after = rig.games[0]->completed_tick();
        rig.run(after + 60, false);
        expect(rig.games[0]->completed_tick() == after + 60 && rig.rejected[0].empty() && !rig.matches[0]->view().split,
            "the host plays on after a failed recovery agreement");
    }
}

// #7826: the story's pause/resume pair (a mod's filter pressed while paused) is applied by the session, not sent by a seat.
// So nothing on the wire carries a debounce exemption: a seat that spams resume/pause (a forged or modified client) is
// still debounced on every peer, and both peers keep equal digests.
void forged_pause_spam_stays_debounced(const std::array<std::size_t, 2> workers) {
    const std::string label = "forged pause spam, workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
    Pair pair(versus_setup(), workers);
    expect(pair.run_to(20), label + "both peers reach tick 20");
    pair.order(0, galactic::PauseGalaxy{});
    expect(pair.run_to(60) && pair.pause(0) > 0 && pair.pause(1) > 0, label + "paused");
    for (int round = 0; round < 6; ++round) {
        pair.order(0, galactic::ResumeGalaxy{});
        pair.order(0, galactic::PauseGalaxy{}); // the re-pause right after the resume is inside the debounce
    }
    expect(pair.run_to(120) && pair.pause(0) == 0 && pair.pause(1) == 0,
        label + "the re-pauses inside the debounce are refused on both peers");
    for (auto& live : pair.lives) live->stop();
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), label + "equal digests");
}

// #7826: a story toggle (the session's own clock change) and the seats' pause debounce do not touch each other. After a human
// resume the one-second window is open; the story's pause inside it is applied (the debounce never meets it), the human's own
// re-pause inside the window is still refused, on both peers; once the window ends the human pause is taken as before.
void story_toggle_leaves_the_pause_debounce_alone(const std::array<std::size_t, 2> workers) {
    const std::string label = "story toggle and debounce, workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
    Pair pair(versus_setup(), workers, LiveGameSession::Pacing::driven, 3000, 0);
    const auto services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
    services->configure = [](eawr::campaign::GameSession& game) {
        namespace story = eawr::sim::galactic::story;
        story::EventDef click;
        click.name = "PAUSE_TOGGLE"; click.type = "STORY_CLICK_GUI"; click.params[0] = {"b_go"}; click.perpetual = true;
        click.reward_type = "FORCE_CLICK_GUI"; click.reward_params[0] = {"b_play_pause"};
        story::SubPlotDef plot; plot.name = "P.xml"; plot.owner = 1; plot.active = true; plot.events = {click};
        return game.install_story({}, {{1, "p.xml"}}, {plot});
    };
    for (net::PeerIndex peer = 0; peer < 2; ++peer) pair.start(peer, [&](LiveGameSession::Options& options) { options.services = services; });
    expect(pair.run_to(20), label + "both peers reach tick 20");
    pair.order(0, galactic::PauseGalaxy{});
    expect(pair.run_to(60) && pair.pause(0) == 1 && pair.pause(1) == 1, label + "the human pause is taken");
    // The resume, the story's click and the human re-pause go out in ONE hand-over (#9876: three submit() calls are not one
    // batch; under load the session thread drains and seals between them and the re-pause lands on a later tick, after the
    // story's pause, where it is no longer a re-pause of a resumed game but a second pause level). In one batch they share the
    // agreed tick: the resume opens the debounce window, the story's pause is then applied (the debounce never meets it), and
    // the human re-pause in the same window is refused, on both peers.
    {
        std::vector<galactic::CommandPayload> batch;
        batch.emplace_back(galactic::ResumeGalaxy{});
        batch.emplace_back(galactic::GuiClick{"b_go"});
        batch.emplace_back(galactic::PauseGalaxy{});
        pair.order_together(0, std::move(batch));
    }
    expect(pair.run_to(100) && pair.pause(0) == 1 && pair.pause(1) == 1,
        label + "the story's pause is applied and the human re-pause inside the window is refused: the story toggle neither met nor restarted the debounce");
    pair.order(0, galactic::GuiClick{"b_go"});
    expect(pair.run_to(140) && pair.pause(0) == 0 && pair.pause(1) == 0, label + "the story's resume is applied on both peers");
    pair.order(0, galactic::PauseGalaxy{});
    expect(pair.run_to(180) && pair.pause(0) == 1 && pair.pause(1) == 1, label + "after the window the human pause is taken as before");
    for (auto& live : pair.lives) live->stop();
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), label + "equal digests");
}

// #10359 / WST-84: the story summary closing reaches the plots as a GuiClick through the ordered command stream, so a
// STORY_GENERIC CLOSE_STORY_DIALOG event fires at the same agreed tick on both peers (here it toggles the pause, a visible
// session-wide effect). Only the issuing seat's own plots hear it; a click named like the closing without the reserved prefix does not.
void story_summary_close_is_ordered(const std::array<std::size_t, 2> workers) {
    const std::string label = "summary close, workers " + std::to_string(workers[0]) + "/" + std::to_string(workers[1]) + ": ";
    Pair pair(versus_setup(), workers, LiveGameSession::Pacing::driven, 3000, 0);
    const auto services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
    services->configure = [](eawr::campaign::GameSession& game) {
        namespace story = eawr::sim::galactic::story;
        story::EventDef closed;
        closed.name = "CLOSED"; closed.type = "STORY_GENERIC"; closed.params[0] = {"CLOSE_STORY_DIALOG"}; closed.perpetual = true;
        closed.reward_type = "FORCE_CLICK_GUI"; closed.reward_params[0] = {"b_play_pause"};
        story::SubPlotDef plot; plot.name = "P.xml"; plot.owner = 1; plot.active = true; plot.events = {closed};
        return game.install_story({}, {{1, "p.xml"}}, {plot});
    };
    for (net::PeerIndex peer = 0; peer < 2; ++peer) pair.start(peer, [&](LiveGameSession::Options& options) { options.services = services; });
    expect(pair.run_to(20), label + "both peers reach tick 20");
    pair.order(0, galactic::GuiClick{"CLOSE_STORY_DIALOG"});
    expect(pair.run_to(60) && pair.pause(0) == 0 && pair.pause(1) == 0, label + "a plain click of that name is not the closing");
    pair.order(0, galactic::GuiClick{std::string(eawr::sim::galactic::story::close_story_dialog_click)});
    expect(pair.run_to(100) && pair.pause(0) == 1 && pair.pause(1) == 1, label + "the closing fires the story event on both peers");
    for (auto& live : pair.lives) live->stop();
    expect(pair.lives[0]->tick_hashes() == pair.lives[1]->tick_hashes(), label + "equal digests");
}

// GCMP-20 (#4371): the campaign soak. Each seed plans one match of 2 to 8 players over the production driver, recovery protocol and
// monitor: orders of random players, an AI faction's turns, agreed saves, players whose connection breaks and who return, and on the
// co-op galaxy a space battle against the AI at the end. The whole-game hash of every player still in the match is compared on every
// tick, and at the end every player would write the same checkpoint. A seed fixes the plan; the ticks at which a return settles
// depend on the restore threads, so a failing seed repeats the same plan, not every tick of it.
struct SoakPlan {
    std::uint64_t seed{};
    std::uint32_t count{};
    std::size_t workers{};
    bool coop_galaxy{}; // every human on side 1, with fleet movement, sensors and victory; otherwise the last human opposes the others
    std::uint64_t random; // splitmix64 state
    std::uint64_t roll(const std::uint64_t bound) {
        random += 0x9E3779B97F4A7C15ULL;
        auto z = random;
        z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
        return (z ^ (z >> 31U)) % bound;
    }
};
SoakPlan soak_plan(const std::uint64_t seed) {
    SoakPlan plan; plan.seed = seed; plan.random = seed * 0x2545F4914F6CDD1DULL;
    plan.count = 2 + static_cast<std::uint32_t>(seed % 7); // seven seeds in a row cover every player count
    plan.workers = std::size_t{1} << plan.roll(4);
    plan.coop_galaxy = plan.count > 2 && plan.roll(2) == 0;
    return plan;
}
struct SoakCounts { std::uint64_t ticks{}, orders{}, applied{}, saves{}, returns{}, battles{}; };
// The AI factions' orders, from the tick alone, as every peer's engine source gives them.
RecoveryFixture soak_fixture(const SoakPlan& plan) {
    if (!plan.coop_galaxy) {
        RecoveryFixture fixture;
        fixture.engine = [ai = eawr::sim::SeatId{plan.count + 3}](const galactic::GalacticSetup& setup, const std::uint64_t tick) {
            std::vector<galactic::GameCommand> commands;
            if (tick % 8 == 5) commands.push_back({{tick, ai, 9000 + tick},
                galactic::DebugSetPlanetOwner{setup.planets[tick / 8 % setup.planets.size()].id, 3}});
            return commands;
        };
        return fixture;
    }
    RecoveryFixture fixture{coop_child_setup_with_movement(), {}, {}};
    fixture.engine = [ai = eawr::sim::SeatId{plan.count + 3}](const galactic::GalacticSetup& setup, const std::uint64_t tick) {
        std::vector<galactic::GameCommand> commands;
        if (tick % 40 != 7) return commands;
        // The faction's first fleet is sent along one route after another. A turn it cannot follow is refused on every peer alike.
        const auto fleet = std::find_if(setup.fleets.begin(), setup.fleets.end(), [](const auto& row) { return row.owner == 3; });
        const auto& route = setup.routes[tick / 40 % setup.routes.size()];
        if (fleet != setup.fleets.end()) commands.push_back({{tick, ai, 9000 + tick}, galactic::MoveFleet{fleet->id, {route.from, route.to}, {}}});
        return commands;
    };
    return fixture;
}
class Soak {
public:
    explicit Soak(const SoakPlan& soak)
        : plan(soak), rig(plan.count, plan.workers, 8U * 1024U * 1024U, plan.count == 2 ? two_player_timeout : 30'000, true, {}, false, 10,
              false, !plan.coop_galaxy, {}, soak_fixture(plan)) {
        for (std::uint32_t peer = 0; peer < plan.count; ++peer) live.push_back(peer);
        replaced.resize(plan.count);
        label = "soak seed " + std::to_string(plan.seed) + ", " + std::to_string(plan.count) + " players, workers " + std::to_string(plan.workers)
            + (plan.coop_galaxy ? ", co-op" : ", versus") + ": ";
        s_scenario = label;
    }
    SoakCounts run(const std::uint64_t actions) {
        play(20);
        for (std::uint64_t action = 0; action < actions; ++action) {
            switch (plan.roll(4)) {
            case 0: save(); break;
            case 1: drop_and_return(); break;
            default: play(10 + plan.roll(60)); break;
            }
            if (galactic_test::failures) return counts;
        }
        if (!counts.returns) drop_and_return(); // every seed breaks a connection at least once
        if (plan.coop_galaxy) battle();
        play(20);
        expect_equal_checkpoints(rig, live, label + "at the end: ");
        save();
        expect_equal_checkpoints(rig, live, label + "after the last save: ");
        expect(counts.applied > 0, label + "players' orders reached the match");
        return counts;
    }

private:
    void advance() {
        const auto target = rig.games[live.front()]->completed_tick() + 1;
        for (unsigned round = 0; round < 10'000; ++round) {
            bool ready = true;
            for (const auto peer : live) {
                rig.step(peer, rig.games[peer]->completed_tick() < target);
                ready = ready && rig.games[peer]->completed_tick() >= target;
            }
            if (!ready) continue;
            const auto& first = *rig.games[live.front()];
            for (const auto peer : live) {
                if (rig.games[peer]->completed_tick() == target && rig.games[peer]->state_sha256() == first.state_sha256()) continue;
                throw std::runtime_error("player " + std::to_string(peer + 1) + " differs from player " + std::to_string(live.front() + 1)
                    + " on tick " + std::to_string(target));
            }
            ++counts.ticks;
            return;
        }
        throw std::runtime_error("the match did not reach tick " + std::to_string(target));
    }
    void give(const std::uint32_t peer, galactic::CommandPayload payload) {
        const std::array<LiveGameOrder, 1> order{{{{peer + 1}, std::move(payload), {}}}};
        rig.step(peer, false, order);
        ++counts.orders;
    }
    void play(const std::uint64_t ticks) {
        const auto& setup = rig.setup;
        const auto began = rig.games[live.front()]->completed_tick();
        std::optional<std::pair<std::uint32_t, std::uint64_t>> paused;
        for (std::uint64_t at = 0; at < ticks; ++at) {
            const auto peer = live[plan.roll(live.size())];
            const auto player = peer + 1 == plan.count && !plan.coop_galaxy ? 2U : 1U;
            if (paused && paused->second == at) { give(paused->first, galactic::ResumeGalaxy{}); paused.reset(); }
            const auto pick = plan.roll(12);
            if (pick == 0 && !paused && at + 8 < ticks) { give(peer, galactic::PauseGalaxy{}); paused.emplace(peer, at + 3 + plan.roll(4)); }
            else if (pick < 4 && plan.coop_galaxy) {
                // Not the side's first fleet: the battle at the end needs it at the conflict planet.
                const auto fleet = std::find_if(setup.fleets.rbegin(), setup.fleets.rend(), [](const auto& row) { return row.owner == 1; });
                const auto& route = setup.routes[plan.roll(setup.routes.size())];
                give(peer, galactic::MoveFleet{fleet->id, {route.from, route.to}, {}});
            } else if (pick < 4) give(peer, galactic::DebugSetPlanetOwner{setup.planets[plan.roll(setup.planets.size())].id, player});
            advance();
        }
        if (paused) { give(paused->first, galactic::ResumeGalaxy{}); advance(); }
        // Counted here: an agreed save starts a new history, without the commands before it.
        const auto commands = rig.games[live.front()]->record().commands;
        counts.applied += static_cast<std::uint64_t>(std::count_if(commands.begin(), commands.end(), [&](const auto& row) {
            return row.key.tick >= began && row.key.seat.value <= plan.count;
        }));
    }
    void save() {
        const auto writer = live[plan.roll(live.size())];
        expect_one_history_and_a_save(rig, live, writer, label + "tick " + std::to_string(rig.games[writer]->completed_tick()) + ": ");
        align();
        ++counts.saves;
    }
    // A save or a return leaves the peers up to a few ticks apart: all meet at the latest one.
    void align() {
        std::uint64_t target = 0;
        for (const auto peer : live) target = std::max(target, rig.games[peer]->completed_tick());
        rig.run(target + 1);
        // The match repairs a player that diverged while another one was away, and then all agree again: only a return may replace a game.
        for (const auto peer : live)
            expect(rig.publications[peer] == replaced[peer], label + "player " + std::to_string(peer + 1) + " never diverged and was never repaired");
    }
    void drop_and_return() {
        const auto away = 10 + plan.roll(80);
        const auto until = rig.games[0]->completed_tick() + away;
        std::uint32_t returner = plan.count - 1, source = 0;
        auto outcome = net::GalacticRecoveryRefusal::none;
        if (plan.count == 2) {
            // Two players: the host always keeps the campaign, the guest is the one who returns.
            drop_guest_of_two(rig, TwoPlayerCut::both, until, label);
            cut_two_players(rig, TwoPlayerCut::both, true);
            outcome = rejoin_guest_of_two(rig, label);
        } else {
            returner = static_cast<std::uint32_t>(plan.roll(plan.count));
            source = (returner + 1 + static_cast<std::uint32_t>(plan.roll(plan.count - 1))) % plan.count;
            set_peer_links(rig, returner, false);
            const auto settled = [&] {
                if (rig.matches[returner]->view().phase != viewer::GalacticLanPhase::ended) return false;
                return std::all_of(live.begin(), live.end(), [&](const auto peer) { return peer == returner || rig.games[peer]->completed_tick() >= until; });
            };
            for (unsigned round = 0; round < 40'000 && !settled(); ++round) {
                for (const auto peer : live) rig.step(peer, peer == returner || rig.games[peer]->completed_tick() < until);
                rig.now += s_deadline_skip_ms;
            }
            if (!settled()) throw std::runtime_error("the departure of player " + std::to_string(returner + 1) + " was never agreed");
            for (unsigned drain = 0; drain < 4; ++drain) for (const auto peer : live) rig.step(peer, false);
            expect(!rig.games[source]->galaxy().seats()[returner].active, label + "the lost player's seat is free");
            set_peer_links(rig, returner, true);
            outcome = rig.recover(source, until + 600, returner);
        }
        const auto who = "player " + std::to_string(returner + 1) + " from player " + std::to_string(source + 1);
        if (outcome != net::GalacticRecoveryRefusal::none) {
            std::string tail;
            for (std::size_t at = rig.logs.size() > 10 ? rig.logs.size() - 10 : 0; at < rig.logs.size(); ++at) tail += " | " + rig.logs[at];
            throw std::runtime_error("the return of " + who + " is refused: " + std::string(net::galactic_recovery_reason(outcome)) + tail);
        }
        ++counts.returns;
        replaced[returner] = rig.publications[returner];
        align();
        for (const auto peer : live) {
            expect(!recovery_quarantined_view(rig.matches[peer]->view()), label + "player " + std::to_string(peer + 1) + " is still in the match after the return of " + who);
            expect(rig.games[peer]->galaxy().seats()[returner].active, label + who + " holds the seat again");
        }
        expect_equal_checkpoints(rig, live, label + "after the return of " + who + ": ");
        play(10);
    }
    void battle() {
        const auto services = child_services(rig.setup, false, false, 450, true, true, false, false, false, true);
        for (const auto& game : rig.games) require(services->configure(*game));
        bool opened = false, over = false;
        for (unsigned tick = 0; tick < 2000 && !over; ++tick) {
            advance();
            const auto* conflict = rig.games[0]->conflict();
            const bool running = conflict && rig.games[0]->battle();
            if (running && !opened) {
                const auto id = conflict->id;
                for (const auto peer : live) give(peer, galactic::BattleViewReady{id});
            }
            over = opened && !running;
            opened = opened || running;
        }
        expect(opened && over, label + (opened ? "the battle ends" : "the battle opens"));
        ++counts.battles;
    }

    SoakPlan plan;
    RecoveryPeers rig;
    std::vector<std::uint32_t> live;
    std::vector<std::uint32_t> replaced; // per player, how often its game was replaced by a return
    std::string label;
    SoakCounts counts;
};
std::optional<std::uint64_t> soak_number(const std::string_view text) {
    std::uint64_t value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || value == 0 || value > 1'000'000) return std::nullopt;
    return value;
}
// --soak [--seeds FIRST-LAST] [--actions N]. Exit 0: every seed passed; 1: a seed failed; 2: a bad command line.
int campaign_soak(const std::vector<std::string_view>& arguments) {
    std::uint64_t first = 1, last = 7, actions = 6;
    for (std::size_t at = 0; at < arguments.size(); at += 2) {
        const auto value = at + 1 < arguments.size() ? arguments[at + 1] : std::string_view{};
        std::optional<std::uint64_t> from, to;
        if (arguments[at] == "--seeds") {
            const auto dash = value.find('-');
            from = soak_number(value.substr(0, dash));
            to = dash == std::string_view::npos ? from : soak_number(value.substr(dash + 1));
            if (from && to && *from <= *to) { first = *from; last = *to; continue; }
        } else if (arguments[at] == "--actions") {
            from = soak_number(value);
            if (from) { actions = *from; continue; }
        }
        std::cerr << "usage: --soak [--seeds FIRST[-LAST]] [--actions N] (numbers from 1 to 1000000)\n";
        return 2;
    }
    std::vector<std::uint64_t> failed;
    for (auto seed = first; seed <= last; ++seed) {
        // One failing seed does not end the run.
        const auto before = std::exchange(galactic_test::failures, 0);
        const auto plan = soak_plan(seed);
        SoakCounts counts;
        try { counts = Soak(plan).run(actions); }
        catch (const std::exception& error) { expect(false, s_scenario + error.what()); }
        const bool passed = galactic_test::failures == 0;
        galactic_test::failures += before;
        std::cout << (passed ? "PASS" : "FAIL") << " seed " << seed << ": " << plan.count << " players, " << plan.workers << " workers, "
            << (plan.coop_galaxy ? "co-op" : "versus");
        if (passed) std::cout << ", " << counts.ticks << " compared ticks, " << counts.orders << " orders (" << counts.applied << " applied), " << counts.saves << " saves, "
            << counts.returns << " returns, " << counts.battles << " battles";
        else { failed.push_back(seed); std::cout << "; again with --soak --seeds " << seed << " --actions " << actions; }
        std::cout << std::endl;
    }
    std::cout << (last - first + 1 - failed.size()) << " of " << (last - first + 1) << " soak seeds passed\n";
    return failed.empty() ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc >= 2 && std::string_view(argv[1]) == "--soak")
            return campaign_soak(std::vector<std::string_view>(argv + 2, argv + argc));
        if (argc == 2 && std::string_view(argv[1]) == "--save-barrier") {
            saves_are_agreed();
            guest_saves_with_the_host_present();
            guest_saves_after_the_host_drops();
            three_peer_survivor_saves_after_host_drop();
            failed_match_refuses_a_save_request_by_name();
            desync_with_recovery_refuses_orders_once();
            held_orders_end_with_the_session();
            for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
                recovery_steps_refuse_a_save_request_by_name(workers);
                cascading_survivors_save_after_host_drop(workers);
                isolated_survivor_ends_cleanly_with_a_local_save_open(workers);
                simultaneous_double_drop_without_mesh_ends_cleanly(workers);
                ended_match_settles_saves_and_saves_locally(workers);
                lost_connection_saves_locally_through_a_live_session(workers, false);
                if (workers == 1 || workers == 8) lost_connection_saves_locally_through_a_live_session(workers, true);
            }
            other_failure_gets_no_local_save();
            host_leave_is_a_quit_for_the_others();
            client_leave_is_not_gated_by_a_lost_host_wait();
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--hot-join") {
            hot_join_scenarios();
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--slow-restore") {
            run_scenarios("slow restore on the returner", recovery_slow_restore_contracts);
            run_scenarios("stuck catch-up on the returner", recovery_stuck_catch_up_contracts);
            run_scenarios("slow round after the fence", recovery_slow_round_after_the_fence_contracts);
            run_scenarios("two players: dropped during the rebuild", two_player_dropped_during_the_rebuild);
            return galactic_test::checker.finish();
        }
        // #11427: apart from the slow restores, which take most of their time limit.
        if (argc == 2 && std::string_view(argv[1]) == "--two-recoveries") {
            run_scenarios("two players ask one source", recovery_of_two_players_at_once_contracts);
            return galactic_test::checker.finish();
        }
        if (argc == 3 && std::string_view(argv[1]) == "--removed-player") {
            const bool room = std::string_view(argv[2]) == "online";
            run_scenarios(room ? "a removed player's forged fences, online" : "a removed player's forged fences, LAN",
                [&] { removed_player_speaks_only_for_itself(room); });
            run_scenarios(room ? "source dropped after the vote, online" : "source dropped after the vote, LAN",
                [&] { voter_stays_when_the_source_drops(room); });
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--save-during-return") {
            run_scenarios("agreed saves during a return", recovery_save_during_return_contracts);
            run_scenarios("saves on the last ticks before the fence", recovery_save_at_the_fence_contracts);
            run_scenarios("a save during the return of a player with a foreign base", recovery_save_over_a_foreign_anchor_contracts);
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--deferred") {
            deferred_gc_recovery_contracts(); return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--arbitration") {
            multiplayer_arbitration();
            multiplayer_fight_trumps();
            multiplayer_vote_departure();
            multiplayer_host_drops_in_battle();
            multiplayer_coop_side_fights_the_ai();
            for (const auto mode : {Departed::stays_away, Departed::rejoins, Departed::third_human_takes_its_side})
                multiplayer_departed_faction_fought(mode);
            solo_keeps_every_auto_resolve_notice();
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--forfeit") {
            multiplayer_prompt_forfeit(); return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--coop") {
            borrowed_controller_orders_survive();
            controller_wire_and_peer_gates();
            controller_console_commands(true);
            controller_console_commands(false);
            dormant_freestore_admission();
            multiplayer_coop_battle();
              multiplayer_hero_transport_tray();
            const std::array<std::array<std::size_t, 3>, 2> bystander_workers{{{1, 4, 2}, {8, 1, 4}}};
            // D11 / #9635: a human outside the battle joins a side, spectates, or stays out (the default), in the window before the battle starts.
            for (const auto& workers : bystander_workers) {
                for (const auto mode : {BystanderJoin::player_team, BystanderJoin::ai_side, BystanderJoin::stay_out, BystanderJoin::spectate})
                    (void)multiplayer_battle_join_three_peers(workers, mode);
            }
            for (const std::size_t count : {1U, 2U, 4U, 8U}) {
                const std::array<std::size_t, 3> workers{count, count, count};
                (void)multiplayer_battle_join_three_peers(workers, BystanderJoin::spectate, true);
            }
            for (const auto& workers : bystander_workers) multiplayer_late_spectator(workers);
            multiplayer_ai_only_child_ready();
            for (const auto& pair : {std::array<std::size_t, 2>{1, 4}, std::array<std::size_t, 2>{8, 2}}) multiplayer_two_seats_watch(pair);
            multiplayer_auto_resolve_opens_no_join();
            // #8820: more humans than human factions: two human sides and a co-op mate (workers differ per peer in this one run).
            for (const auto& workers : bystander_workers) multiplayer_versus_with_coop_pair(workers);
            battle_seat_view_contracts();
            // #8182: a bystander seat never commands while the battle has not started: one human or a co-op pair.
            multiplayer_battle_join_orders_refused(true, {1, 4, 2});
            multiplayer_battle_join_orders_refused(false, {4, 2});
            multiplayer_ai_vote_human_leaves();
            // #8071: three, four and eight human sides (worker counts mixed per peer).
            const std::array<std::vector<std::size_t>, 3> side_workers{{{1, 4, 8}, {1, 2, 4, 8}, {1, 2, 4, 8, 1, 2, 4, 8}}};
            for (const auto& workers : side_workers) multiplayer_n_sides_galaxy(workers);
            // #8802: a vote and fleet orders given while the prebattle autosave barrier is open (six peers, every worker count).
            for (const std::vector<std::size_t>& workers : {std::vector<std::size_t>{1, 2, 4, 8, 1, 2}, {8, 4, 2, 1, 8, 4}})
                multiplayer_orders_during_save_barrier(workers);
            // #8828 D: the second prompt inside the window skips the autosave on every peer (three and four sides, mixed workers).
            for (const std::vector<std::size_t>& workers : {std::vector<std::size_t>{1, 2, 4}, {8, 4, 2, 1}})
                multiplayer_prebattle_autosave_window(workers);
            // A first save that never committed (refused or failed) does not restart the window: the next prompt saves.
            multiplayer_prebattle_autosave_window({1, 2, 4}, false);
            for (const auto& workers : bystander_workers) multiplayer_join_click_during_save_barrier(workers);
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--adaptive") {
            adaptive_coop_proposals_are_rare();
            adaptive_coop_save_retries_over_a_proposal();
            adaptive_coop_recovery_across_a_delay_change();
            adaptive_return_after_removal_publishes();
            for (const auto& workers : {std::array<std::size_t, 2>{1, 4}, {8, 2}}) {
                adaptive_leave_before_the_vote(workers, false);
                adaptive_leave_before_the_vote(workers, true);
            }
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--netdiag") {
            netdiag_reports_waits();
            return galactic_test::checker.finish();
        }
        // #11178: its own test, so the whole driver test stays inside its time limit.
        if (argc == 2 && std::string_view(argv[1]) == "--recovery-pacer") {
            run_scenarios("recovery transfer is paced", recovery_transfer_is_paced_contracts);
            run_scenarios("abort releases the paced link", recovery_abort_releases_the_paced_link_contracts);
            return galactic_test::checker.finish();
        }
        // #10113: apart for the same reason.
        if (argc == 2 && std::string_view(argv[1]) == "--recovery-base") {
            run_scenarios("return after a partly delivered base", recovery_after_a_partial_base_contracts);
            run_scenarios("return over a hidden divergence", recovery_over_a_hidden_divergence_contracts);
            run_scenarios("a delayed release", recovery_release_interleaving_contracts);
            run_scenarios("return over an expired history", recovery_over_an_expired_history_contracts);
            run_scenarios("a stall near a hash comparison", recovery_of_a_stall_near_a_comparison_contracts);
            run_scenarios("AI orders and a battle after a return", recovery_then_ai_orders_and_a_battle_contracts);
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--two-player") {
            run_scenarios("two players: drop and return", two_player_drop_and_return);
            run_scenarios("two players: long absence", two_player_long_absence);
            run_scenarios("two players: drop inside a save", two_player_drop_inside_a_save);
            run_scenarios("two players: return in a battle", two_player_return_in_a_battle);
            run_scenarios("two players: continue alone", two_player_continue_alone);
            run_scenarios("two players: failed return", two_player_failed_return_costs_the_host_nothing);
            run_scenarios("two players: quit", two_player_quit_stays_a_quit);
            run_scenarios("two players: adaptive delay", two_player_adaptive_delay);
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--two-player-short-cut") {
            run_scenarios("two players: short cut only the guest sees", two_player_short_cut_contracts);
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--two-player-hold") {
            run_scenarios("two players online: the host waits 60 s", two_player_hold_contracts);
            return galactic_test::checker.finish();
        }
        if (argc == 3 && std::string_view(argv[1]) == "--down-to-two") {
            const bool online = std::string_view(argv[2]) == "online";
            run_scenarios(online ? "three or more players down to two, online" : "three or more players down to two, LAN", [&] { down_to_two_contracts(online); });
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--excess-input") {
            run_scenarios("too much input between commit and release", excess_input_contracts);
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--two-player-busy-cut") {
            run_scenarios("two players: short cut during a save or under a send", two_player_busy_cut_contracts);
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--corruption") {
            for (const auto& workers : {std::array<std::size_t, 2>{1, 8}, {2, 4}, {4, 1}, {8, 2}}) corruption_is_direct_and_agreed(workers);
            return galactic_test::checker.finish();
        }
        if (argc == 2 && std::string_view(argv[1]) == "--raid") {
            raid_commands_and_digests();
            return galactic_test::checker.finish();
        }
        // The rest. #11408: what a mode above runs is not repeated here.
        console_tech_past_maximum();
        default_hash_window_contracts();
        live_recovery_protocol_contracts();
        const std::array<std::array<std::size_t, 2>, 4> combinations{{{1, 8}, {2, 4}, {4, 1}, {8, 2}}};
        for (const auto& workers : combinations) {
            agreed_commands_and_digests(workers);
            paused_orders_commands_and_digests(workers);
            private_views_and_digests(workers);
            invasion_accept_is_agreed(workers);
            forged_pause_spam_stays_debounced(workers);
            story_toggle_leaves_the_pause_debounce_alone(workers);
            story_summary_close_is_ordered(workers);
        }
        reveal_stays_on_one_screen();
        real_time_follows_the_agreed_clock();
        refusals_never_stamp_locally();
        views_connect_wait_and_run();
        departure_continues_alone();
        closed_link_applies_fallback();
        for (const auto& workers : combinations) {
            child_battle_uses_the_agreed_frontier(workers);
            child_and_strategic_clock_share_one_limit(workers);
            auto_resolve_uses_the_agreed_step(workers);
        }
        child_requires_saved_multiplayer_setup();
        conflicting_options_are_refused();
        presentation_barrier_is_refused();
        for (const bool choose_at_once : {false, true}) multiplayer_prebattle_autosave(choose_at_once);
        prebattle_autosave_copy_failure_stays_local();
        prebattle_autosave_is_not_repeated_after_the_writer_leaves();
        refused_lockstep_save_does_not_block_later_saves();
        sim_refused_prebattle_autosave_is_rejected_and_frees_later_saves();
        prebattle_autosave_retry_is_dropped_when_its_prompt_is_gone();
        recovered_owner_publication_settles_queued_saves();
        recovered_owner_publication_settles_a_save_of_its_own_step();
        recovered_owner_publishes_at_boundary();
        driver_cannot_outlive_its_session();
        completed_match_idles_until_session_end();
        completed_match_waits_for_final_output();
        final_output_drain_has_a_deadline();
        acceptance_recorder_observes_without_changing_ticks();
        acceptance_script_changes_each_humans_speed();
        desync_remains_a_failure();
        for (const bool shared : {false, true}) for (const auto& workers : {std::array<std::size_t, 2>{1, 4}, {8, 2}})
            session_failure_reaches_every_peer(workers, shared);
        engine_commands_run_on_each_peer();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return galactic_test::checker.finish();
}
