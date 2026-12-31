// #80 part A: the viewer's live tactical session (eawr::platform::LiveSession). A session that
// steps on its own thread while a presentation reader takes its snapshots gives the same
// per-tick state hashes as the headless run of the same command stream (the committed
// tactical-motion goldens), for every worker count; a real-time run with orders stamped as they
// arrive records the replay that reproduces it headless.

#include "../support/check.hpp"
#include "../../src/platform/live_script_hide_requests.hpp"
#include "../../src/platform/script_presentation.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/script/authoritative/letter_box.hpp"
#include "eawr/script/authoritative/story_presentation.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/platform/live_scripts.hpp"
#include "eawr/platform/tactical_feed.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/presentation/audio/unit_loss.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/replay.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/tactical/victory.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace tactical = eawr::sim::tactical;
namespace math = eawr::sim::math;
using eawr::platform::LiveOrder;
using eawr::platform::LiveSession;
using math::Fixed;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAIL: ");
}

constexpr std::int64_t one = std::int64_t{1} << 24;
[[nodiscard]] Fixed units(const std::int64_t value) { return Fixed::from_raw(value * one); }
[[nodiscard]] Fixed decimal(const std::string_view text) { return Fixed::from_decimal(text).value(); }
[[nodiscard]] math::Vec3 at(const std::int64_t x, const std::int64_t y, const std::int64_t z) {
    return {units(x), units(y), units(z)};
}

// The viewer and this sink use the same type lookup, listener decision and play
// arguments. Only the audio backend is replaced; no source text is copied here.
struct UnitLossPlaySpy {
    struct Cue { std::string name; } authored{"Authored_Station_Lost"};
    struct TypeSounds { const Cue* unit_lost{}; };
    const std::map<tactical::TypeId, TypeSounds> types{{40, {&authored}}};
    std::vector<const Cue*> requests;
    std::uint64_t reached{};

    void advance(const LiveSession& session, const std::uint64_t through, const tactical::PlayerId local) {
        for (const auto& record : session.events_after(reached, through).ticks) {
            eawr::presentation::audio::present_unit_losses(record.unit_losses, local, types,
                [this](const Cue* cue, std::nullopt_t, const bool hidden, const char* reason) {
                    expect(!hidden && std::string_view(reason) == "unit_lost",
                        "BA-65: shared viewer decision requests ordinary unattached loss playback");
                    requests.push_back(cue);
                });
        }
        reached = through;
    }
};

// The motion table of the tactical-motion fixture (tests/replay/motion_tests.cpp foc_table).
[[nodiscard]] tactical::MotionTable motion_table() {
    return {{units(15), units(300)},
            {{1011, decimal("3.72"), decimal("0.06"), decimal("0.06"), decimal("1.5"), units(2), decimal("0.24"), units(15)},
             {1012, decimal("2.64"), decimal("0.048"), decimal("0.048"), decimal("0.6"), units(3), decimal("0.24"), units(20)}},
        std::nullopt, {}, {}};
}

[[nodiscard]] std::vector<std::uint8_t> read_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// "tick,sha256" rows without the header, as sha256 values.
[[nodiscard]] std::vector<std::string> read_hashes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<std::string> hashes;
    std::string line;
    bool header = true;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (header) {
            header = false;
            continue;
        }
        hashes.push_back(line.substr(line.find(',') + 1));
    }
    return hashes;
}

[[nodiscard]] std::vector<std::string> headless_hashes(const tactical::TacticalReplay& replay) {
    std::vector<std::string> hashes;
    auto session = tactical::TacticalSession::from_replay(replay, {}, {}, motion_table());
    if (!session) return hashes;
    const eawr::sim::InlineExecutor executor;
    while (session.value().completed_tick() < replay.final_tick_count) {
        auto tick = session.value().step(executor);
        if (!tick) break;
        hashes.push_back(tick.value().state_sha256);
    }
    return hashes;
}

// The presentation side: reads frames and kept snapshots while the simulation thread steps,
// as the viewer does, and checks that what it reads only moves forward.
class Reader {
public:
    explicit Reader(const LiveSession& live) : thread_([this, &live] { read(live); }) {}
    ~Reader() {
        done_ = true;
        thread_.join();
    }
    [[nodiscard]] std::uint64_t frames() const { return frames_; }
    [[nodiscard]] bool ordered() const { return ordered_; }
    [[nodiscard]] bool wait_for(const std::uint64_t tick) const {
        std::unique_lock lock(observed_mutex_);
        return observed_.wait_for(lock, std::chrono::seconds(60), [&] {
            return observed_frame_ && observed_tick_ >= tick;
        });
    }

private:
    void read(const LiveSession& live) {
        std::uint64_t last = 0;
        while (!done_) {
            const auto frame = live.frame();
            if (!frame.latest || !frame.previous || frame.previous->completed_tick() > frame.latest->completed_tick()
                || frame.latest->completed_tick() < last) {
                ordered_ = false;
            }
            if (frame.latest) {
                last = frame.latest->completed_tick();
                static_cast<void>(frame.latest->visible_entities(1));
            }
            ++frames_;
            {
                const std::lock_guard lock(observed_mutex_);
                observed_tick_ = last;
                observed_frame_ = true;
            }
            observed_.notify_all();
            std::this_thread::yield();
        }
    }

    std::atomic<bool> done_{false};
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<bool> ordered_{true};
    mutable std::mutex observed_mutex_;
    mutable std::condition_variable observed_;
    std::uint64_t observed_tick_{0};
    bool observed_frame_{false};
    std::thread thread_;
};

[[nodiscard]] LiveOrder order_of(const tactical::PlayerCommand& command, const bool stamped) {
    LiveOrder order{command.key.player_id, command.units, command.payload, std::nullopt};
    if (stamped) order.tick = command.key.tick;
    return order;
}

// Driven pacing: the fixture's commands at their ticks give the golden hashes, for every
// worker count, with a presentation reader attached.
void test_driven_matches_headless(const std::filesystem::path& fixtures) {
    const auto parsed = tactical::parse_replay(read_bytes(fixtures / "tactical-motion.eawr-replay"), "tactical-motion");
    expect(static_cast<bool>(parsed), "the tactical-motion fixture parses");
    if (!parsed) return;
    const auto& replay = parsed.value();
    const auto golden = read_hashes(fixtures / "tactical-motion.hashes.csv");
    expect(golden.size() == replay.final_tick_count, "one golden hash per fixture tick");
    expect(headless_hashes(replay) == golden, "the headless run gives the golden hashes");

    for (const std::size_t workers : eawr::platform::determinism_worker_counts()) {
        const std::string label = std::to_string(workers) + " workers: ";
        auto live = LiveSession::start(replay.setup, {}, {}, motion_table(), {},
            {.workers = workers, .pacing = LiveSession::Pacing::driven, .history = 8});
        expect(static_cast<bool>(live), label + "the live session starts");
        if (!live) continue;
        auto& session = *live.value();
        expect(session.completed_tick() == 0 && session.frame().latest != nullptr, label + "tick zero is published");
        LiveSession::SnapshotHistory early_history;
        {
            const Reader reader(session);
            // A scheduled simulation thread does not imply the presentation thread ran.
            expect(reader.wait_for(0), label + "the reader observes tick zero before stepping");
            for (const auto& command : replay.commands) session.submit(order_of(command, true));
            // Step in slices, as frames would ask for ticks.
            for (std::uint64_t tick = 7; tick < replay.final_tick_count; tick += 7) {
                session.advance_to(tick);
                expect(session.wait_for(tick, std::chrono::seconds(60)), label + "a driven slice completes");
                expect(reader.wait_for(tick), label + "the reader observes the driven slice");
                if (tick == 7) early_history = session.history_copy();
            }
            session.advance_to(replay.final_tick_count);
            expect(session.wait_for(replay.final_tick_count, std::chrono::seconds(60)), label + "the run completes");
            expect(reader.wait_for(replay.final_tick_count), label + "the reader observes the final frame");
            expect(reader.frames() > 0 && reader.ordered(), label + "the reader sees ordered frames");
        }
        expect(session.completed_tick() == replay.final_tick_count, label + "driven pacing stops at the target");
        const auto kept = session.snapshot_at(replay.final_tick_count - 1);
        expect(kept && kept->completed_tick() == replay.final_tick_count - 1, label + "recent snapshots are kept");
        expect(session.snapshot_at(1) == nullptr, label + "old snapshots leave the history");
        {
            // L1.2: the lane reads the history as of the kick. A copy answers like the live session for every tick, kept or not.
            const auto copy = session.history_copy();
            expect(!copy.empty() && copy.size() <= 8, label + "the history copy holds the kept snapshots");
            bool same = true;
            for (std::uint64_t tick = 0; tick <= replay.final_tick_count + 1; ++tick) {
                same = same && LiveSession::snapshot_in(copy, tick) == session.snapshot_at(tick);
            }
            expect(same, label + "snapshot_in over a copy equals snapshot_at for every tick");
            // A copy is a point in time: tick 7 left the live history long ago, the early copy still holds it.
            expect(session.snapshot_at(7) == nullptr && early_history.size() > 1, label + "tick 7 is gone from the live history");
            const auto stale = LiveSession::snapshot_in(early_history, 7);
            expect(stale && stale->completed_tick() == 7, label + "an earlier copy keeps the snapshot the live history evicted");
        }
        session.stop();
        expect(!session.failure(), label + "no step failed");
        expect(session.rejected_orders().empty(), label + "every fixture order is accepted");
        expect(session.tick_hashes() == golden, label + "live hashes equal the headless goldens");
        const auto recorded = tactical::write_replay(session.record());
        const auto encoded = tactical::write_replay(replay);
        expect(recorded && encoded && recorded.value() == encoded.value(), label + "the live run records the fixture");
    }
}

void test_phase_timings_preserve_hashes(const std::filesystem::path& fixtures) {
    const auto parsed = tactical::parse_replay(read_bytes(fixtures / "tactical-motion.eawr-replay"), "phase-timings");
    expect(static_cast<bool>(parsed), "phase timing fixture parses");
    if (!parsed) return;
    const auto golden = read_hashes(fixtures / "tactical-motion.hashes.csv");
    constexpr std::uint64_t ticks = 12;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        for (const unsigned mode : {0U, 1U, 2U, 3U}) {
            const bool measure = mode == 1 || mode == 2;
            const bool profile = mode == 2;
            LiveSession::Options options;
            options.workers = workers;
            options.pacing = LiveSession::Pacing::driven;
            options.measure_phases = measure;
            options.detailed_profile = profile;
            options.cadence_profile = mode == 3;
            auto live = LiveSession::start(parsed.value().setup, {}, {}, motion_table(), {}, options);
            expect(static_cast<bool>(live), "phase timing session starts");
            if (!live) continue;
            for (const auto& command : parsed.value().commands) live.value()->submit(order_of(command, true));
            live.value()->advance_to(ticks);
            expect(live.value()->wait_for(ticks, std::chrono::seconds(10)), "timed ticks finish");
            live.value()->stop();
            expect(golden.size() >= ticks && live.value()->tick_hashes()
                == std::vector<std::string>(golden.begin(), golden.begin() + static_cast<std::ptrdiff_t>(ticks)),
                "phase timing never changes tick hashes on 1/2/4/8 workers");
            const auto costs = live.value()->tick_costs_after(0);
            expect(costs.size() == ticks, "phase timing retains one cost per tick");
            double previous_completed_ms = 0.0;
            for (const auto& cost : costs) {
                double partitions = 0.0, total = 0.0, serial = 0.0, fog = 0.0, named_serial = 0.0;
                double callback_maxima = 0.0;
                bool detailed = false;
                bool serial_detailed = false;
                bool partition_detailed = false;
                bool callback_timeline = false;
                bool typed_jobs = false;
                unsigned cadence_samples = 0;
                for (const auto& phase : cost.phases) {
                    if (phase.name.starts_with("cadence.")) ++cadence_samples;
                    if (phase.name == "cadence.completed-steady-ms") {
                        expect(phase.ms > previous_completed_ms, "cadence completions use a monotonic simulation clock");
                        previous_completed_ms = phase.ms;
                    }
                    if (phase.name == "cadence.total-ms")
                        expect(phase.ms == cost.total_ms, "cadence cost samples retain each tick's total");
                    if (phase.name == "cadence.clock-reset")
                        expect(phase.ms == 0.0, "driven ticks cannot reset the real-time clock");
                    expect(phase.ms >= 0.0, "diagnostic elapsed times are nonnegative");
                    if (phase.name.starts_with("profile.callback.")) callback_timeline = true;
                    if (phase.name.starts_with("profile.job.movement.movement.")) typed_jobs = true;
                    if (phase.name.starts_with("worker.")) { detailed = true; partitions += phase.ms; }
                    if (phase.name.starts_with("serial.")) { serial_detailed = true; named_serial += phase.ms; }
                    if (phase.name.starts_with("partition-max.")) { partition_detailed = true; callback_maxima += phase.ms; }
                    if (phase.name == "worker-total") total = phase.ms;
                    if (phase.name == "serial-remainder") serial = phase.ms;
                    if (phase.name == "fog") fog = phase.ms;
                }
                expect(callback_timeline == profile, "callback timeline requires explicit detailed profiling");
                expect(typed_jobs == profile, "typed movement jobs require explicit detailed profiling");
                expect(cadence_samples == (mode == 3 ? 3U : 0U), "cheap cadence samples require explicit opt-in");
                expect(detailed == measure, "named barrier costs are opt-in");
                expect(serial_detailed == measure, "serial stage costs are opt-in");
                expect(partition_detailed == measure, "partition callback costs are opt-in");
                if (measure) {
                    expect(callback_maxima <= partitions + 0.000001,
                        "callback maxima fit inside their worker barriers");
                    expect(partitions == total, "barrier sum counts each measured phase once");
                    expect(named_serial <= serial + 0.000001,
                        "exclusive serial stages do not double count barriers");
                    expect(std::abs(cost.total_ms - (total + serial + fog)) < 0.000001,
                        "barriers and serial remainder account for the complete tick");
                }
            }
        }
    }
}

// A two-player setup of `count` stations of type 40 (2400 hull, no shield): station 1 is player
// 1's, the others player 2's, 1000 units apart.
[[nodiscard]] tactical::TacticalSetup station_setup(const std::uint32_t count) {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    for (std::uint32_t id = 1; id <= count; ++id) {
        tactical::UnitState station;
        station.entity_id = id;
        station.type_id = 40;
        station.owner = id == 1 ? 1U : 2U;
        station.position = at(static_cast<std::int64_t>(id) * 1000, 0, 0);
        setup.units.push_back(station);
    }
    return setup;
}

[[nodiscard]] tactical::DurabilityTable station_durability() {
    tactical::DurabilityTable durability;
    durability.rules = {decimal("0.2"), decimal("0.4"), decimal("0.33")};
    durability.profiles = {{40, units(2400), std::nullopt, false, {}}};
    return durability;
}

[[nodiscard]] bool same_ticks(const std::vector<eawr::platform::LiveTickEvents>& a,
                              const std::vector<eawr::platform::LiveTickEvents>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t index = 0; index < a.size(); ++index) {
        if (a[index].tick != b[index].tick || a[index].events != b[index].events
            || a[index].combat_events != b[index].combat_events) {
            return false;
        }
    }
    return true;
}

// #370 review 3 and re-review 1: the event log outlives the snapshot history and keeps only what
// the battle view presents. Six stations are destroyed by scripted damage at scattered ticks: a
// reader that comes back after the history has moved on gets every destruction, in order, as the
// headless run publishes it, and none of the orders that caused them; one that comes back after
// the log's tick bound is told which ticks it lost.
void test_event_log_outlives_the_history() {
    constexpr std::array<std::uint64_t, 6> kills{3, 5, 9, 14, 20, 30};
    const tactical::TacticalSetup setup = station_setup(static_cast<std::uint32_t>(kills.size()) + 1U);
    const tactical::DurabilityTable durability = station_durability();
    const std::uint64_t last = 40;
    std::vector<eawr::platform::LiveTickEvents> expected;
    for (const std::size_t kept : {std::size_t{18000}, std::size_t{4}}) {
        const std::string label = "event history " + std::to_string(kept) + ": ";
        auto live = LiveSession::start(setup, {}, durability, {}, {},
            {.workers = 2, .pacing = LiveSession::Pacing::driven, .history = 2, .event_history = kept});
        expect(static_cast<bool>(live), label + "the live session starts");
        if (!live) continue;
        auto& session = *live.value();
        for (std::size_t index = 0; index < kills.size(); ++index) {
            session.submit({1, {static_cast<eawr::sim::EntityId>(index + 2)}, tactical::DamagePayload{units(3000)}, kills[index]});
        }
        session.advance_to(last);
        expect(session.wait_for(last, std::chrono::seconds(60)), label + "the run completes");
        expect(session.snapshot_at(1) == nullptr, label + "the snapshots of the first ticks are gone");
        if (expected.empty()) {
            // The headless run of the recorded replay: its presented events, tick by tick.
            bool orders = false;
            auto headless = tactical::TacticalSession::from_replay(session.record(), {}, durability);
            const eawr::sim::InlineExecutor executor;
            while (headless && headless.value().completed_tick() < last) {
                auto tick = headless.value().step(executor);
                if (!tick) break;
                const auto& snapshot = *tick.value().snapshot;
                eawr::platform::LiveTickEvents record{snapshot.completed_tick(), {}, {}, {}};
                for (const auto& event : snapshot.events()) {
                    if (event.kind == tactical::EventKind::order_accepted) orders = true;
                    if (event.kind == tactical::EventKind::unit_destroyed) record.events.push_back(event);
                }
                if (!record.events.empty()) expected.push_back(std::move(record));
            }
            expect(orders, "the damage orders publish order events");
        }
        expect(expected.size() == kills.size(), label + "each station's destruction is published");
        const auto events = session.events_after(0, last);
        if (kept > last) {
            expect(!events.lost_through, label + "nothing is lost");
            expect(same_ticks(events.ticks, expected), label + "every destruction comes back in order, as headless, "
                   "without the orders");
            const auto tail = session.events_after(expected.front().tick, last);
            const std::vector<eawr::platform::LiveTickEvents> later(expected.begin() + 1, expected.end());
            expect(same_ticks(tail.ticks, later), label + "only the ticks after the asked one");
            const auto bounded = session.events_after(0, expected.front().tick);
            expect(bounded.ticks.size() == 1 && bounded.ticks.front().tick == expected.front().tick,
                   label + "only the ticks up to `through`");
        } else if (!expected.empty()) {
            // Every destruction is older than the bound: all are dropped and reported, the
            // reported range ending at the asked `through`.
            expect(events.ticks.empty(), label + "only the bound is kept");
            expect(events.lost_through == expected.back().tick, label + "the newest dropped tick is reported");
            const auto early = session.events_after(0, expected[2].tick);
            expect(early.lost_through == expected[2].tick, label + "the reported loss ends at `through`");
            expect(!session.events_after(last - 1, last).lost_through, label + "a reader that kept up loses nothing");
        }
        session.stop();
        expect(!session.failure(), label + "no step failed");
    }
}

// A snapshot of `tick` whose frame fired `shots` shots (each with its acquisition) and landed
// `hits` projectile hits.
[[nodiscard]] tactical::TacticalSnapshot busy_snapshot(const std::uint64_t tick, const std::size_t shots,
                                                       const std::size_t hits) {
    std::vector<tactical::CombatEvent> combat;
    combat.reserve(2 * shots + hits);
    for (std::size_t shot = 0; shot < shots; ++shot) {
        for (const auto kind : {tactical::CombatEventKind::target_acquired, tactical::CombatEventKind::weapon_fired}) {
            tactical::CombatEvent event;
            event.tick = tick - 1;
            event.kind = kind;
            event.shooter = 1 + shot % 100;
            event.weapon = static_cast<std::uint32_t>(shot / 100);
            event.target = 1000;
            combat.push_back(event);
        }
    }
    for (std::size_t hit = 0; hit < hits; ++hit) {
        tactical::CombatEvent event;
        event.tick = tick - 1;
        event.kind = tactical::CombatEventKind::projectile_hit;
        event.shooter = 1 + hit % 100;
        event.target = 1000;
        combat.push_back(event);
    }
    std::vector<tactical::Event> events;
    tactical::Event order;
    order.tick = tick - 1;
    order.kind = tactical::EventKind::order_accepted;
    order.player = 1;
    events.push_back(order);
    return tactical::TacticalSnapshot(tick, {}, {}, std::move(events), std::move(combat));
}

// #370 re-review 1: the event log is bounded by bytes as well as ticks. A synthetic battle of
// 100 units firing ten weapons every tick (1,000 shots a tick) with 50 hits a tick would hold
// about 1.9 GB of combat events over the default ten-minute tick window; the log keeps no shots,
// acquisitions or orders, stays under its byte bound after every tick, and reports exactly the
// ticks it dropped.
void test_event_log_bounds_a_high_event_rate() {
    using eawr::platform::LiveEventLog;
    constexpr std::size_t bound = std::size_t{1} << 20U;
    LiveEventLog log({.ticks = 18000, .bytes = bound});
    constexpr std::uint64_t ticks = 2000;
    constexpr std::size_t hits = 50;
    std::size_t peak = 0;
    for (std::uint64_t tick = 1; tick <= ticks; ++tick) {
        log.record(busy_snapshot(tick, 1000, hits));
        peak = std::max(peak, log.bytes());
    }
    expect(peak <= bound, "the log stays under its byte bound at every tick");
    const std::size_t per_tick = sizeof(eawr::platform::LiveTickEvents) + hits * sizeof(tactical::CombatEvent);
    expect(log.bytes() > bound - per_tick, "the log fills its byte bound");
    expect(log.size() == bound / per_tick, "the log keeps as many whole ticks as fit");
    const auto events = log.after(0, ticks);
    bool presented_only = !events.ticks.empty();
    for (const auto& record : events.ticks) {
        presented_only = presented_only && record.events.empty() && record.combat_events.size() == hits;
        for (const auto& event : record.combat_events) {
            presented_only = presented_only && event.kind == tactical::CombatEventKind::projectile_hit;
        }
    }
    expect(presented_only, "only the hits are kept: no shots, acquisitions or orders");
    // #862: a shot fired as an ability shot (AB-66) is kept for the view; an ordinary one is not.
    tactical::CombatEvent shot;
    shot.kind = tactical::CombatEventKind::weapon_fired;
    expect(!LiveEventLog::presented(shot), "an ordinary shot is not presented");
    tactical::Event special;
    special.kind = tactical::EventKind::special_weapon_fired;
    expect(LiveEventLog::presented(special), "WSW-33: a special weapon pulse reaches the audio consumer");
    special.kind = tactical::EventKind::special_weapon_ready;
    expect(LiveEventLog::presented(special), "WSW-34: a special weapon ready notice reaches the audio consumer");
    special.kind = tactical::EventKind::overwhelming_odds;
    expect(LiveEventLog::presented(special), "SND-65: the odds of a network battle reach the audio consumer");
    tactical::Event refused;
    refused.kind = tactical::EventKind::order_rejected;
    refused.order = tactical::OrderKind::reinforce;
    expect(LiveEventLog::presented(refused), "#7190: a refused reinforcement reaches the reinforcement pane");
    refused.order = tactical::OrderKind::move;
    expect(!LiveEventLog::presented(refused), "a refused move is not presented");
    tactical::Event sale{1, tactical::EventKind::pad_structure_sold, 2, 7, 9};
    LiveEventLog sale_log({.ticks = 100, .bytes = 4096});
    sale_log.record(tactical::TacticalSnapshot(1, {}, {}, {sale}));
    for (std::uint64_t tick = 2; tick <= 70; ++tick) sale_log.record(tactical::TacticalSnapshot(tick, {}, {}, {}));
    const auto sold = sale_log.after(0, 70);
    expect(sold.ticks.size() == 1 && sold.ticks.front().events.size() == 1
        && sold.ticks.front().events.front() == sale,
        "WBP-31: sale owner, parent and child survive discarded snapshot history for audio");
    tactical::CombatEvent expiry;
    expiry.kind = tactical::CombatEventKind::projectile_expired;
    expiry.target = 123; expiry.shooter = 9; expiry.aim = at(20, 30, 40);
    expiry.outcome = static_cast<std::uint32_t>(tactical::ProjectileExpiryReason::rocket_path_exhausted);
    expect(LiveEventLog::presented(expiry), "WAD-07: a projectile expiry is presented");
    const tactical::TacticalSnapshot empty(1, {}, {}, {});
    const tactical::TacticalSnapshot expired(1, {}, {}, {}, {expiry});
    expect(empty.sha256() == expired.sha256(), "WAD-07: expiry-only snapshots preserve canonical bytes");
    auto hit = expiry;
    hit.kind = tactical::CombatEventKind::projectile_hit;
    const tactical::TacticalSnapshot ordinary(1, {}, {}, {}, {hit});
    const tactical::TacticalSnapshot mixed(1, {}, {}, {}, {expiry, hit, expiry});
    expect(ordinary.sha256() == mixed.sha256(), "WAD-07: expiry events do not change mixed-event count or bytes");
    tactical::CombatEvent sourced;
    sourced.kind = tactical::CombatEventKind::sourced_damage;
    sourced.shooter = 9; sourced.target = 123; sourced.origin.x = units(5);
    expect(!LiveEventLog::presented(sourced), "WTA-31: a sourced damage report is for the AI, not the view");
    const tactical::TacticalSnapshot reported(1, {}, {}, {}, {sourced});
    expect(reported.sha256() != empty.sha256(), "WTA-31: a sourced damage report is canonical");
    LiveEventLog terminal_log({.ticks = 100, .bytes = 4096});
    terminal_log.record(expired);
    for (std::uint64_t tick = 2; tick <= 70; ++tick) terminal_log.record(tactical::TacticalSnapshot(tick, {}, {}, {}));
    const auto terminal = terminal_log.after(0, 70);
    expect(terminal.ticks.size() == 1 && terminal.ticks.front().combat_events.size() == 1
        && terminal.ticks.front().combat_events.front() == expiry,
        "WAD-07: terminal ID, reason and pose survive discarded snapshot history");
    shot.outcome = tactical::fired_ability_shot;
    expect(LiveEventLog::presented(shot), "an ability shot is presented");
    LiveEventLog hazards({.ticks = 5, .bytes = 1024});
    tactical::AsteroidImpact impact;
    impact.target = 7;
    impact.hit.source = 11;
    impact.hit.amount = units(3);
    hazards.record(busy_snapshot(1, 0, 0), std::span(&impact, 1));
    hazards.record(busy_snapshot(2, 0, 0));
    const auto held = hazards.after(0, 2);
    expect(held.ticks.size() == 1 && held.ticks.front().asteroid_impacts.size() == 1
        && held.ticks.front().asteroid_impacts.front().target == 7,
        "WHZ-14: asteroid impacts survive skipped snapshots in the bounded presentation log");
    expect(hazards.bytes() == sizeof(eawr::platform::LiveTickEvents) + sizeof(tactical::AsteroidImpact),
        "WHZ-14: retained asteroid impacts count against the presentation byte bound");
    shot.outcome = tactical::fired_barrage_shot;
    expect(LiveEventLog::presented(shot), "WAD-38: a Barrage override shot is presented");
    LiveEventLog overrides({.ticks = 5, .bytes = 1024});
    overrides.record(tactical::TacticalSnapshot(1, {}, {}, {}, {shot}));
    const auto retained = overrides.after(0, 1);
    expect(retained.ticks.size() == 1 && retained.ticks.front().combat_events.size() == 1
        && retained.ticks.front().combat_events.front().outcome == tactical::fired_barrage_shot,
        "WAD-38: the bounded event log retains the override flag for projectile look selection");
    shot.kind = tactical::CombatEventKind::target_acquired;
    expect(!LiveEventLog::presented(shot), "WAD-38: an acquisition is filtered even with an override flag");
    const std::uint64_t oldest = events.ticks.empty() ? 0 : events.ticks.front().tick;
    expect(events.ticks.size() == log.size() && events.ticks.back().tick == ticks, "the newest ticks are kept");
    expect(events.lost_through == oldest - 1, "the gap ends right before the oldest kept tick");
    expect(!log.after(oldest - 1, ticks).lost_through, "a reader past the gap loses nothing");
    // One tick whose hits alone exceed the bound is dropped whole, and reported; the older
    // ticks stay.
    const std::size_t before = log.size();
    log.record(busy_snapshot(ticks + 1, 0, bound / sizeof(tactical::CombatEvent) + 1));
    expect(log.bytes() <= bound && log.size() == before, "an oversized tick is dropped alone");
    expect(log.after(ticks, ticks + 1).lost_through == ticks + 1, "the oversized tick is reported lost");
    std::cout << "event log: sizeof(LiveTickEvents) " << sizeof(eawr::platform::LiveTickEvents) << ", sizeof(Event) "
              << sizeof(tactical::Event) << ", sizeof(CombatEvent) " << sizeof(tactical::CombatEvent) << '\n';
}

void test_event_log_keeps_pad_audio_events() {
    using eawr::platform::LiveEventLog;
    const std::vector<tactical::Event> events{
        {1, tactical::EventKind::pad_captured, 2, 1, 9},
        {2, tactical::EventKind::pad_construction_started, 2, 0, 10},
        {3, tactical::EventKind::pad_construction_completed, 2, 0, 11},
    };
    LiveEventLog log({.ticks = 100, .bytes = 4096});
    for (const auto& event : events) {
        expect(LiveEventLog::presented(event), "pad capture and construction events are presented");
        log.record(tactical::TacticalSnapshot(event.tick, {}, {}, {event}));
    }
    for (std::uint64_t tick = 4; tick <= 70; ++tick) {
        log.record(tactical::TacticalSnapshot(tick, {}, {}, {}));
    }
    const auto delivered = log.after(0, 70);
    expect(!delivered.lost_through && delivered.ticks.size() == events.size(),
        "each pad audio event survives skipped snapshots until the presentation consumer reads it");
    for (std::size_t index = 0; index < delivered.ticks.size() && index < events.size(); ++index) {
        const auto& record = delivered.ticks[index];
        expect(record.tick == events[index].tick && record.events == std::vector{events[index]},
            "pad audio delivery preserves kind, tick, owner, previous owner and child identity");
    }
    expect(log.after(3, 70).ticks.empty(), "the consumer cursor does not redeliver pad audio events");
}

// #370 re-review 3: the reported loss never runs past the asked range, and a dropped tick
// outside it is not reported at all.
void test_event_log_keeps_base_attack_metadata() {
    using eawr::platform::LiveEventLog;
    tactical::TacticalInstance target;
    target.entity_id = 1; target.type_id = 9; target.owner = 1;
    target.fixed_transform.rows[0][3] = units(12);
    tactical::TacticalInstance shooter;
    shooter.entity_id = 2; shooter.type_id = 10; shooter.owner = 2;
    tactical::CombatEvent shot;
    shot.kind = tactical::CombatEventKind::weapon_fired; shot.shooter = 2; shot.target = 1;
    const std::array<tactical::TypeId, 1> bases{9};
    LiveEventLog log({.ticks = 100, .bytes = 4096});
    log.record(tactical::TacticalSnapshot(1, {}, {target, shooter}, {}, {shot}), {}, bases);
    for (std::uint64_t tick = 2; tick <= 70; ++tick) log.record(tactical::TacticalSnapshot(tick, {}, {}, {}), {}, bases);
    const auto held = log.after(0, 70);
    expect(held.ticks.size() == 1 && held.ticks.front().base_attacks.size() == 1,
        "SND-40: sparse base attack survives evicted metadata and empty ticks");
    if (!held.ticks.empty() && !held.ticks.front().base_attacks.empty()) {
        const auto& attack = held.ticks.front().base_attacks.front();
        expect(attack.target == 1 && attack.type == 9 && attack.owner == 1 && attack.attacker == 2
            && attack.position.x == units(12), "SND-40: retain notification-time ownership, type and position");
    }
    const auto bytes = sizeof(eawr::platform::LiveTickEvents) + sizeof(eawr::platform::LiveBaseAttack);
    expect(log.bytes() == bytes, "SND-40: base metadata counts against the journal byte bound");
    LiveEventLog excluded({.ticks = 100, .bytes = 4096});
    excluded.record(tactical::TacticalSnapshot(1, {}, {target, shooter}, {}, {shot}));
    expect(excluded.size() == 0, "SND-40: ordinary types do not opt into the sparse base journal");
    LiveEventLog bounded({.ticks = 100, .bytes = bytes - 1});
    bounded.record(tactical::TacticalSnapshot(1, {}, {target, shooter}, {}, {shot}), {}, bases);
    expect(bounded.bytes() == 0 && bounded.after(0, 1).lost_through == 1,
        "SND-40: oversized base notification reports a gap without unbounded retention");
}

void test_event_log_keeps_hardpoint_loss() {
    using eawr::platform::LiveEventLog;
    tactical::TacticalInstance parent;
    parent.entity_id = 1; parent.type_id = 9; parent.owner = 1;
    parent.durability.emplace();
    parent.durability->hull = units(100);
    tactical::HardpointStatus point;
    point.role = tactical::HardpointRole::weapon;
    point.state = tactical::HardpointState::destroyed;
    parent.durability->hardpoints = {point, point, point};
    parent.durability->hardpoints[2].state = tactical::HardpointState::intact;
    tactical::Event loss;
    loss.kind = tactical::EventKind::hardpoint_destroyed; loss.unit = 1; loss.player = 1;
    auto second = loss; second.hardpoint = 1;
    LiveEventLog log({.ticks = 100, .bytes = 4096});
    log.record(tactical::TacticalSnapshot(1, {}, {parent}, {loss, second}));
    for (std::uint64_t tick = 2; tick <= 70; ++tick) log.record(tactical::TacticalSnapshot(tick, {}, {}, {}));
    const auto held = log.after(0, 70);
    expect(held.ticks.size() == 1 && held.ticks.front().hardpoint_losses.size() == 2,
        "BA-64: hardpoint warning inputs survive snapshot eviction");
    if (held.ticks.empty() || held.ticks.front().hardpoint_losses.size() != 2) return;
    const auto& losses = held.ticks.front().hardpoint_losses;
    expect(losses[0].standing == std::vector<std::uint32_t>{1, 2}
        && losses[1].standing == std::vector<std::uint32_t>{2},
        "BA-64: same-tick losses retain notification order for last-of-class selection");
    expect(losses[1].unit == 1 && losses[1].type == 9 && losses[1].owner == 1
        && losses[1].weapon && losses[1].weapons_remaining, "BA-64: immutable loss identity and weapon eligibility");
    expect(log.after(1, 70).ticks.empty(), "BA-64: advancing the journal cursor consumes warnings once");
    const auto bytes = sizeof(eawr::platform::LiveTickEvents) + 2 * sizeof(tactical::Event)
        + 2 * sizeof(eawr::platform::LiveHardpointLoss) + 3 * sizeof(std::uint32_t);
    expect(log.bytes() == bytes, "BA-64: nested warning metadata counts against journal byte bound");
    LiveEventLog bounded({.ticks = 100, .bytes = bytes - 1});
    bounded.record(tactical::TacticalSnapshot(1, {}, {parent}, {loss, second}));
    expect(bounded.bytes() == 0 && bounded.after(0, 1).lost_through == 1,
        "BA-64: oversized warning record reports a gap");
    parent.durability->hull = units(0);
    LiveEventLog dead({.ticks = 100, .bytes = 4096});
    dead.record(tactical::TacticalSnapshot(1, {}, {parent}, {loss}));
    expect(dead.after(0, 1).ticks.front().hardpoint_losses.empty(), "BA-64: dying parent/self-destruct stays silent");
    // WSD-04: the self-destruct service publishes unit destruction after removing
    // the parent. Its standing hardpoints explode only in the presentation consumer.
    tactical::Event death = loss;
    death.kind = tactical::EventKind::unit_destroyed;
    LiveEventLog self_destruct({.ticks = 100, .bytes = 4096});
    self_destruct.record(tactical::TacticalSnapshot(1, {}, {}, {death}));
    expect(self_destruct.after(0, 1).ticks.front().hardpoint_losses.empty(),
        "BA-64/WSD-04: self-destruct's unit-only notification never creates a warning");
    LiveEventLog loss_then_self_destruct({.ticks = 100, .bytes = 4096});
    loss_then_self_destruct.record(tactical::TacticalSnapshot(1, {}, {}, {loss, death}));
    expect(loss_then_self_destruct.after(0, 1).ticks.front().hardpoint_losses.empty(),
        "BA-64/WSD-04: removed self-destructing parent excludes an earlier same-tick hardpoint loss");
}

void test_event_log_keeps_unit_losses() {
    using eawr::platform::LiveEventLog;
    const auto losses = std::make_shared<const std::vector<tactical::BattleLoss>>(
        std::vector<tactical::BattleLoss>{{1, 10, 2, 1, 1}, {1, 20, 2, 1, 8},
            {2, 30, 1, 1, 8}, {1, 40, 2, 1, 9}});
    const auto snapshot = [&](const std::uint64_t completed) {
        return tactical::TacticalSnapshot(completed, {}, {}, {}, {}, {}, std::nullopt,
            {}, {}, {}, {}, {}, {}, losses);
    };
    LiveEventLog log({.ticks = 100, .bytes = 4096});
    log.record(snapshot(9));
    const auto held = log.after(0, 70);
    expect(held.ticks.size() == 1 && held.ticks.front().unit_losses
        == std::vector<tactical::BattleLoss>{(*losses)[1], (*losses)[2]},
        "BA-65: retain only this tick's ordered losses, without live instances or visible poses");
    expect(log.after(9, 70).ticks.empty(), "BA-65: journal cursor consumes loss warnings once");
    const auto bytes = sizeof(eawr::platform::LiveTickEvents) + 2 * sizeof(tactical::BattleLoss);
    expect(log.bytes() == bytes, "BA-65: retained losses count against the journal bound");
    LiveEventLog bounded({.ticks = 100, .bytes = bytes - 1});
    bounded.record(snapshot(9));
    expect(bounded.bytes() == 0 && bounded.after(0, 9).lost_through == 9,
        "BA-65: oversized loss record reports a gap");
    log.record(snapshot(10));
    const auto next = log.after(9, 10);
    expect(next.ticks.size() == 1 && next.ticks.front().unit_losses
        == std::vector<tactical::BattleLoss>{(*losses)[3]},
        "BA-65: cumulative ledger does not replay previous tick losses");
    LiveEventLog initial({.ticks = 100, .bytes = 4096});
    initial.record(snapshot(0));
    expect(initial.size() == 0, "BA-65: initial snapshot cannot underflow the delivery tick");
}

void test_event_log_keeps_sparse_ability_frames() {
    using eawr::platform::LiveEventLog;
    const auto snapshot = [](const std::uint64_t tick, std::vector<tactical::AbilitySpawnState> spawns) {
        return tactical::TacticalSnapshot(tick, {}, {}, {}, {}, {}, std::nullopt,
            {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, std::move(spawns));
    };
    tactical::AbilitySpawnState bomb;
    bomb.id = 7; bomb.due = 5; bomb.kind = tactical::AbilityKind::harmonic_bomb;
    LiveEventLog log({.ticks = 20, .bytes = 4096});
    for (std::uint64_t tick = 1; tick <= 5; ++tick) log.record(snapshot(tick, {bomb}));
    expect(log.size() == 0, "pending countdowns do not retain every empty frame");
    log.record(snapshot(6, {})); // The authoritative bomb metadata disappeared on expiry.
    log.record(snapshot(7, {}));
    const auto due = log.after(0, 7);
    expect(due.ticks.size() == 1 && due.ticks.front().tick == 6 && due.ticks.front().events.empty()
        && due.ticks.front().combat_events.empty(), "WHE-62: an eventless detonation frame survives exactly once");
    expect(log.bytes() == sizeof(eawr::platform::LiveTickEvents), "empty ability frames count against the byte bound");
    tactical::Event input;
    input.kind = tactical::EventKind::order_accepted; input.order = tactical::OrderKind::ability;
    log.record(tactical::TacticalSnapshot(8, {}, {}, {input}));
    input.kind = tactical::EventKind::order_rejected;
    log.record(tactical::TacticalSnapshot(9, {}, {}, {input}));
    const auto activation = log.after(7, 9);
    expect(activation.ticks.size() == 1 && activation.ticks.front().tick == 8
        && activation.ticks.front().events.empty(), "instant accepted abilities retain their frame without unfiltering orders");
    LiveEventLog bounded({.ticks = 2, .bytes = 1});
    bomb.due = 100;
    bounded.record(snapshot(1, {bomb}));
    bounded.record(snapshot(101, {}));
    expect(bounded.size() == 0 && !bounded.after(0, 101).lost_through,
        "pending due markers outside the history horizon are not retained");
    bomb.due = 102;
    bounded.record(snapshot(102, {bomb}));
    bounded.record(snapshot(103, {}));
    expect(bounded.after(102, 103).lost_through == 103,
        "an oversized empty ability record reports its dropped presentation frame");
}

void test_event_log_gap_stays_in_the_asked_range() {
    using eawr::platform::LiveEventLog;
    {
        // Only tick 10 had events; a tick bound of 5 drops it at completed tick 15.
        LiveEventLog log({.ticks = 5, .bytes = std::size_t{1} << 20U});
        for (std::uint64_t tick = 1; tick <= 15; ++tick) log.record(busy_snapshot(tick, 0, tick == 10 ? 1 : 0));
        expect(log.size() == 0, "tick 10 left the log");
        expect(!log.after(0, 2).lost_through, "events_after(0, 2) lost nothing: tick 10 is outside it");
        expect(log.after(0, 10).lost_through == 10, "events_after(0, 10) lost tick 10");
        expect(log.after(9, 15).lost_through == 10, "events_after(9, 15) lost tick 10");
        expect(!log.after(10, 15).lost_through, "events_after(10, 15) lost nothing: the boundary");
        expect(!log.after(2, 2).lost_through, "an empty range loses nothing");
    }
    {
        // Ticks 1 and 10 had events and both were dropped: (0, 2] may have lost tick 1.
        LiveEventLog log({.ticks = 5, .bytes = std::size_t{1} << 20U});
        for (std::uint64_t tick = 1; tick <= 15; ++tick) {
            log.record(busy_snapshot(tick, 0, tick == 1 || tick == 10 ? 1 : 0));
        }
        expect(log.after(0, 2).lost_through == 2, "events_after(0, 2) reports its loss up to 2, not 10");
        expect(log.after(0, 15).lost_through == 10, "the whole range reports the newest dropped tick");
    }
    {
        // The exact eviction boundary: an event of tick T is kept through completed tick
        // T + ticks - 1 and dropped at T + ticks.
        LiveEventLog log({.ticks = 5, .bytes = std::size_t{1} << 20U});
        for (std::uint64_t tick = 1; tick <= 14; ++tick) log.record(busy_snapshot(tick, 0, tick == 10 ? 1 : 0));
        expect(log.size() == 1 && !log.after(0, 14).lost_through, "tick 10 is kept at completed tick 14");
        log.record(busy_snapshot(15, 0, 0));
        expect(log.size() == 0 && log.after(0, 15).lost_through == 10, "and dropped at completed tick 15");
    }
}

// Real-time pacing: orders submitted without a tick while the session runs are stamped with the
// next tick; the recorded replay reproduces every live hash headless.
void test_real_time_records_its_replay(const std::filesystem::path& fixtures) {
    const auto parsed = tactical::parse_replay(read_bytes(fixtures / "tactical-motion.eawr-replay"), "tactical-motion");
    if (!parsed) return;
    const auto& setup = parsed.value().setup;
    auto live = LiveSession::start(setup, {}, {}, motion_table(), {},
        {.workers = LiveSession::game_worker_count(), .pacing = LiveSession::Pacing::real_time});
    expect(static_cast<bool>(live), "a real-time session starts");
    if (!live) return;
    auto& session = *live.value();
    std::vector<std::uint64_t> seen;
    {
        const Reader reader(session);
        expect(session.wait_for(3, std::chrono::seconds(10)), "real time reaches tick 3");
        seen.push_back(session.completed_tick());
        session.submit({1, {1}, tactical::MovePayload{at(0, -1500, 0)}, std::nullopt});
        session.submit({2, {2}, tactical::MovePayload{at(-1500, 2500, 0)}, std::nullopt});
        expect(session.wait_for(seen.back() + 10, std::chrono::seconds(10)), "real time runs on");
        seen.push_back(session.completed_tick());
        session.submit({1, {1}, tactical::FacePayload{at(-600, 0, 0)}, std::nullopt});
        // Player 1 does not own unit 2: accepted into the queue, rejected at execution.
        session.submit({1, {2}, tactical::StopPayload{}, std::nullopt});
        // A tick that has already executed is refused at submission.
        session.submit({2, {2}, tactical::StopPayload{}, 1});
        expect(session.wait_for(seen.back() + 10, std::chrono::seconds(10)), "real time runs further");
        expect(reader.ordered(), "the real-time reader sees ordered frames");
    }
    session.stop();
    const auto hashes = session.tick_hashes();
    const auto replay = session.record();
    expect(!session.failure(), "no real-time step failed");
    expect(replay.final_tick_count == hashes.size() && hashes.size() == session.completed_tick(),
           "one hash per completed tick");
    expect(replay.commands.size() == 4, "the four accepted submissions are recorded");
    if (replay.commands.size() == 4) {
        expect(replay.commands[0].key.tick >= seen[0] && replay.commands[1].key.tick >= replay.commands[0].key.tick,
               "orders are stamped with the next tick when the simulation thread takes them");
        expect(replay.commands[2].key.tick >= seen[1], "later orders get later ticks");
    }
    bool late = false;
    bool not_owned = false;
    for (const auto& diagnostic : session.rejected_orders()) {
        late = late || diagnostic.code == tactical::diagnostic_codes::late_command;
        not_owned = not_owned || diagnostic.code == tactical::diagnostic_codes::command_rejected;
    }
    expect(late, "a late order is reported");
    expect(not_owned, "an order for another player's unit is reported at execution");
    expect(headless_hashes(replay) == hashes, "the recorded real-time run reproduces its hashes headless");
    const auto helper = eawr::platform::headless_tick_hashes(replay, {}, {}, motion_table(), {});
    expect(helper && helper.value() == hashes, "headless_tick_hashes gives the same hashes");
}

[[nodiscard]] tactical::PlayerCommand command_at(const std::uint64_t tick, const tactical::PlayerId player,
                                                  const std::uint64_t sequence, const eawr::sim::EntityId unit,
                                                  tactical::CommandPayload payload) {
    tactical::PlayerCommand command;
    command.key = {tick, player, sequence};
    command.units = {unit};
    command.payload = std::move(payload);
    return command;
}

// #316 review 1 and the UI-07 contract: a local player's input comes from the command source
// on the simulation thread with the scheduler's keys, and a debug order preloaded for a later
// tick of the same player neither blocks that input nor collides with its keys.
void test_command_source_and_held_orders(const std::filesystem::path& fixtures) {
    const auto parsed = tactical::parse_replay(read_bytes(fixtures / "tactical-motion.eawr-replay"), "tactical-motion");
    if (!parsed) return;
    const auto main_thread = std::this_thread::get_id();
    std::atomic<std::uint64_t> calls{0};
    std::atomic<bool> off_main{true};
    std::atomic<bool> in_order{true};
    // The scheduler's stream for player 1: tick 5 sequence 0, tick 12 sequence 7.
    const std::vector<tactical::PlayerCommand> input{
        command_at(5, 1, 0, 1, tactical::MovePayload{at(0, -1500, 0)}),
        command_at(12, 1, 7, 1, tactical::FacePayload{at(-600, 0, 0)})};
    LiveSession::Options options{.workers = 2, .pacing = LiveSession::Pacing::driven};
    options.command_source = [&, input](const std::uint64_t next_tick) {
        off_main = off_main && std::this_thread::get_id() != main_thread;
        in_order = in_order && calls.fetch_add(1) == next_tick;
        std::vector<tactical::PlayerCommand> due;
        for (const auto& command : input) {
            if (command.key.tick == next_tick) due.push_back(command);
        }
        return due;
    };
    auto live = LiveSession::start(parsed.value().setup, {}, {}, motion_table(), {}, options);
    expect(static_cast<bool>(live), "a session with a command source starts");
    if (!live) return;
    auto& session = *live.value();
    // Preloaded before any input: player 1 at tick 20, player 2 at tick 3.
    session.submit({1, {1}, tactical::StopPayload{}, 20});
    session.submit({2, {2}, tactical::MovePayload{at(-1500, 2500, 0)}, 3});
    session.advance_to(8);
    expect(session.wait_for(8, std::chrono::seconds(60)), "the session reaches tick 8");
    // An untimed order for the same player between its input commands.
    session.submit({1, {1}, tactical::MovePayload{at(400, -900, 0)}, std::nullopt});
    session.advance_to(30);
    expect(session.wait_for(30, std::chrono::seconds(60)), "the session reaches tick 30");
    session.stop();
    expect(!session.failure(), "no step failed with a command source");
    expect(session.rejected_orders().empty(), "a held later order does not reject the player's earlier input");
    expect(off_main, "the command source runs on the simulation thread");
    expect(in_order && calls == 30, "the command source is called once per tick, right before it runs");
    const auto replay = session.record();
    std::vector<std::tuple<std::uint64_t, tactical::PlayerId, std::uint64_t>> keys;
    for (const auto& command : replay.commands) keys.emplace_back(command.key.tick, command.key.player_id, command.key.sequence);
    const std::vector<std::tuple<std::uint64_t, tactical::PlayerId, std::uint64_t>> expected{
        {3, 2, 0}, {5, 1, 0}, {8, 1, 1}, {12, 1, 7}, {20, 1, 8}};
    expect(keys == expected, "source keys are kept and held orders take the next sequence at their tick");
    expect(headless_hashes(replay) == session.tick_hashes(), "the run with a command source reproduces headless");
}

// #13014: orders and the target that follows them can both arrive while the simulation thread is between taking its orders
// and stepping. The tick must wait for the next pass, which takes the orders; stepping at once would lose them.
// The sink of a requested save runs on the simulation thread at exactly that point.
void test_driven_step_takes_orders_given_before_its_target(const std::filesystem::path& fixtures) {
    const auto parsed = tactical::parse_replay(read_bytes(fixtures / "tactical-motion.eawr-replay"), "tactical-motion");
    if (!parsed) return;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{8}}) {
        const std::string label = std::to_string(workers) + " workers: ";
        auto live = LiveSession::start(parsed.value().setup, {}, {}, motion_table(), {},
            {.workers = workers, .pacing = LiveSession::Pacing::driven});
        expect(static_cast<bool>(live), label + "the session for orders before a target starts");
        if (!live) continue;
        auto& session = *live.value();
        session.request_save([&session](std::uint64_t, eawr::core::Result<std::vector<std::uint8_t>>) {
            static_cast<void>(session.submit({1, {1}, tactical::StopPayload{}, 0}));
            static_cast<void>(session.submit({2, {2}, tactical::MovePayload{at(-1500, 2500, 0)}, 0}));
            session.advance_to(3);
        });
        expect(session.wait_for(3, std::chrono::seconds(60)), label + "the session reaches the target");
        session.stop();
        expect(session.rejected_orders().empty(), label + "no order given before the target is refused as late");
        const auto replay = session.record();
        expect(replay.commands.size() == 2 && replay.commands[0].key == eawr::sim::CommandKey{0, 1, 0}
                && replay.commands[1].key == eawr::sim::CommandKey{0, 2, 0},
            label + "orders given before the target run on their tick");
        expect(headless_hashes(replay) == session.tick_hashes(), label + "the run reproduces headless");
    }
}

// DC-7 #8374 (review of #9631): a watched replay announces only the cheats the simulation applied. A presentation that stalls
// until the snapshots of a refused cheat's tick have left the history must still see it as refused: the record carries the
// tick's own result (it is not looked up in the evicted snapshot's events).
void test_refused_cheat_stays_refused_after_the_history_moved_on() {
    tactical::TacticalReplay replay;
    replay.setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    replay.setup.debug_permitted = true;
    replay.final_tick_count = 100;
    // Player 1 has a ledger, player 2 has none: its money is refused at execution; player 1's is applied; a battle switch is
    // applied and never has an event of its own.
    const auto cheat = [](const std::uint64_t tick, const tactical::PlayerId player, const std::uint64_t sequence, tactical::CommandPayload payload) {
        tactical::PlayerCommand command = command_at(tick, player, sequence, 0, std::move(payload));
        command.units.clear();
        command.debug = true;
        return command;
    };
    replay.commands = {cheat(5, 2, 0, tactical::CreditGrantPayload{units(100)}), cheat(6, 1, 0, tactical::CreditGrantPayload{units(100)}),
        cheat(7, 1, 1, tactical::BattleCheatPayload{tactical::BattleCheatKind::cease_fire, tactical::battle_cheat_flip, 0})};
    tactical::TacticalContent content;
    content.motion = motion_table();
    content.economy.players = {{1, {}, 0, true}};
    for (const std::size_t workers : eawr::platform::determinism_worker_counts()) {
        const std::string label = std::to_string(workers) + " workers: ";
        auto live = LiveSession::start(replay, content, {.workers = workers, .pacing = LiveSession::Pacing::driven, .history = 4});
        expect(static_cast<bool>(live), label + "the replay session starts");
        if (!live) continue;
        auto& session = *live.value();
        session.advance_to(replay.final_tick_count);
        expect(session.wait_for(replay.final_tick_count, std::chrono::seconds(60)), label + "the replay runs to its end while presentation is away");
        expect(!session.failure(), label + "no step failed");
        expect(session.snapshot_at(6) == nullptr && session.snapshot_at(7) == nullptr,
            label + "the snapshots of the cheats' ticks left the history");
        const auto records = session.debug_use_records(0);
        expect(records && records->size() == 3, label + "all three cheats are recorded");
        if (!records || records->size() != 3) continue;
        expect(!(*records)[0].accepted && (*records)[0].player == 2, label + "the refused money stays refused with its snapshot gone");
        expect((*records)[1].accepted && (*records)[1].verb == "money", label + "the applied money is an announcement");
        expect((*records)[2].accepted && (*records)[2].verb == "ceasefire", label + "the applied battle switch is an announcement");
        session.stop();
    }
}

// #316 review 2: an exception on the simulation thread becomes the session's failure instead
// of terminating the process; waiters wake and stop() joins.
void test_simulation_thread_exception() {
    for (const bool standard : {true, false}) {
        const std::string label = standard ? "std::exception: " : "non-standard exception: ";
        tactical::TacticalSetup setup;
        setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
        LiveSession::Options options{.workers = 2, .pacing = LiveSession::Pacing::driven};
        options.command_source = [standard](const std::uint64_t next_tick) -> std::vector<tactical::PlayerCommand> {
            if (next_tick == 3) {
                if (standard) throw std::runtime_error("injected fault");
                throw 42;
            }
            return {};
        };
        auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
        expect(static_cast<bool>(live), label + "the session starts");
        if (!live) continue;
        auto& session = *live.value();
        session.advance_to(10);
        expect(!session.wait_for(10, std::chrono::seconds(30)), label + "the failed session never reaches tick 10");
        const auto failure = session.failure();
        expect(failure && failure->code == tactical::diagnostic_codes::worker_failure, label + "the exception is the session's failure");
        expect(failure && failure->message.find("stopped before tick 3") != std::string::npos, label + "the failure names the tick");
        if (failure && standard) expect(failure->message.find("injected fault") != std::string::npos, label + "the failure names the exception");
        expect(session.completed_tick() == 3, label + "stepping stops before the failing tick");
        session.stop();
        expect(session.tick_hashes().size() == 3, label + "the completed ticks keep their hashes");
    }
}

// #77: a live session bound to victory rules decides the outcome on its own thread, publishes it
// in its snapshots and records a replay whose headless hashes, with the same rules, match.
void test_victory_outcome() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    for (const auto& [id, owner] : {std::pair{1U, 1U}, std::pair{2U, 2U}}) {
        tactical::UnitState station;
        station.entity_id = id;
        station.type_id = 40;
        station.owner = owner;
        station.position = at(id == 1 ? -3000 : 3000, 0, 0);
        setup.units.push_back(station);
    }
    tactical::DurabilityTable durability;
    durability.rules = {decimal("0.2"), decimal("0.4"), decimal("0.33")};
    durability.profiles = {{40, units(2400), std::nullopt, false, {}}};
    tactical::VictoryRules victory;
    victory.condition = tactical::VictoryCondition::enemy_starbase_destroyed;
    victory.starbase_types = {40};
    victory.contenders = {1, 2};
    victory.humans = {1};
    auto live = LiveSession::start(setup, {}, durability, {}, {},
        {.workers = 2, .pacing = LiveSession::Pacing::driven}, victory);
    expect(static_cast<bool>(live), "a live session with victory rules starts");
    if (!live) return;
    auto& session = *live.value();
    session.submit({1, {2}, tactical::DamagePayload{units(3000)}, 3});
    session.advance_to(6);
    expect(session.wait_for(6, std::chrono::seconds(30)), "the victory session reaches tick 6");
    const auto latest = session.frame().latest;
    expect(latest && latest->outcome() && latest->outcome()->winner == 1U && latest->outcome()->decided_tick == 3
            && latest->outcome()->deciding_unit == 2U,
        "the live snapshot carries the outcome: player 1 wins at tick 3");
    const auto decided = session.snapshot_at(4);
    bool reported = false;
    if (decided) {
        for (const auto& event : decided->events()) reported = reported || event.kind == tactical::EventKind::victory;
    }
    expect(reported, "the deciding tick's snapshot has the victory event");
    std::size_t loss_count = 0;
    bool loss_retained = false;
    for (const auto& record : session.events_after(0, 6).ticks) {
        loss_count += record.unit_losses.size();
        for (const auto& loss : record.unit_losses)
            loss_retained = record.tick == 4 && loss.tick == 3 && loss.owner == 2
                && loss.type == 40 && loss.count == 1;
    }
    expect(loss_count == 1 && loss_retained,
        "BA-65: a real station kill publishes one loss row at its completed death tick");
    UnitLossPlaySpy owner, other;
    owner.advance(session, 6, 2);
    other.advance(session, 6, 1);
    expect(owner.requests == std::vector<const UnitLossPlaySpy::Cue*>{&owner.authored}
        && other.requests.empty(), "BA-65: station kill journal reaches one authored play request for its owner only");
    owner.advance(session, 6, 2);
    expect(owner.requests.size() == 1, "BA-65: another presentation frame cannot replay the consumed station loss");
    if (!latest || !latest->outcome()) return;
    const auto end_tick = latest->outcome()->end_tick;
    session.halt_at(end_tick);
    session.advance_to(end_tick);
    expect(session.wait_for(end_tick, std::chrono::seconds(30)), "the finished recording reaches the battle end tick");
    eawr::platform::StandaloneTacticalFeed feed(std::move(live).value());
    const auto saved = eawr::platform::serialize_finished_replay(feed);
    const auto replay_output = tactical::write_replay(feed.record());
    expect(saved && replay_output && saved.value() == replay_output.value(),
        "the production Save serializer matches replay output for a finished live session");
    if (saved) {
        const auto parsed = tactical::parse_replay(saved.value());
        expect(parsed && parsed.value().final_tick_count == end_tick, "the saved recording ends at the finished battle tick");
    }
    const auto headless = eawr::platform::headless_tick_hashes(session.record(), {}, durability, {}, {}, victory);
    expect(headless && headless.value() == session.tick_hashes(), "the live victory run matches its headless replay");
}

// #7556: a driver's desync check gets the completed tick's encoding without a second encode on the simulation thread.
void expect_exchange_reuses_encoding(const eawr::platform::LiveStepContext& context, const std::string& label) {
    namespace profile = eawr::core::tick_profile;
    profile::Recording recording;
    recording.costs.reserve(256);
    const auto bytes = [&] {
        const profile::Capture capture(recording);
        return context.canonical_state();
    }();
    expect(eawr::sim::sha256_hex(bytes) == context.world_hash(), label + ": the exchanged state is the hashed one");
    expect(std::none_of(recording.costs.begin(), recording.costs.end(), [](const auto& cost) {
        return cost.name == "serial.tactical.finish.encoding"; }), label + ": the exchange encoded the state again");
}

void test_unit_loss_delivery_after_restart_and_catch_up() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    for (const auto id : {1U, 2U, 3U}) {
        tactical::UnitState station;
        station.entity_id = id; station.type_id = 40; station.owner = id == 1 ? 1U : 2U;
        station.position = at(static_cast<std::int64_t>(id) * 3000, 0, 0);
        setup.units.push_back(station);
    }
    tactical::DurabilityTable durability;
    durability.rules = {decimal("0.2"), decimal("0.4"), decimal("0.33")};
    durability.profiles = {{40, units(2400), std::nullopt, false, {}}};
    const std::vector<tactical::PlayerCommand> commands{
        command_at(3, 1, 0, 2, tactical::DamagePayload{units(3000)}),
        command_at(12, 1, 1, 3, tactical::DamagePayload{units(3000)})};
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        bool replaced = false;
        LiveSession::Options options{.workers = workers, .pacing = LiveSession::Pacing::driven, .history = 2};
        options.command_source = [&commands](const std::uint64_t tick) {
            std::vector<tactical::PlayerCommand> due;
            for (const auto& command : commands) if (command.key.tick == tick) due.push_back(command);
            return due;
        };
        options.step_driver = [&](eawr::platform::LiveStepContext& context,
            std::span<const tactical::PlayerCommand> due, std::uint64_t) {
            using Result = eawr::core::Result<bool>;
            if (context.completed_tick() == 8 && !replaced) {
                auto staged = context.rebuild(); if (!staged) return Result::failure(staged.error());
                auto installed = staged.value()->install(std::span(commands.data(), 1));
                if (!installed) return Result::failure(installed.error());
                while (staged.value()->completed_tick() < 8) {
                    auto stepped = staged.value()->step(); if (!stepped) return Result::failure(stepped.error());
                }
                expect(staged.value()->snapshot()->losses().size() == 1
                    && context.state_hash() == staged.value()->state_hash(),
                    "BA-65: catch-up really replays the earlier kill without changing the held live world");
                auto activated = staged.value()->activate(); if (!activated) return Result::failure(activated.error());
                replaced = true;
            }
            auto installed = context.install(due); if (!installed) return Result::failure(installed.error());
            auto stepped = context.step();
            if (stepped) expect_exchange_reuses_encoding(context, replaced ? "after a rebuilt world took over" : "before the rebuild");
            return stepped ? Result::success(true) : Result::failure(stepped.error());
        };
        auto live = LiveSession::start(setup, {}, durability, {}, {}, options);
        expect(static_cast<bool>(live), "BA-65: loss catch-up fixture starts");
        if (!live) continue;
        auto& session = *live.value();
        session.advance_to(6);
        expect(session.wait_for(6, std::chrono::seconds(30)), "BA-65: first station kill completes");
        expect(!session.snapshot_at(4), "BA-65: death snapshot is evicted before delivery");
        UnitLossPlaySpy owner, other;
        owner.advance(session, 6, 2); other.advance(session, 6, 1);
        expect(owner.requests == std::vector<const UnitLossPlaySpy::Cue*>{&owner.authored}
            && other.requests.empty(), "BA-65: retained real loss reaches the owner after snapshot eviction");
        session.advance_to(10);
        expect(session.wait_for(10, std::chrono::seconds(30)), "BA-65: catch-up activates and resumes");
        UnitLossPlaySpy catch_up;
        catch_up.advance(session, 10, 2);
        owner.advance(session, 10, 2);
        expect(replaced && session.frame().latest->losses().size() == 1
            && session.events_after(0, 10).ticks.empty() && catch_up.requests.empty() && owner.requests.size() == 1,
            "BA-65: activation clears old loss notifications; even a fresh cursor cannot replay catch-up kills");
        session.advance_to(16);
        expect(session.wait_for(16, std::chrono::seconds(30)), "BA-65: post-activation station kill completes");
        owner.advance(session, 16, 2); other.advance(session, 16, 1); catch_up.advance(session, 16, 2);
        expect(owner.requests.size() == 2 && other.requests.empty()
            && catch_up.requests == std::vector<const UnitLossPlaySpy::Cue*>{&catch_up.authored},
            "BA-65: only the new post-activation death requests playback, for its owner exactly once");
        catch_up.advance(session, 16, 2);
        expect(catch_up.requests.size() == 1, "BA-65: caught-up presentation does not repeat a delivered loss");
        session.stop();
        const auto hashes = eawr::platform::headless_tick_hashes(session.record(), {}, durability, {}, {});
        expect(hashes && hashes.value() == session.tick_hashes(), "BA-65: loss recovery preserves headless hashes at every worker count");

        auto restart_options = options;
        restart_options.step_driver = {};
        auto restarted = LiveSession::start(setup, {}, durability, {}, {}, restart_options);
        expect(static_cast<bool>(restarted), "BA-65: a fresh session reuses the station identities");
        if (!restarted) continue;
        UnitLossPlaySpy fresh_owner, fresh_other;
        fresh_owner.advance(*restarted.value(), 0, 2);
        expect(fresh_owner.requests.empty(), "BA-65: restart begins without stale loss notifications");
        restarted.value()->advance_to(6);
        expect(restarted.value()->wait_for(6, std::chrono::seconds(30)), "BA-65: restarted station kill completes");
        fresh_owner.advance(*restarted.value(), 6, 2); fresh_other.advance(*restarted.value(), 6, 1);
        expect(fresh_owner.requests == std::vector<const UnitLossPlaySpy::Cue*>{&fresh_owner.authored}
            && fresh_other.requests.empty(), "BA-65: restart neither suppresses nor duplicates a reused station identity's loss");
        restarted.value()->stop();
    }
}

// The content passed as one TacticalContent runs exactly like the same tables passed one by one:
// the live run, its headless replay through either form, and a stepped TacticalSession agree on
// every tick hash, and a table the session refuses is refused the same way.
void test_content_bundle_matches_arguments() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    for (const auto& [id, owner] : {std::pair{1U, 1U}, std::pair{2U, 2U}}) {
        tactical::UnitState station;
        station.entity_id = id;
        station.type_id = 40;
        station.owner = owner;
        station.position = at(id == 1 ? -3000 : 3000, 0, 0);
        setup.units.push_back(station);
    }
    tactical::TacticalContent content;
    content.durability.rules = {decimal("0.2"), decimal("0.4"), decimal("0.33")};
    content.durability.profiles = {{40, units(2400), std::nullopt, false, {}}};
    content.motion = motion_table();
    content.victory.condition = tactical::VictoryCondition::enemy_starbase_destroyed;
    content.victory.starbase_types = {40};
    content.victory.contenders = {1, 2};
    content.victory.humans = {1};
    content.map_box = {units(-6000), units(-4500)};
    auto live = LiveSession::start(setup, content, {.workers = 2, .pacing = LiveSession::Pacing::driven});
    expect(static_cast<bool>(live), "a live session starts from a content bundle");
    if (!live) return;
    auto& session = *live.value();
    session.submit({1, {2}, tactical::DamagePayload{units(3000)}, 3});
    session.advance_to(6);
    expect(session.wait_for(6, std::chrono::seconds(30)), "the bundled session reaches tick 6");
    session.stop();
    const auto replay = session.record();
    const auto bundled = eawr::platform::headless_tick_hashes(replay, content);
    const auto separate = eawr::platform::headless_tick_hashes(replay, content.sensors, content.durability,
        content.motion, content.combat, content.victory, content.fog, content.abilities, content.economy, content.map_box);
    expect(bundled && separate && bundled.value() == separate.value() && bundled.value() == session.tick_hashes(),
        "the bundled and separate headless runs give the live run's hashes");
    auto stepped = tactical::TacticalSession::from_replay(replay, content);
    expect(static_cast<bool>(stepped), "a replay session starts from a content bundle");
    expect(stepped && stepped.value().map_box() == content.map_box,
        "WDF-05: the bundled replay retains the map box");
    if (stepped && bundled) {
        const eawr::sim::InlineExecutor executor;
        std::vector<std::string> hashes;
        while (stepped.value().completed_tick() < replay.final_tick_count) {
            auto tick = stepped.value().step(executor);
            if (!tick) break;
            hashes.push_back(tick.value().state_sha256);
        }
        expect(hashes == bundled.value(), "TacticalSession::from_replay with a bundle steps the same hashes");
    }
    const auto created = tactical::TacticalSession::create(setup, content);
    const auto positional = tactical::TacticalSession::create(setup, content.sensors, content.durability,
        content.motion, content.fog, content.combat, content.victory, content.abilities, content.economy, content.map_box);
    expect(created && positional && created.value().map_box() == content.map_box
        && positional.value().map_box() == content.map_box,
        "WDF-05: bundled and separate creation retain the map box");
    expect(created && positional && created.value().state_sha256() == positional.value().state_sha256(),
        "TacticalSession::create with a bundle starts in the same state");
    auto refused = content;
    refused.victory.contenders = {7};
    const auto bundled_refusal = tactical::TacticalSession::create(setup, refused);
    const auto separate_refusal = tactical::TacticalSession::create(setup, refused.sensors, refused.durability,
        refused.motion, refused.fog, refused.combat, refused.victory, refused.abilities, refused.economy, refused.map_box);
    expect(!bundled_refusal && !separate_refusal && bundled_refusal.error().code == separate_refusal.error().code,
        "a bundle with an unknown contender is refused like the separate tables");
}

// #459 (docs/behaviour/tactical-time-controls.md TP-01 to TP-03, TMC-05, TMC-06) and #453
// (battle-end.md BEP-02): pausing, changing the target rate and halting change only when ticks
// run. A driven run that is paused, given orders while paused, fast-forwarded, slowed and
// halted records a replay whose headless hashes equal its own, and a plain driven run of the
// same commands at the same ticks gives the same hashes. Orders given while paused run at the
// tick after the pause.
void test_time_controls_keep_hashes(const std::filesystem::path& fixtures) {
    const auto parsed = tactical::parse_replay(read_bytes(fixtures / "tactical-motion.eawr-replay"), "tactical-motion");
    if (!parsed) return;
    const auto& setup = parsed.value().setup;
    using namespace std::chrono_literals;
    for (const auto& [rate, milliseconds] : std::array<std::pair<std::uint32_t, int>, 9>{{
             {0, 1000}, {10, 100}, {20, 50}, {30, 33}, {45, 22}, {60, 16}, {120, 8}, {1000, 1}, {1001, 1}}}) {
        expect(LiveSession::tick_interval(rate) == std::chrono::milliseconds(milliseconds),
            "TM-02: the target rate selects its whole millisecond interval");
    }
    auto live = LiveSession::start(setup, {}, {}, motion_table(), {},
        {.workers = 2, .pacing = LiveSession::Pacing::driven, .target_rate = 120});
    expect(static_cast<bool>(live), "a time-controlled session starts");
    if (!live) return;
    auto& session = *live.value();
    std::uint64_t paused_at = 0;
    std::uint64_t halted_at = 0;
    {
        const Reader reader(session);
        session.advance_to(5);
        expect(session.wait_for(5, std::chrono::seconds(10)), "fast forward reaches tick 5");
        session.set_paused(true);
        expect(session.paused(), "the session reports the pause");
        paused_at = session.completed_tick();
        // Orders given while paused wait for the next tick (TM-10).
        session.submit({1, {1}, tactical::MovePayload{at(0, -1500, 0)}, std::nullopt});
        session.submit({2, {2}, tactical::MovePayload{at(-1500, 2500, 0)}, std::nullopt});
        session.advance_to(paused_at + 30);
        expect(!session.wait_for(paused_at + 1, 200ms), "a driven target waits while paused");
        expect(session.completed_tick() == paused_at, "no tick runs while paused");
        expect(session.rejected_orders().empty(), "orders given while paused are accepted");
        // Rate selection is checked above; driven ticks exercise state without elapsed time.
        session.set_target_rate(10);
        session.set_paused(false);
        expect(session.wait_for(paused_at + 30, std::chrono::seconds(10)), "the selected driven ticks complete");
        session.set_target_rate(120);
        expect(session.wait_for(paused_at + 30, std::chrono::seconds(10)), "fast forward runs on after the pause");
        session.set_paused(true);
        session.set_paused(false);
        session.set_target_rate(45);
        halted_at = session.completed_tick() + 12;
        session.halt_at(halted_at);
        session.halt_at(halted_at + 100); // a later limit never raises it
        expect(session.halt_tick() && *session.halt_tick() == halted_at, "the halt keeps the lower limit");
        session.advance_to(halted_at + 100);
        expect(session.wait_for(halted_at, std::chrono::seconds(10)), "the session reaches the halt tick");
        expect(!session.wait_for(halted_at + 1, 300ms), "the session never steps past the halt tick");
        expect(reader.ordered(), "the time-controlled reader sees ordered frames");
    }
    session.stop();
    expect(!session.failure(), "no time-controlled step failed");
    const auto hashes = session.tick_hashes();
    const auto replay = session.record();
    expect(session.completed_tick() == halted_at && replay.final_tick_count == halted_at,
           "the run and its replay end at the halt tick");
    expect(replay.commands.size() == 2, "both orders given while paused are recorded");
    for (const auto& command : replay.commands) {
        expect(command.key.tick == paused_at, "an order given while paused runs at the tick after the pause");
    }
    expect(headless_hashes(replay) == hashes, "the time-controlled run reproduces its hashes headless");
    // The same commands at the same ticks, stepped without any pause or rate change.
    auto plain = LiveSession::start(setup, {}, {}, motion_table(), {},
        {.workers = 1, .pacing = LiveSession::Pacing::driven});
    expect(static_cast<bool>(plain), "the plain session starts");
    if (!plain) return;
    for (const auto& command : replay.commands) plain.value()->submit(order_of(command, true));
    plain.value()->advance_to(halted_at);
    expect(plain.value()->wait_for(halted_at, std::chrono::seconds(60)), "the plain run completes");
    plain.value()->stop();
    expect(plain.value()->tick_hashes() == hashes, "pauses and speed changes leave every tick hash unchanged");

    // Driven pacing holds while paused too, and stops at the halt tick.
    auto driven = LiveSession::start(setup, {}, {}, motion_table(), {},
        {.workers = 2, .pacing = LiveSession::Pacing::driven});
    if (!driven) return;
    driven.value()->set_paused(true);
    driven.value()->advance_to(10);
    expect(!driven.value()->wait_for(1, 200ms), "a paused driven session does not step");
    driven.value()->halt_at(6);
    driven.value()->set_paused(false);
    expect(driven.value()->wait_for(6, std::chrono::seconds(30)), "the driven session resumes");
    expect(!driven.value()->wait_for(7, 200ms), "the driven session stops at its halt tick");
    driven.value()->stop();
    expect(driven.value()->tick_hashes().size() == 6, "six ticks ran");
}

void test_shared_fog_history() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
    setup.units = {{1, 1010, 1, at(0, 0, 0), math::identity_quat(), {}}};
    const std::vector<tactical::SensorProfile> sensors{{1010, units(1)}};
    tactical::DurabilityTable durability;
    durability.rules = {decimal("0.2"), decimal("0.4"), decimal("0.333")};
    durability.profiles.push_back({1010, units(100), {}, false, {}});
    tactical::FogRules fog{units(-256), units(256), units(1), 512, 512, 1, 21};
    for (const auto workers : std::vector<std::size_t>{1, 2, 4, 8,
             eawr::platform::ThreadWorkerAdapter::hardware_worker_count()}) {
        auto started = LiveSession::start(setup, sensors, durability, {}, {},
            {.workers = workers, .pacing = LiveSession::Pacing::driven, .history = 4, .fog_player = 1}, {}, fog);
        expect(static_cast<bool>(started), "shared fog session starts");
        if (!started) continue;
        auto& session = *started.value();
        const auto initial = session.fog_at(0);
        expect(initial && (*initial->values[256])[256] == 255, "tick-zero fog is published as immutable rows");
        session.advance_to(1);
        expect(session.wait_for(1, std::chrono::seconds(20)), "unchanged fog tick completes");
        const auto first = session.fog_at(1);
        expect(initial && first && first->values == initial->values, "live publication shares every unchanged row");
        session.submit({1, {1}, tactical::DamagePayload{units(1000)}, 1});
        session.advance_to(20);
        expect(session.wait_for(20, std::chrono::seconds(20)), "fog regrowth completes");
        const auto latest = session.fog_at(20);
        expect(latest && (*latest->values[256])[256] == 0 && !session.fog_at(0), "new rows regrow as history evicts old ticks");
        expect(initial && (*initial->values[256])[256] == 255, "a retained fog snapshot outlives history and stays immutable");
        session.stop();
    }
}

// WST-42: what the screen draws from. With the fog switched off every published row is lit and nothing is fogged, outside
// the grid included; switched on again, the rows are the grid's own.
void test_story_fog_switch_publishes_lit_rows() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
    setup.units = {{1, 1010, 1, at(0, 0, 0), math::identity_quat(), {}}};
    setup.story = tactical::StoryBattleSetup{};
    const std::vector<tactical::SensorProfile> sensors{{1010, units(1)}};
    tactical::FogRules fog{units(-256), units(256), units(1), 512, 512, 1, 21};
    auto started = LiveSession::start(setup, sensors, {}, {}, {},
        {.workers = 2, .pacing = LiveSession::Pacing::driven, .fog_player = 1}, {}, fog);
    expect(static_cast<bool>(started), "WST-42: the story battle's live session starts");
    if (!started) return;
    auto& session = *started.value();
    const auto published = [&](std::uint64_t tick) {
        session.advance_to(tick);
        expect(session.wait_for(tick, std::chrono::seconds(20)), "WST-42: the tick completes");
        return session.fog_at(tick);
    };
    const auto before = published(1);
    expect(before && !before->revealed_all && (*before->values[0])[0] == 0, "WST-42: a far corner starts fogged");
    session.submit({1, {}, tactical::ScriptStoryPayload{tactical::StoryCommand::fog, 0, true}, {}});
    const auto off = published(3);
    expect(off && off->revealed_all && off->values.size() == 512
            && std::all_of(off->values.begin(), off->values.end(), [](const auto& row) {
                return row->size() == 512 && std::all_of(row->begin(), row->end(), [](auto value) { return value == 255; });
            }),
        "WST-42: with the fog off every published cell is lit");
    const auto later = published(4);
    expect(off && later && later->values == off->values, "WST-42: the lit rows are the same buffers from tick to tick");
    session.submit({1, {}, tactical::ScriptStoryPayload{tactical::StoryCommand::fog, 0, false}, {}});
    const auto on = published(6);
    expect(on && !on->revealed_all && (*on->values[0])[0] == 0, "WST-42: with the fog on again the grid's own rows are published");
    session.stop();
}

void test_start_rejects_worker_counts() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
    expect(!LiveSession::start(setup, {}, {}, {}, {}, {.workers = 0}), "zero workers are refused");
    expect(!LiveSession::start(setup, {}, {}, {}, {}, {.workers = 257}), "more than 256 workers are refused");
    expect(LiveSession::game_worker_count() >= 1, "the game pool has at least one worker");
    auto idle = LiveSession::start(setup, {}, {}, {}, {}, {.workers = 2, .pacing = LiveSession::Pacing::driven});
    expect(static_cast<bool>(idle), "an empty session starts");
    if (idle) {
        expect(!idle.value()->wait_for(1, std::chrono::milliseconds(50)), "driven pacing waits for advance_to");
        idle.value()->stop();
        idle.value()->stop();
        expect(idle.value()->tick_hashes().empty(), "no tick ran");
    }
}

void test_loading_barrier_and_second_session(const std::filesystem::path& fixtures) {
    const auto parsed = tactical::parse_replay(read_bytes(fixtures / "tactical-motion.eawr-replay"), "tactical-motion");
    expect(static_cast<bool>(parsed), "loading-barrier fixture parses");
    if (!parsed) return;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        for (const auto pacing : {LiveSession::Pacing::real_time, LiveSession::Pacing::driven}) {
            std::atomic<unsigned> taken{};
            auto live = LiveSession::start(parsed.value().setup, {}, {}, motion_table(), {},
                {.workers = workers, .pacing = pacing, .target_rate = 1000,
                 .command_source = [&taken](std::uint64_t) {
                     ++taken;
                     return std::vector<tactical::PlayerCommand>{};
                 }, .initially_paused = true});
            expect(static_cast<bool>(live), "a loading session starts");
            if (!live) continue;
            expect(live.value()->paused(), "the barrier is installed before start returns");
            expect(live.value()->frame().latest->completed_tick() == 0, "loading publishes tick zero");
            live.value()->advance_to(2);
            expect(!live.value()->wait_for(1, std::chrono::milliseconds(50)), "neither pacing admits a tick before Begin");
            expect(taken == 0, "loading does not consume commands or service scripts");
            // An order left at the barrier must not survive a teardown/recreation.
            live.value()->submit({1, {1}, tactical::MovePayload{at(0, -1500, 0)}, std::nullopt});
            live.value()->stop();
            expect(live.value()->tick_hashes().empty(), "teardown before Begin has no tick hashes");
            live.value().reset();

            auto second = LiveSession::start(parsed.value().setup, {}, {}, motion_table(), {},
                {.workers = workers, .pacing = LiveSession::Pacing::driven, .initially_paused = true});
            expect(static_cast<bool>(second), "the second battle starts fresh");
            if (!second) continue;
            expect(second.value()->completed_tick() == 0 && second.value()->rejected_orders().empty(),
                "the second battle has no previous ticks or diagnostics");
            second.value()->advance_to(2);
            second.value()->set_paused(false);
            expect(second.value()->wait_for(2, std::chrono::seconds(10)), "Begin releases the second battle's gate");
            second.value()->stop();
            const auto replay = second.value()->record();
            expect(replay.commands.empty(), "the abandoned battle's command queue does not leak into the second replay");
            expect(second.value()->tick_hashes() == headless_hashes(replay),
                "Begin and recreation preserve deterministic headless hashes for every worker count");
        }
    }
}

void test_quit_publication_halts_the_live_thread() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    tactical::VictoryRules rules;
    rules.condition = tactical::VictoryCondition::enemy_starbase_destroyed;
    rules.contenders = {1, 2};
    rules.humans = {1};
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        for (const auto pacing : {LiveSession::Pacing::real_time, LiveSession::Pacing::driven}) {
            auto started = LiveSession::start(setup, {}, {}, {}, {},
                {.workers = workers, .pacing = pacing, .target_rate = 1000,
                 .command_source = [](const std::uint64_t next_tick) {
                     return next_tick == 0 ? std::vector<tactical::PlayerCommand>{{{0, 1, 0}, {}, tactical::QuitPayload{}}}
                         : std::vector<tactical::PlayerCommand>{};
                 }, .initially_paused = true}, rules);
            expect(static_cast<bool>(started), "paused departure bridge starts");
            if (!started) continue;
            auto& live = *started.value();
            live.advance_to(100);
            expect(!live.wait_for(1, std::chrono::milliseconds(20)), "paused departure waits for its scheduled tick");
            live.set_paused(false);
            expect(live.wait_for(1, std::chrono::seconds(10)), "departure snapshot is published");
            expect(!live.wait_for(2, std::chrono::milliseconds(20)) && live.completed_tick() == 1
                && live.halt_tick() == 1, "quit publication halts the sim thread before a second tick, regardless of render delay");
            const auto snapshot = live.frame().latest;
            expect(snapshot->outcome() && snapshot->outcome()->winner == 2
                && snapshot->quits().size() == 1 && snapshot->quits()[0].player == 1,
                "the halted snapshot carries the enemy result and durable quit status");
            live.stop();
            auto headless = tactical::TacticalSession::from_replay(live.record(), {}, {}, {}, {}, {}, rules);
            const eawr::sim::InlineExecutor executor;
            expect(headless && headless.value().step(executor)
                && live.tick_hashes().size() == 1 && live.tick_hashes()[0] == headless.value().state_sha256(),
                "a recorded intentional departure reproduces its authoritative hash headless");
            auto second = LiveSession::start(setup, {}, {}, {}, {},
                {.workers = workers, .pacing = LiveSession::Pacing::driven}, rules);
            expect(static_cast<bool>(second), "fresh post-quit bridge starts");
            if (!second) continue;
            second.value()->advance_to(2);
            expect(second.value()->wait_for(2, std::chrono::seconds(10))
                && second.value()->frame().latest->quits().empty() && !second.value()->halt_tick(),
                "a second battle inherits neither quit status nor the departure halt");
            second.value()->stop();
        }
    }
}

void test_realtime_driver_services_between_ticks() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    std::atomic<unsigned> held{}, advanced{};
    std::atomic<bool> serviced_at_zero{};
    LiveSession::Options options; options.target_rate = 10;
    options.step_driver = [&](eawr::platform::LiveStepContext& context,
        std::span<const tactical::PlayerCommand>, std::uint64_t) {
        using Result = eawr::core::Result<bool>;
        if (!context.advance_allowed) {
            ++held;
            if (context.completed_tick() == 0) serviced_at_zero = true;
            return Result::success(false);
        }
        ++advanced;
        auto tick = context.step();
        return tick ? Result::success(true) : Result::failure(tick.error());
    };
    auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
    expect(static_cast<bool>(live), "realtime service fixture starts");
    if (!live) return;
    expect(live.value()->wait_for(2, std::chrono::seconds(3)), "healthy driver advances at simulation deadlines");
    live.value()->stop();
    expect(serviced_at_zero && held.load() > advanced.load(), "transport service runs before the first tick and between healthy ticks");
    expect(advanced.load() == live.value()->frame().latest->completed_tick(), "service-only calls never advance simulation");
}

void test_driver_digest_reuses_completed_world() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto reference = tactical::TacticalSession::create(setup);
        expect(static_cast<bool>(reference), "LAN digest reference starts");
        if (!reference) continue;
        const eawr::sim::InlineExecutor executor;
        const auto framed = [](const std::string& world_hash) {
            return eawr::sim::sha256_hex({reinterpret_cast<const std::uint8_t*>(world_hash.data()), world_hash.size()});
        };
        std::vector<std::string> expected{framed(reference.value().state_sha256())};
        for (unsigned tick = 0; tick < 64; ++tick) {
            auto stepped = reference.value().step(executor);
            expect(static_cast<bool>(stepped), "LAN reference advances");
            if (stepped) expected.push_back(framed(stepped.value().state_hash.get()));
        }
        std::vector<std::string> actual;
        LiveSession::Options options;
        options.workers = workers;
        options.pacing = LiveSession::Pacing::driven;
        options.step_driver = [&](eawr::platform::LiveStepContext& context,
            std::span<const tactical::PlayerCommand>, std::uint64_t) {
            if (context.completed_tick() == 0) actual.push_back(context.state_hash());
            auto stepped = context.step();
            if (!stepped) return eawr::core::Result<bool>::failure(stepped.error());
            const auto digest = context.state_hash();
            expect(digest == context.state_hash(), "repeated LAN reads resolve the same completed tick");
            expect_exchange_reuses_encoding(context, std::to_string(workers) + " workers");
            actual.push_back(digest);
            return eawr::core::Result<bool>::success(true);
        };
        auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
        expect(static_cast<bool>(live), "LAN digest live session starts");
        if (!live) continue;
        live.value()->advance_to(64);
        expect(live.value()->wait_for(64, std::chrono::seconds(10)), "LAN digest ticks complete");
        live.value()->stop();
        expect(actual == expected, "initial and every completed LAN digest retain exact framing on 1/2/4/8");
    }
}

// #6497: the script part of a driver's digest is encoded on the step's workers and stays the same for every worker count.
void test_driver_digest_encodes_scripts_on_the_workers() {
    namespace auth = eawr::script::authoritative;
    using Scripted = eawr::core::Result<auth::ScriptedTacticalSession>;
    constexpr std::uint64_t ticks = 6;
    const auto wrap = [](tactical::TacticalSession world) -> Scripted {
        auth::ModuleManifest manifest;
        if (auto added = manifest.add("Count.lua", "seen = {} function Main() local n = 0 while true do n = n + 1 "
                "seen[n] = n * 3 coroutine.yield(true) end end Create_Thread('Main')"); !added) return Scripted::failure(added.error());
        auto scheduler = auth::ScriptScheduler::create({}, std::move(manifest));
        if (!scheduler) return Scripted::failure(scheduler.error());
        for (std::uint64_t id = 1; id <= 8; ++id)
            if (auto made = scheduler.value().create_instance(id, "Count.lua"); !made) return Scripted::failure(made.error());
        return auth::ScriptedTacticalSession::create(std::move(world), std::move(scheduler).value());
    };
    tactical::TacticalSetup setup; setup.players = {{1, 0, 1, tactical::player_flag_commandable}};

    auto world = tactical::TacticalSession::create(setup);
    auto reference = world ? wrap(std::move(world).value()) : Scripted::failure(world.error());
    expect(bool(reference), "scripted digest reference starts"); if (!reference) return;
    const auto digest = [&] {
        const auto bytes = reference.value().world().state_sha256() + reference.value().script_state_hash().value();
        return eawr::sim::sha256_hex({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
    };
    const eawr::sim::InlineExecutor executor;
    std::vector<std::string> expected{digest()};
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        expect(bool(reference.value().step(executor)), "scripted digest reference advances");
        expected.push_back(digest());
    }

    auto scripts = std::make_shared<eawr::platform::LiveScripts>();
    scripts->wrap = wrap;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        std::vector<std::string> actual;
        LiveSession::Options options;
        options.workers = workers; options.pacing = LiveSession::Pacing::driven; options.scripts = scripts;
        options.measure_phases = true;
        options.step_driver = [&](eawr::platform::LiveStepContext& context, std::span<const tactical::PlayerCommand>, std::uint64_t) {
            using Result = eawr::core::Result<bool>;
            if (context.completed_tick() == 0) actual.push_back(context.state_hash());
            if (auto stepped = context.step(); !stepped) return Result::failure(stepped.error());
            actual.push_back(context.state_hash());
            return Result::success(true);
        };
        auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
        expect(bool(live), "scripted digest session starts"); if (!live) continue;
        live.value()->advance_to(ticks);
        expect(live.value()->wait_for(ticks, std::chrono::seconds(30)), "scripted digest ticks complete");
        live.value()->stop();
        expect(actual == expected, "the scripted digest equals the inline one on 1/2/4/8");
        const auto costs = live.value()->tick_costs_after(0);
        const bool on_workers = costs.size() == ticks && std::all_of(costs.begin(), costs.end(), [](const auto& cost) {
            return std::any_of(cost.phases.begin(), cost.phases.end(), [](const auto& phase) { return phase.name == "worker.script-save"; });
        });
        expect(on_workers == (workers > 1), "a digest encodes the scripts in a worker phase when there are workers");
    }
}

void test_abandoned_staging_releases_live_callbacks() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    auto callback_owner = std::make_shared<int>(1);
    const std::weak_ptr<int> observer = callback_owner;
    std::shared_ptr<eawr::platform::LiveStepContext> abandoned;
    LiveSession::Options options; options.pacing = LiveSession::Pacing::driven;
    options.step_driver = [&, callback_owner](eawr::platform::LiveStepContext& context,
        std::span<const tactical::PlayerCommand>, std::uint64_t) {
        using Result = eawr::core::Result<bool>;
        if (context.completed_tick() == 1) {
            expect(*callback_owner == 1, "original admission callback is live");
            auto built = context.rebuild(); if (!built) return Result::failure(built.error());
            abandoned = std::move(built).value();
        }
        auto stepped = context.step();
        return stepped ? Result::success(true) : Result::failure(stepped.error());
    };
    auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
    expect(static_cast<bool>(live), "abandoned recovery fixture starts"); if (!live) return;
    live.value()->advance_to(2);
    expect(live.value()->wait_for(2, std::chrono::seconds(10)), "abandoned staging fixture completes");
    live.value()->stop(); live.value().reset(); options.step_driver = {}; callback_owner.reset();
    expect(abandoned && observer.expired(), "failed staging cannot retain a live controller through its callbacks");
    abandoned.reset();
}

void test_recovery_staging_and_publication() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    tactical::TacticalContent content;
    content.combat.profiles.resize(1);
    auto& profile = content.combat.profiles.front();
    profile.type_id = 1011;
    profile.collision = tactical::CollisionBox{at(-2, -2, -2), at(2, 2, 2)};
    profile.mesh_bounds = profile.collision;
    profile.meshes = {tactical::collision_mesh({{at(0, -1, -1), at(0, 1, -1), at(0, 0, 1)}},
        tactical::no_hardpoint, tactical::no_hardpoint, false)};
    const auto geometry_bytes = profile.meshes[0].triangles.capacity() * sizeof(tactical::CollisionTriangle)
        + profile.meshes[0].nodes.capacity() * sizeof(tactical::CollisionNode);
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const auto caller = std::this_thread::get_id();
        bool replaced{};
        LiveSession::Options options; options.workers = workers; options.pacing = LiveSession::Pacing::driven;
        options.step_driver = [&](eawr::platform::LiveStepContext& context, std::span<const tactical::PlayerCommand>, std::uint64_t) {
            using Result = eawr::core::Result<bool>;
            if (context.completed_tick() == 8 && !replaced) {
                expect(std::this_thread::get_id() != caller, "recovery factory runs off the presentation caller");
                auto staged = context.rebuild(); if (!staged) return Result::failure(staged.error());
                expect(staged.value()->completed_tick() == 0, "recovery rebuild begins at tick zero");
                while (staged.value()->completed_tick() < 8) {
                    auto stepped = staged.value()->step(); if (!stepped) return Result::failure(stepped.error());
                }
                expect(context.completed_tick() == 8 && context.state_hash() == staged.value()->state_hash(),
                    "headless staging keeps live state unchanged and reproduces its hash");
                auto activated = staged.value()->activate(); if (!activated) return Result::failure(activated.error());
                replaced = true;
            }
            auto stepped = context.step();
            return stepped ? Result::success(true) : Result::failure(stepped.error());
        };
        auto live = LiveSession::start(setup, content, options);
        expect(static_cast<bool>(live), "recovery publication fixture starts"); if (!live) continue;
        const auto shares_source = [&] {
            auto inventory = live.value()->memory_capacity();
            inventory.collision_buffer(profile.meshes[0].triangles);
            inventory.collision_buffer(profile.meshes[0].nodes);
            return inventory.physical_collision_bytes() == geometry_bytes;
        };
        expect(shares_source(), "DG-36: live world built from initializer shares source collision buffers");
        live.value()->advance_to(16);
        expect(live.value()->wait_for(16, std::chrono::seconds(10)), "replaced live world resumes on its owner");
        live.value()->stop();
        expect(shares_source(), "DG-36: activated recovery world shares the original content buffers");
        expect(replaced && live.value()->tick_hashes().size() == 16 && live.value()->frame().latest->completed_tick() == 16,
            "recovery swaps controller references and retains one hash per completed tick");
        const auto expected = eawr::platform::headless_tick_hashes(live.value()->record(), content);
        expect(expected && expected.value() == live.value()->tick_hashes(), "recovery is deterministic at each worker count");
        expect(live.value()->events_after(0, 16).ticks.empty(), "headless catch-up does not emit presentation events");
    }
}

void test_recovery_refuses_concurrent_orders_on_both_peers() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        std::mutex gate_mutex;
        std::condition_variable gate;
        unsigned staging{};
        bool release{};
        std::array<std::unique_ptr<eawr::platform::StandaloneTacticalFeed>, 2> peers;
        std::array<bool, 2> replaced{};
        for (std::size_t peer = 0; peer < peers.size(); ++peer) {
            LiveSession::Options options; options.workers = workers; options.pacing = LiveSession::Pacing::driven;
            options.step_driver = [&, peer](eawr::platform::LiveStepContext& context,
                std::span<const tactical::PlayerCommand> commands, std::uint64_t) {
                using Result = eawr::core::Result<bool>;
                if (context.completed_tick() == 8 && !replaced[peer]) {
                    auto staged = context.rebuild(); if (!staged) return Result::failure(staged.error());
                    auto step = staged.value()->step(); if (!step) return Result::failure(step.error());
                    { std::unique_lock lock(gate_mutex); ++staging; gate.notify_all();
                      if (!gate.wait_for(lock, std::chrono::seconds(10), [&] { return release; }))
                          throw std::runtime_error("recovery order test release deadline"); }
                    while (staged.value()->completed_tick() < 8) {
                        step = staged.value()->step(); if (!step) return Result::failure(step.error());
                    }
                    auto activated = staged.value()->activate(); if (!activated) return Result::failure(activated.error());
                    replaced[peer] = true;
                }
                auto installed = context.install(commands); if (!installed) return Result::failure(installed.error());
                auto step = context.step(); return step ? Result::success(true) : Result::failure(step.error());
            };
            auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
            expect(static_cast<bool>(live), "paired order-recovery fixture starts");
            if (!live) return;
            peers[peer] = std::make_unique<eawr::platform::StandaloneTacticalFeed>(std::move(live).value());
            expect(static_cast<bool>(peers[peer]->try_submit({1, {}, tactical::RevealAllPayload{1}, 10})),
                "future order accepted before staging");
            peers[peer]->advance_to(16);
        }
        bool ready{};
        { std::unique_lock lock(gate_mutex); ready = gate.wait_for(lock, std::chrono::seconds(10), [&] { return staging == 2; }); }
        expect(ready, "both peers reached catch-up before presentation submits");
        if (ready) for (auto& peer : peers) {
            const auto submitted = peer->try_submit({1, {}, tactical::RevealAllPayload{1}, 12});
            expect(!submitted && submitted.error().code == "EAWR-PLATFORM-0600"
                && peer->submission_notice() && peer->rejected_orders().size() == 1,
                "both peers explicitly refuse the catch-up order with the HUD diagnostic");
        }
        { const std::lock_guard lock(gate_mutex); release = true; } gate.notify_all();
        for (auto& peer : peers) {
            expect(peer->wait_for(16, std::chrono::seconds(10)), "recovery resumes after order refusal");
            peer->stop();
            const auto record = peer->record();
            expect(record.commands.size() == 1 && record.commands[0].key.tick == 10,
                "pre-staging future order survives and refused catch-up order never executes");
        }
        expect(peers[0]->record() == peers[1]->record() && peers[0]->tick_hashes() == peers[1]->tick_hashes(),
            "catch-up submission has the same fate and hashes on both peers at every worker count");
    }
}

void test_scripted_recovery_keeps_sealed_publication_input() {
    namespace auth = eawr::script::authoritative;
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    auto scripts = std::make_shared<eawr::platform::LiveScripts>();
    scripts->wrap = [](tactical::TacticalSession world) {
        auth::SessionConfig config; config.seed = 42; config.tick_duration = {1, 30};
        auto scheduler = auth::ScriptScheduler::create(config, {});
        if (!scheduler) return eawr::core::Result<auth::ScriptedTacticalSession>::failure(scheduler.error());
        return auth::ScriptedTacticalSession::create(std::move(world), std::move(scheduler).value());
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        bool replaced{};
        LiveSession::Options options; options.workers = workers; options.pacing = LiveSession::Pacing::driven; options.scripts = scripts;
        options.step_driver = [&](eawr::platform::LiveStepContext& context, std::span<const tactical::PlayerCommand>, std::uint64_t) {
            using Result = eawr::core::Result<bool>;
            if (context.completed_tick() == 2 && !replaced) {
                auto staged = context.rebuild(); if (!staged) return Result::failure(staged.error());
                while (staged.value()->completed_tick() < 2) {
                    auto stepped = staged.value()->step(); if (!stepped) return Result::failure(stepped.error());
                }
                // Core can install the next agreed tick in the publication pump.
                const tactical::PlayerCommand sealed{{2, 1, 0}, {}, tactical::RevealAllPayload{1}};
                auto installed = staged.value()->install(std::span(&sealed, 1)); if (!installed) return Result::failure(installed.error());
                auto activated = staged.value()->activate(); if (!activated) return Result::failure(activated.error());
                replaced = true;
            }
            auto stepped = context.step();
            return stepped ? Result::success(true) : Result::failure(stepped.error());
        };
        auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
        expect(static_cast<bool>(live), "scripted recovery fixture starts"); if (!live) continue;
        live.value()->advance_to(4);
        expect(live.value()->wait_for(4, std::chrono::seconds(10)), "scripted publication resumes normal stepping");
        live.value()->stop();
        const auto replay = live.value()->record();
        expect(replaced && replay.commands.size() == 1 && replay.commands[0].key.tick == 2
            && std::holds_alternative<tactical::RevealAllPayload>(replay.commands[0].payload),
            "publication retains the next sealed scripted input exactly once");
        const auto expected = eawr::platform::headless_tick_hashes(replay, {}, {}, {}, {});
        expect(expected && expected.value() == live.value()->tick_hashes(), "scripted publication retains deterministic world hashes");
    }
}

// sim::StateHashPolicy::on_demand: a step skips the canonical encode and the hash, and nothing else
// changes. The current state's hash is still available on request and equals the golden hash, the
// policy can be switched back between steps, and the live session keeps every hash that lockstep needs.
void test_on_demand_state_hash_policy(const std::filesystem::path& fixtures) {
    const auto parsed = tactical::parse_replay(read_bytes(fixtures / "tactical-motion.eawr-replay"), "tactical-motion");
    expect(static_cast<bool>(parsed), "the on-demand fixture parses");
    if (!parsed) return;
    const auto& replay = parsed.value();
    const auto golden = read_hashes(fixtures / "tactical-motion.hashes.csv");
    expect(golden.size() == replay.final_tick_count && golden.size() > 12, "the on-demand fixture has golden hashes");
    if (golden.size() != replay.final_tick_count || golden.size() <= 12) return;

    {
        // The session alone: skipped ticks carry no hash, the state on request is the golden one.
        auto session = tactical::TacticalSession::from_replay(replay, {}, {}, motion_table());
        expect(static_cast<bool>(session), "the on-demand session builds");
        if (!session) return;
        auto& world = session.value();
        expect(world.state_hash_policy() == eawr::sim::StateHashPolicy::always, "hashing every tick is the default");
        const eawr::sim::InlineExecutor executor;
        world.set_state_hash_policy(eawr::sim::StateHashPolicy::on_demand);
        bool empty = true;
        bool matches = true;
        while (world.completed_tick() < 8) {
            auto tick = world.step(executor);
            if (!tick) break;
            empty = empty && tick.value().state_sha256.empty() && tick.value().state_hash.get().empty();
            matches = matches && world.state_sha256() == golden[world.completed_tick() - 1];
        }
        expect(empty, "an on-demand step leaves the tick hash empty");
        expect(matches, "the on-demand current-state hash equals the golden hash of that tick");
        world.set_state_hash_policy(eawr::sim::StateHashPolicy::always);
        bool resumed = true;
        while (world.completed_tick() < replay.final_tick_count) {
            auto tick = world.step(executor);
            if (!tick) break;
            resumed = resumed && tick.value().state_sha256 == golden[world.completed_tick() - 1]
                && tick.value().state_hash.get() == tick.value().state_sha256;
        }
        expect(resumed && world.completed_tick() == replay.final_tick_count,
               "switching back to always gives the golden hash of every later tick, after skipped ticks");
    }

    for (const std::size_t workers : eawr::platform::determinism_worker_counts()) {
        const std::string label = "on demand, " + std::to_string(workers) + " workers: ";
        LiveSession::Options options{.workers = workers, .pacing = LiveSession::Pacing::driven, .history = 8,
                                     .state_hash_policy = eawr::sim::StateHashPolicy::on_demand};
        auto live = LiveSession::start(replay.setup, {}, {}, motion_table(), {}, options);
        expect(static_cast<bool>(live), label + "the live session starts");
        if (!live) continue;
        auto& session = *live.value();
        for (const auto& command : replay.commands) session.submit(order_of(command, true));
        session.advance_to(10);
        expect(session.wait_for(10, std::chrono::seconds(60)), label + "the first slice completes");
        session.require_tick_hashes();
        session.advance_to(replay.final_tick_count);
        expect(session.wait_for(replay.final_tick_count, std::chrono::seconds(60)), label + "the run completes");
        session.stop();
        expect(!session.failure(), label + "no step failed");
        const auto hashes = session.tick_hashes();
        bool skipped = hashes.size() == golden.size();
        for (std::size_t tick = 0; skipped && tick < 10; ++tick) skipped = hashes[tick].empty();
        expect(skipped, label + "the ticks before the request have no hash");
        expect(hashes.size() == golden.size() && std::equal(hashes.begin() + 10, hashes.end(), golden.begin() + 10),
               label + "the ticks after require_tick_hashes() have the golden hashes");
        const auto recorded = tactical::write_replay(session.record());
        const auto encoded = tactical::write_replay(replay);
        expect(recorded && encoded && recorded.value() == encoded.value(), label + "the replay is the fixture");
    }

    {
        // Never asked: every tick skips, the last one is hashed from the final state.
        LiveSession::Options options{.workers = 2, .pacing = LiveSession::Pacing::driven, .history = 8,
                                     .state_hash_policy = eawr::sim::StateHashPolicy::on_demand};
        auto live = LiveSession::start(replay.setup, {}, {}, motion_table(), {}, options);
        expect(static_cast<bool>(live), "the never-asked live session starts");
        if (!live) return;
        auto& session = *live.value();
        for (const auto& command : replay.commands) session.submit(order_of(command, true));
        session.advance_to(replay.final_tick_count);
        expect(session.wait_for(replay.final_tick_count, std::chrono::seconds(60)), "the never-asked run completes");
        session.stop();
        const auto hashes = session.tick_hashes();
        bool skipped = hashes.size() == golden.size();
        for (std::size_t tick = 0; skipped && tick + 1 < hashes.size(); ++tick) skipped = hashes[tick].empty();
        expect(skipped && hashes.back() == golden.back(), "only the final tick is hashed, from the final state");
    }

    {
        // A lockstep driver reads every tick's hash: on_demand is overridden there.
        LiveSession::Options options{.workers = 2, .pacing = LiveSession::Pacing::driven,
                                     .state_hash_policy = eawr::sim::StateHashPolicy::on_demand};
        options.step_driver = [](eawr::platform::LiveStepContext& context, std::span<const tactical::PlayerCommand>,
                                 std::uint64_t) {
            using Result = eawr::core::Result<bool>;
            auto stepped = context.step();
            return stepped ? Result::success(true) : Result::failure(stepped.error());
        };
        auto live = LiveSession::start(replay.setup, {}, {}, motion_table(), {}, options);
        expect(static_cast<bool>(live), "the driven-by-lockstep session starts");
        if (!live) return;
        auto& session = *live.value();
        session.advance_to(6);
        expect(session.wait_for(6, std::chrono::seconds(60)), "the step-driver run completes");
        session.stop();
        const auto hashes = session.tick_hashes();
        const auto expected = eawr::platform::headless_tick_hashes(session.record(), {}, {}, motion_table(), {});
        expect(expected && hashes.size() == 6 && hashes == expected.value(),
               "a step driver gets every tick's hash whatever the options ask");
    }
}

// The scripted session keeps its world hashing unless the authoritative hash is off, as the live session sets it.
void test_sound_queue_preserves_other_calls() {
    namespace auth = eawr::script::authoritative;
    auto scripts = std::make_shared<eawr::platform::LiveScripts>();
    scripts->wrap = [](tactical::TacticalSession world) -> eawr::core::Result<auth::ScriptedTacticalSession> {
        using Result = eawr::core::Result<auth::ScriptedTacticalSession>;
        auth::ModuleManifest manifest;
        if (auto added = manifest.add("Sound.lua", "function Main() Emit('Other') for i=1,300 do Emit('Play_SFX_Event') end coroutine.yield(true) end Create_Thread('Main')"); !added)
            return Result::failure(added.error());
        auto scheduler = auth::ScriptScheduler::create({}, std::move(manifest));
        if (!scheduler) return Result::failure(scheduler.error());
        if (auto bound = scheduler.value().register_binding("Emit", [](auth::BindingContext& context, const auth::ValueList& words) {
            context.issue_presentation("foc.presentation_call", words);
            return eawr::core::Result<auth::ValueList>::success({});
        }); !bound) return Result::failure(bound.error());
        if (auto made = scheduler.value().create_instance(1, "Sound.lua"); !made) return Result::failure(made.error());
        auto battle = auth::ScriptedTacticalSession::create(std::move(world), std::move(scheduler).value());
        if (!battle) return battle;
        if (auto registered = battle.value().register_presentation_verb("foc.presentation_call"); !registered)
            return Result::failure(registered.error());
        return battle;
    };
    tactical::TacticalSetup setup; setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    LiveSession::Options options; options.pacing = LiveSession::Pacing::driven; options.scripts = scripts;
    auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
    expect(bool(live), "presentation queue fixture starts"); if (!live) return;
    live.value()->advance_to(1);
    expect(live.value()->wait_for(1, std::chrono::seconds(10)), "presentation queue fixture advances");
    const auto sounds = live.value()->take_audio_calls();
    const auto other = live.value()->take_presentation_calls();
    expect(sounds.size() == 255 && other.size() == 1 && other.front().name == "Other",
        "sound overflow preserves unrelated queued calls");
    live.value()->stop();
}

// The degradation summary of a skirmish: a script fault the battle's scripts ran into is a row, once, however many ticks
// the battle steps.
void test_script_faults_reach_the_ledger() {
    namespace auth = eawr::script::authoritative;
    namespace deg = eawr::core::degradation;
    auto scripts = std::make_shared<eawr::platform::LiveScripts>();
    scripts->wrap = [](tactical::TacticalSession world) -> eawr::core::Result<auth::ScriptedTacticalSession> {
        using Result = eawr::core::Result<auth::ScriptedTacticalSession>;
        auth::ModuleManifest manifest;
        if (auto added = manifest.add("Broken.lua", "function Main() error('broken plan') end Create_Thread('Main')"); !added)
            return Result::failure(added.error());
        auto scheduler = auth::ScriptScheduler::create({}, std::move(manifest));
        if (!scheduler) return Result::failure(scheduler.error());
        if (auto made = scheduler.value().create_instance(1, "Broken.lua"); !made) return Result::failure(made.error());
        return auth::ScriptedTacticalSession::create(std::move(world), std::move(scheduler).value());
    };
    tactical::TacticalSetup setup; setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    LiveSession::Options options; options.pacing = LiveSession::Pacing::driven; options.scripts = scripts;
    deg::reset_for_tests();
    auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
    expect(bool(live), "script fault fixture starts"); if (!live) return;
    live.value()->advance_to(3);
    expect(live.value()->wait_for(3, std::chrono::seconds(10)), "script fault fixture advances");
    live.value()->stop();
    const auto snapshot = deg::snapshot();
    expect(snapshot.items() == 1 && !snapshot.classes.empty() && snapshot.classes.front().code.starts_with("EAWR-SCRIPT-"),
        "a skirmish script fault is one degradation summary item");
    deg::reset_for_tests();
}

// #10095: the viewer takes the general calls first, every frame, and the sounds after them (when its battle audio exists). A
// sound of the same tick as a blip and a highlight stays queued for that second take, in script order, and is given out once.
void test_general_take_leaves_sounds_for_audio() {
    namespace auth = eawr::script::authoritative;
    auto scripts = std::make_shared<eawr::platform::LiveScripts>();
    scripts->wrap = [](tactical::TacticalSession world) -> eawr::core::Result<auth::ScriptedTacticalSession> {
        using Result = eawr::core::Result<auth::ScriptedTacticalSession>;
        auth::ModuleManifest manifest;
        if (auto added = manifest.add("Mixed.lua", "function Main() Emit('Add_Radar_Blip') Emit('Play_SFX_Event', 'First') "
                "Emit('Highlight') Emit('Stop_SFX_Event', 'First') Emit('Play_Music', 'Theme') Emit('Play_SFX_Event', 'Second') "
                "Emit('SFXManager.Allow_HUD_VO', '0') Emit('Stop_All_Music') coroutine.yield(true) end Create_Thread('Main')"); !added)
            return Result::failure(added.error());
        auto scheduler = auth::ScriptScheduler::create({}, std::move(manifest));
        if (!scheduler) return Result::failure(scheduler.error());
        if (auto bound = scheduler.value().register_binding("Emit", [](auth::BindingContext& context, const auth::ValueList& words) {
            context.issue_presentation("foc.presentation_call", words);
            return eawr::core::Result<auth::ValueList>::success({});
        }); !bound) return Result::failure(bound.error());
        if (auto made = scheduler.value().create_instance(1, "Mixed.lua"); !made) return Result::failure(made.error());
        auto battle = auth::ScriptedTacticalSession::create(std::move(world), std::move(scheduler).value());
        if (!battle) return battle;
        if (auto registered = battle.value().register_presentation_verb("foc.presentation_call"); !registered)
            return Result::failure(registered.error());
        return battle;
    };
    tactical::TacticalSetup setup; setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    LiveSession::Options options; options.pacing = LiveSession::Pacing::driven; options.scripts = scripts;
    auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
    expect(bool(live), "mixed presentation fixture starts"); if (!live) return;
    live.value()->advance_to(1);
    expect(live.value()->wait_for(1, std::chrono::seconds(10)), "mixed presentation fixture advances");
    const auto general = live.value()->take_presentation_calls();
    const auto again = live.value()->take_presentation_calls(); // a later frame whose battle audio is not there yet
    const auto sounds = live.value()->take_audio_calls();
    const auto resounds = live.value()->take_audio_calls();
    live.value()->stop();
    expect(general.size() == 2 && general[0].name == "Add_Radar_Blip" && general[1].name == "Highlight" && again.empty(),
        "the general take gives the blip and the highlight once, without the sounds");
    const std::vector<std::string> expected{"Play_SFX_Event", "Stop_SFX_Event", "Play_Music", "Play_SFX_Event",
        "SFXManager.Allow_HUD_VO", "Stop_All_Music"};
    std::vector<std::string> names;
    for (const auto& call : sounds) names.push_back(call.name);
    expect(names == expected && sounds[3].arguments == std::vector<std::string>{"Second"} && resounds.empty(),
        "the sound, stop and music calls of the same tick reach the audio take once, in script order");
}

// OPC-13, TSC-04: Point_Camera_At reaches the viewer in the story camera queue, in script order within a tick and across ticks, so
// `Start_Cinematic_Camera(); Transition_To_Tactical_Camera(5); Point_Camera_At(B)` hands back before the camera moves to B.
void test_point_camera_keeps_story_camera_order() {
    namespace auth = eawr::script::authoritative;
    using Kind = auth::StoryRequestKind;
    const std::string one = std::to_string(eawr::sim::math::Fixed::scale), two = std::to_string(2 * eawr::sim::math::Fixed::scale);
    auto scripts = std::make_shared<eawr::platform::LiveScripts>();
    scripts->wrap = [one, two](tactical::TacticalSession world) -> eawr::core::Result<auth::ScriptedTacticalSession> {
        using Result = eawr::core::Result<auth::ScriptedTacticalSession>;
        auth::ModuleManifest manifest;
        const std::string source = "function Main() Call('Stop_All_Music') Story('start', '1') Call('Play_Music', 'Theme') Story('tactical', '5') Call('Point_Camera_At', '" + one
            + "', '0', '0', '-') coroutine.yield(true) Call('Point_Camera_At', '" + two + "', '0', '0', '-') Story('end') "
              "Band('in', '1.5') Story('mode', 'start') Band('in', '0') Story('mode', 'end') Band('in', '2') Band('out', '-1') Call('Other') "
              "coroutine.yield(true) end Create_Thread('Main')";
        if (auto added = manifest.add("Camera.lua", source); !added) return Result::failure(added.error());
        auto scheduler = auth::ScriptScheduler::create({}, std::move(manifest));
        if (!scheduler) return Result::failure(scheduler.error());
        if (auto bound = scheduler.value().register_binding("Story", [](auth::BindingContext& context, const auth::ValueList& words) {
            context.issue_command(std::string(auth::verb_story_camera), words); // as the story bindings stage them
            return eawr::core::Result<auth::ValueList>::success({});
        }); !bound) return Result::failure(bound.error());
        if (auto bound = scheduler.value().register_binding("Call", [](auth::BindingContext& context, const auth::ValueList& words) {
            context.issue_presentation(std::string(eawr::script::foc::verb_presentation_call), words); // as stage_call does
            return eawr::core::Result<auth::ValueList>::success({});
        }); !bound) return Result::failure(bound.error());
        if (auto bound = scheduler.value().register_binding("Band", [](auth::BindingContext& context, const auth::ValueList& words) {
            context.issue_command(std::string(auth::verb_tactical_letter_box), words); // as the letterbox binding stages it
            return eawr::core::Result<auth::ValueList>::success({});
        }); !bound) return Result::failure(bound.error());
        if (auto made = scheduler.value().create_instance(1, "Camera.lua"); !made) return Result::failure(made.error());
        auto battle = auth::ScriptedTacticalSession::create(std::move(world), std::move(scheduler).value());
        if (!battle) return battle;
        for (const auto verb : {auth::verb_story_camera, auth::verb_tactical_letter_box, eawr::script::foc::verb_presentation_call})
            if (auto registered = battle.value().register_presentation_verb(verb); !registered) return Result::failure(registered.error());
        return battle;
    };
    tactical::TacticalSetup setup; setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    LiveSession::Options options; options.pacing = LiveSession::Pacing::driven; options.scripts = scripts;
    auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
    expect(bool(live), "camera queue fixture starts"); if (!live) return;
    live.value()->advance_to(3);
    expect(live.value()->wait_for(3, std::chrono::seconds(10)), "camera queue fixture advances");
    const auto requests = live.value()->take_story_requests();
    const auto calls = live.value()->take_presentation_calls();
    const auto sounds = live.value()->take_audio_calls();
    live.value()->stop();
    std::vector<std::string> names;
    for (const auto& call : sounds) names.push_back(call.name);
    expect(names == std::vector<std::string>{"Stop_All_Music", "Resume_Mode_Based_Music", "Play_Music"},
        "OPC-23: Start_Cinematic_Camera restarts the mode's music between the script's own music calls");
    std::vector<Kind> kinds;
    for (const auto& item : requests) kinds.push_back(item.request.kind);
    expect(kinds == std::vector<Kind>{Kind::camera_start, Kind::to_tactical, Kind::point_camera, Kind::point_camera, Kind::camera_end,
            Kind::letter_box, Kind::cinematic_mode_start, Kind::letter_box, Kind::cinematic_mode_end, Kind::letter_box},
        "Point_Camera_At and the letterbox keep their place among the story camera calls, within a tick and across ticks");
    expect(requests.size() == 10 && requests[5].request.flag && requests[5].request.seconds == 1.5 && requests[7].request.seconds == 0.0
            && requests[9].request.flag && requests[9].request.seconds == 2.0,
        "TSC-16, HCB-75: each letterbox request carries its side and seconds; one with negative seconds is dropped");
    expect(requests.size() == 10 && requests[2].request.position[0] == 1.0 && requests[3].request.position[0] == 2.0
            && requests[2].tick < requests[3].tick,
        "each Point_Camera_At request carries its point and the tick that made it");
    expect(calls.size() == 1 && calls.front().name == "Other", "Point_Camera_At is no longer an object-presentation call");
}

void test_scripted_on_demand_state_hash_policy() {
    namespace auth = eawr::script::authoritative;
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    auto scripts = std::make_shared<eawr::platform::LiveScripts>();
    scripts->wrap = [](tactical::TacticalSession world) {
        auth::SessionConfig config; config.seed = 42; config.tick_duration = {1, 30};
        auto scheduler = auth::ScriptScheduler::create(config, {});
        if (!scheduler) return eawr::core::Result<auth::ScriptedTacticalSession>::failure(scheduler.error());
        return auth::ScriptedTacticalSession::create(std::move(world), std::move(scheduler).value());
    };
    LiveSession::Options options; options.workers = 2; options.pacing = LiveSession::Pacing::driven; options.scripts = scripts;
    options.state_hash_policy = eawr::sim::StateHashPolicy::on_demand;
    auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
    expect(static_cast<bool>(live), "the scripted on-demand session starts");
    if (!live) return;
    live.value()->advance_to(5);
    expect(live.value()->wait_for(5, std::chrono::seconds(10)), "the scripted on-demand run completes");
    live.value()->stop();
    const auto expected = eawr::platform::headless_tick_hashes(live.value()->record(), {}, {}, {}, {});
    const auto hashes = live.value()->tick_hashes();
    bool skipped = hashes.size() == 5;
    for (std::size_t tick = 0; skipped && tick + 1 < hashes.size(); ++tick) skipped = hashes[tick].empty();
    expect(expected && skipped && hashes.back() == expected.value().back(),
           "the scripted on-demand run skips the hashes but its final state is the headless one");
}

void test_admission_driver_holds_and_publishes_once() {
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    std::atomic<bool> admit{false};
    std::atomic<unsigned> calls{0}, inputs{0};
    std::vector<tactical::PlayerCommand> held;
    LiveSession::Options options;
    options.pacing = LiveSession::Pacing::driven;
    options.command_source = [sent = false](std::uint64_t tick) mutable {
        const bool issue = tick == 0 && !std::exchange(sent, true);
        return issue ? std::vector<tactical::PlayerCommand>{{{0, 1, 0}, {}, tactical::RevealAllPayload{1}}}
                         : std::vector<tactical::PlayerCommand>{};
    };
    options.step_driver = [&](eawr::platform::LiveStepContext& context,
        std::span<const tactical::PlayerCommand> commands, std::uint64_t) {
        using Result = eawr::core::Result<bool>;
        ++calls;
        inputs += static_cast<unsigned>(commands.size());
        held.insert(held.end(), commands.begin(), commands.end());
        if (!admit) return Result::success({});
        const auto installed = context.install(held);
        held.clear();
        if (!installed) return Result::failure(installed.error());
        auto stepped = context.step();
        if (!stepped) return Result::failure(stepped.error());
        const auto encoded = context.canonical_input();
        expect(static_cast<bool>(encoded), "driver obtains executed input after its step");
        if (encoded) {
            const auto replay = tactical::parse_replay(encoded.value(), "driver-executed-input");
            expect(replay && replay.value().commands.size() == 1
                && std::holds_alternative<tactical::RevealAllPayload>(replay.value().commands[0].payload),
                "driver diagnostic input records the command executed by the existing world");
        }
        return Result::success(true);
    };
    auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
    expect(static_cast<bool>(live), "admission-driver session starts");
    if (!live) return;
    live.value()->advance_to(1);
    expect(!live.value()->wait_for(1, std::chrono::milliseconds(50))
        && live.value()->completed_tick() == 0 && calls > 1, "driver holds tick zero while pumping");
    expect(inputs == 1, "a held admission does not submit a local command twice");
    admit = true;
    expect(live.value()->wait_for(1, std::chrono::seconds(10)), "admitted tick publishes normally");
    live.value()->stop();
    expect(live.value()->frame().latest->completed_tick() == 1 && live.value()->tick_hashes().size() == 1,
        "admission publishes one snapshot and one hash");
}

void test_script_hide_request_coalescing() {
    eawr::platform::LiveScriptHideRequests requests;
    requests.add({7, true, "Hull", true});
    requests.add({7, true, "Wing", true});
    requests.add({7, false, "hULL", true});
    requests.add({7, true, {}, false});
    const auto rows = requests.take();
    expect(rows.size() == 3, "hide requests coalesce case-insensitive mesh names and retain the sound update");
    if (rows.size() == 3) {
        expect(rows[0].sub_object && rows[0].name == "hULL" && !rows[0].hidden
            && rows[1].sub_object && rows[1].name == "Wing" && rows[1].hidden
            && !rows[2].sub_object && rows[2].hidden, "hide requests retain each mesh and the most recent sound flag");
    }
    expect(requests.take().empty(), "taking hide requests clears the pending state");
}

} // namespace

// #8058 P2: the runtime diagnostics feed. Switching it (coarse, fine) never changes a tick hash on 1/2/4/8 workers;
// off allocates no ring and records nothing; coarse records one tick record per tick with the coarse phases and no
// per-barrier rows; fine adds the barrier and serial rows as ids; the legacy cost rows stay exactly the coarse ones.
void test_perf_feed_runtime_switch(const std::filesystem::path& fixtures) {
    namespace pd = eawr::core::perf_diag;
    const auto parsed = tactical::parse_replay(read_bytes(fixtures / "tactical-motion.eawr-replay"), "perf-feed");
    expect(static_cast<bool>(parsed), "perf feed fixture parses");
    if (!parsed) return;
    const auto golden = read_hashes(fixtures / "tactical-motion.hashes.csv");
    constexpr std::uint64_t ticks = 12;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        for (const unsigned mode : {0U, 1U, 2U}) { // off, coarse, fine
            const std::string label = "perf feed workers " + std::to_string(workers) + " mode " + std::to_string(mode) + ": ";
            LiveSession::Options options;
            options.workers = workers;
            options.pacing = LiveSession::Pacing::driven;
            auto live = LiveSession::start(parsed.value().setup, {}, {}, motion_table(), {}, options);
            expect(static_cast<bool>(live), label + "session starts");
            if (!live) continue;
            auto& feed = live.value()->perf_feed();
            if (mode >= 1) feed.set_enabled(true);
            if (mode == 2) feed.set_fine(true);
            for (const auto& command : parsed.value().commands) live.value()->submit(order_of(command, true));
            live.value()->advance_to(ticks);
            expect(live.value()->wait_for(ticks, std::chrono::seconds(10)), label + "ticks finish");
            live.value()->stop();
            expect(golden.size() >= ticks && live.value()->tick_hashes()
                == std::vector<std::string>(golden.begin(), golden.begin() + static_cast<std::ptrdiff_t>(ticks)),
                label + "the feed never changes a tick hash");
            if (mode == 0) {
                expect(!feed.allocated() && feed.ticks_pushed() == 0 && feed.phases_pushed() == 0
                    && feed.markers_pushed() == 0, label + "off holds no ring and records nothing");
                continue;
            }
            pd::TickRecord record;
            std::uint64_t seen = 0, previous = 0;
            while (feed.pop_tick(record)) {
                expect(record.tick > previous && record.total_ms >= 0.0F && record.pacing_lag_ms >= 0.0F,
                    label + "tick records are ordered and nonnegative");
                previous = record.tick;
                ++seen;
            }
            expect(seen == ticks && feed.dropped() == 0, label + "one tick record per tick");
            pd::PhaseRecord phase;
            bool step = false, fog = false, worker = false, remainder = false;
            while (feed.pop_phase(phase)) {
                const auto name = feed.phase_name(phase.id);
                expect(!name.empty() && phase.ms >= 0.0F, label + "phase records carry an interned name");
                step = step || name == "step";
                fog = fog || name == "fog";
                worker = worker || name.starts_with("worker.");
                remainder = remainder || name == "serial-remainder";
            }
            expect(step && fog, label + "coarse phases are always present");
            expect(worker == (mode == 2) && remainder == (mode == 2), label + "barrier rows need fine sampling");
            for (const auto& cost : live.value()->tick_costs_after(0)) {
                for (const auto& row : cost.phases)
                    expect(!row.name.starts_with("worker.") && !row.name.starts_with("partition-"),
                        label + "the legacy cost rows stay the start-time trace's");
            }
        }
    }
}

// The battle scripts' presentation commands read back as the viewer's requests, for a skirmish and a campaign's child battle alike;
// a story battle's objective and text rewards become the galactic HUD's story events, numbered by the battle's own objective list.
void test_script_presentation_requests() {
    namespace auth = eawr::script::authoritative;
    namespace sp = eawr::platform::script_presentation;
    namespace st = eawr::sim::galactic::story;
    const auto command = [](std::string_view verb, auth::ValueList arguments) {
        auth::ScriptCommand made;
        made.verb = std::string(verb);
        made.arguments = std::move(arguments);
        return made;
    };
    const auto text = [](std::string value) { return auth::Value::text(std::move(value)); };
    const std::vector<auth::ScriptCommand> calls{
        command(auth::verb_tactical_letter_box, {text("in"), text("1.5")}),
        command(auth::verb_tactical_letter_box, {text("out"), text("-1")}),
        command(eawr::script::foc::verb_lock_controls, {auth::Value{true}}),
        command(eawr::script::foc::verb_presentation_call, {text("Play_Music"), text("Underworld_Theme")}),
        command(eawr::script::foc::verb_presentation_call, {text("Broken"), auth::Value{true}}),
    };
    const auto letterbox = sp::story(calls, 7);
    expect(letterbox.size() == 1 && letterbox[0].request.kind == auth::StoryRequestKind::letter_box && letterbox[0].request.flag
            && letterbox[0].request.seconds == 1.5 && letterbox[0].tick == 7,
        "a letterbox call reads back; one with negative seconds is dropped");
    const auto locks = sp::lock_controls(calls, 7);
    expect(locks.size() == 1 && locks[0].locked && locks[0].kind == eawr::platform::LiveStoryPresentationRequest::Kind::lock_controls,
        "Lock_Controls reads back");
    const auto played = sp::calls(calls, 7);
    expect(played.size() == 1 && played[0].name == "Play_Music" && played[0].arguments == std::vector<std::string>{"Underworld_Theme"},
        "a presentation call reads back; one with a word that is not text is dropped");

    const auto reward = [&](std::vector<std::string> words) {
        auth::ValueList arguments;
        for (auto& word : words) arguments.push_back(text(std::move(word)));
        return command(eawr::campaign::verb_story_presentation, std::move(arguments));
    };
    std::optional<st::Goals> goals;
    const std::vector<auth::ScriptCommand> first{
        reward({"ADD_OBJECTIVE", " TEXT_OBJECTIVE_A "}), reward({"ADD_OBJECTIVE", "TEXT_OBJECTIVE_B"}),
        reward({"SPEECH", "SOME_SPEECH"}), reward({"SCREEN_TEXT", "TEXT_LINE", "5"}),
        reward({"MULTIMEDIA", "TEXT_SPOKEN", "", "", "", "", "", "", "SPEECH_EVENT"}),
        reward({"MULTIMEDIA", "", "", "", "", "", "", "", "SPEECH_EVENT"}),
    };
    const auto shown = sp::story_battle(first, goals, 9);
    const auto objective = [](const eawr::platform::LiveStoryPresentationRequest& request) {
        return std::get_if<st::ObjectiveChanged>(&request.event.payload);
    };
    const auto line = [](const eawr::platform::LiveStoryPresentationRequest& request) {
        return std::get_if<st::ConsumerRequest>(&request.event.payload);
    };
    expect(shown.size() == 4 && shown[0].tick == 9 && shown[0].kind == eawr::platform::LiveStoryPresentationRequest::Kind::story,
        "two objectives and two text lines; a speech and a MULTIMEDIA without text show nothing");
    if (shown.size() == 4) {
        expect(objective(shown[0]) && objective(shown[0])->value && objective(shown[0])->value->text_id == "TEXT_OBJECTIVE_A"
            && objective(shown[0])->value->number == 1, "the first objective, trimmed, takes number 1");
        expect(objective(shown[1]) && objective(shown[1])->value && objective(shown[1])->value->number == 2, "the second takes 2");
        expect(line(shown[2]) && line(shown[2])->consumer == st::Consumer::text && line(shown[2])->parameters.size() == 7
            && line(shown[2])->parameters[0] == "TEXT_LINE" && line(shown[2])->parameters[1] == "5", "SCREEN_TEXT keeps its parameters");
        expect(line(shown[3]) && line(shown[3])->parameters[0] == "TEXT_SPOKEN", "MULTIMEDIA shows its screen text");
    }
    const auto later = sp::story_battle(std::vector<auth::ScriptCommand>{reward({"OBJECTIVE_COMPLETE", "TEXT_OBJECTIVE_B"})}, goals, 10);
    expect(later.size() == 1 && objective(later[0]) && objective(later[0])->value
        && objective(later[0])->value->status == st::ObjectiveStatus::complete && objective(later[0])->value->number == 2,
        "a later completion marks the battle's own objective");
    // WGT-31: the battle objectives plot's ENABLE_OBJECTIVE_DISPLAY: empty shows, 0 hides, text that is no integer changes nothing.
    const auto display = sp::story_battle(std::vector<auth::ScriptCommand>{reward({"ENABLE_OBJECTIVE_DISPLAY", "0"}),
        reward({"ENABLE_OBJECTIVE_DISPLAY", "x"}), reward({"ENABLE_OBJECTIVE_DISPLAY"})}, goals, 10);
    expect(display.size() == 2 && objective(display[0]) && objective(display[0])->action == st::ObjectiveAction::display
        && !objective(display[0])->visible && objective(display[1]) && objective(display[1])->visible && goals && goals->state().objectives_visible,
        "WGT-31: ENABLE_OBJECTIVE_DISPLAY hides and shows the battle's objective list");
    // WST-48: the command-bar movie (the speaker's hologram): MULTIMEDIA's parameter 9 with its loop flag 10, COMMANDBAR_MOVIE's
    // parameter 1 with its flag 2 (absent: play once), and STOP_COMMANDBAR_MOVIE.
    const auto movies = sp::story_battle(std::vector<auth::ScriptCommand>{
        reward({"MULTIMEDIA", "", "", "", "", "", "", "", "SPEECH_EVENT", "Tyber_Loop", "1"}),
        reward({"COMMANDBAR_MOVIE", "Urai_Loop"}), reward({"STOP_COMMANDBAR_MOVIE"})}, goals, 11);
    const auto movie = [&](const std::size_t index) { return index < movies.size() ? line(movies[index]) : nullptr; };
    expect(movies.size() == 3 && movie(0) && movie(0)->consumer == st::Consumer::movie && movie(0)->reward_name == "COMMANDBAR_MOVIE"
        && movie(0)->parameters == std::vector<std::string>{"Tyber_Loop", "1"}
        && movie(1) && movie(1)->parameters == std::vector<std::string>{"Urai_Loop", "0"}
        && movie(2) && movie(2)->reward_name == "STOP_COMMANDBAR_MOVIE" && movie(2)->parameters.empty(),
        "WST-48: MULTIMEDIA and COMMANDBAR_MOVIE request the command-bar movie with their loop flags; STOP_COMMANDBAR_MOVIE ends it");
    // OPC-17: a script's Remove_All_Text is a story text request, in command order with the text rewards around it, and no
    // presentation call.
    const std::vector<auth::ScriptCommand> cleared{reward({"SCREEN_TEXT", "TEXT_BEFORE", "-1"}),
        command(eawr::script::foc::verb_presentation_call, {text("Remove_All_Text")}), reward({"SCREEN_TEXT", "TEXT_AFTER", "-1"})};
    const auto texts = sp::story_battle(cleared, goals, 12);
    expect(texts.size() == 3 && line(texts[0]) && line(texts[0])->parameters[0] == "TEXT_BEFORE"
        && line(texts[1]) && line(texts[1])->consumer == st::Consumer::text && line(texts[1])->reward_name == "Remove_All_Text"
        && line(texts[1])->parameters.empty() && texts[1].tick == 12 && line(texts[2]) && line(texts[2])->parameters[0] == "TEXT_AFTER",
        "OPC-17: Remove_All_Text clears the text between the lines before and after it");
    expect(sp::calls(cleared, 12).empty(), "OPC-17: Remove_All_Text is no presentation call");
    // OPC-26: a script's Add_Objective joins the battle's one objective list, numbered on from the rewards' objectives; its flag files
    // it as battle information (a suggestion objective, WGP-209). It is no presentation call.
    const auto add_objective = [&](const char* key, const char* information) {
        return command(eawr::script::foc::verb_presentation_call, {text("Add_Objective"), text(key), text(information)});
    };
    const std::vector<auth::ScriptCommand> scripted{add_objective("TEXT_RAID", "1"), reward({"ADD_OBJECTIVE", "TEXT_OBJECTIVE_C"}),
        add_objective("TEXT_SURVIVE", "0"), add_objective("", "0")};
    const auto objectives = sp::story_battle(scripted, goals, 13);
    const auto added = [&](const std::size_t index, const char* key, const bool information, const std::int64_t number) {
        const auto* row = index < objectives.size() ? objective(objectives[index]) : nullptr;
        return row != nullptr && row->value && row->value->text_id == key && row->value->suggestion == information
            && row->value->number == number && objectives[index].tick == 13;
    };
    expect(objectives.size() == 3 && added(0, "TEXT_RAID", true, 3) && added(1, "TEXT_OBJECTIVE_C", false, 4)
        && added(2, "TEXT_SURVIVE", false, 5), "OPC-26: script objectives and reward objectives share one list, in command order");
    expect(sp::calls(scripted, 13).empty(), "OPC-26: Add_Objective is no presentation call");
}

#include <cstdlib>
#include <functional>
#include <new>

#if defined(_MSC_VER)
// #7556: with tracing off, a held step driver allocates nothing per poll. The probe replaces operator new and relies on how many
// captures the Microsoft standard library keeps inside a std::function, so it runs in Windows builds only.
namespace {
thread_local std::size_t poll_allocations = 0;
}
void* operator new(const std::size_t size) {
    ++poll_allocations;
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc{};
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {
using ProbeBytes = std::vector<std::uint8_t>;
using ProbeFn = std::function<ProbeBytes()>;

// Keep type erasure observable and exercise both sides of the MS STL limit.
__declspec(noinline) bool probe_has_fn(const ProbeFn& fn) { return static_cast<bool>(fn); }
struct ProbeCaptures {
    int world{};
    void controls(int& driver_tick, int& executor, const bool legacy,
                  int& context, int& serial, int& measured) {
        const auto three = [&] { return ProbeBytes(static_cast<std::size_t>(driver_tick ? driver_tick : world + executor)); };
        const auto six = [&] {
            if (!driver_tick) return ProbeBytes(static_cast<std::size_t>(world + executor));
            if (!context) context = serial + measured;
            return ProbeBytes(static_cast<std::size_t>(driver_tick));
        };
        const auto seven = [&] {
            if (!driver_tick) return ProbeBytes(static_cast<std::size_t>(world + executor));
            if (legacy && !context) context = serial + measured;
            return ProbeBytes(static_cast<std::size_t>(driver_tick));
        };
        static_assert(sizeof(void*) == 8 && sizeof(three) == 24 && sizeof(six) == 48 && sizeof(seven) == 56);
        static_assert(!(sizeof(seven) <= 6 * sizeof(void*)));
        const auto before = poll_allocations;
        const bool a = probe_has_fn(three);
        const auto after3 = poll_allocations;
        const bool b = probe_has_fn(six);
        const auto after6 = poll_allocations;
        const bool c = probe_has_fn(seven);
        const auto after7 = poll_allocations;
        std::cout << "allocation probe: captures of 3=" << after3-before << " 6=" << after6-after3
                  << " 7=" << after7-after6 << std::endl;
        expect(a && b && c && before == after3 && after3 == after6 && after7 == after6 + 1,
               "three and six are inline, seven allocates once");
    }
};

void test_untraced_poll_allocations() {
    int tick{}, executor{}, context{}, serial{}, measured{};
    ProbeCaptures{}.controls(tick, executor, false, context, serial, measured);
    tactical::TacticalSetup setup;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}};
    LiveSession::Options options;
    options.pacing = LiveSession::Pacing::driven;
    options.measure_phases = false;
    unsigned calls = 0;
    std::size_t previous = 0, between = 0, copies = 0;
    bool valid = true;
    options.step_driver = [&](eawr::platform::LiveStepContext& ctx,
            std::span<const tactical::PlayerCommand>, std::uint64_t) {
        const auto entered = poll_allocations;
        if (calls > 0) between += entered - previous;
        const ProbeFn copy(ctx.canonical_state);
        copies += poll_allocations - entered;
        valid = valid && probe_has_fn(copy) && !ctx.check_encoding && ctx.completed_tick() == 0;
        ++calls;
        previous = poll_allocations;
        using Result = eawr::core::Result<bool>;
        if (calls <= 32) return Result::success(false);
        const auto stepped = ctx.step();
        if (!stepped) return Result::failure(stepped.error());
        const auto bytes = ctx.canonical_state();
        valid = valid && !bytes.empty() && !ctx.check_encoding;
        return Result::success(true);
    };
    auto live = LiveSession::start(setup, {}, {}, {}, {}, options);
    expect(static_cast<bool>(live), "allocation probe starts");
    if (!live) return;
    live.value()->advance_to(1);
    const bool finished = live.value()->wait_for(1, std::chrono::seconds(10));
    live.value()->stop();
    std::cout << "allocation probe: driver calls=" << calls << " allocations between polls=" << between
              << " callback copy allocations=" << copies << " valid=" << valid << std::endl;
    expect(finished && calls == 33 && valid && between == 0 && copies == 0,
           "untraced driver holds have no per-poll allocations");
}
}
#endif // _MSC_VER

int main(const int argc, const char* const argv[]) {
#if defined(_MSC_VER)
    test_untraced_poll_allocations();
#endif
    {
        namespace profile = eawr::core::tick_profile;
        profile::Recording recording;
        const profile::Capture capture(recording);
        {
            const profile::Scope serial("serial.outer");
            {
                const profile::Pause barrier;
                const profile::Scope inline_callback("serial.worker-callback");
                const profile::JobScope unrecorded_job("job.unrecorded", 17);
                const profile::Pause nested_barrier;
                const profile::Scope nested_callback("serial.nested-worker-callback");
            }
            const profile::Scope restored("serial.restored");
        }
        expect(recording.costs.size() == 2 && recording.costs[0].name == "serial.restored"
            && recording.costs[1].name == "serial.outer",
            "inline worker callbacks do not become serial rows and nested pauses restore recording");
    }
    {
        namespace profile = eawr::core::tick_profile;
        profile::Recording recording;
        recording.costs.reserve(1);
        const profile::JobCapture capture(recording);
        {
            const profile::JobScope job("job.instance", 73);
            const profile::Scope nested("serial.nested");
        }
        expect(recording.costs.size() == 1 && recording.costs[0].identity == 73
            && recording.costs[0].name == "job.instance",
            "job diagnostics retain identity independently of serial scope recording");
    }
    if (argc != 2) {
        std::cerr << "usage: tactical_live_session_tests <fixture directory>\n";
        return 2;
    }
    test_script_hide_request_coalescing();
    test_start_rejects_worker_counts();
    test_driver_digest_reuses_completed_world();
    test_driver_digest_encodes_scripts_on_the_workers();
    test_realtime_driver_services_between_ticks();
    test_on_demand_state_hash_policy(argv[1]);
    test_sound_queue_preserves_other_calls();
    test_script_faults_reach_the_ledger();
    test_general_take_leaves_sounds_for_audio();
    test_point_camera_keeps_story_camera_order();
    test_scripted_on_demand_state_hash_policy();
    test_admission_driver_holds_and_publishes_once();
    test_recovery_staging_and_publication();
    test_recovery_refuses_concurrent_orders_on_both_peers();
    test_scripted_recovery_keeps_sealed_publication_input();
    test_abandoned_staging_releases_live_callbacks();
    test_quit_publication_halts_the_live_thread();
    test_shared_fog_history();
    test_story_fog_switch_publishes_lit_rows();
    test_victory_outcome();
    test_refused_cheat_stays_refused_after_the_history_moved_on();
    test_unit_loss_delivery_after_restart_and_catch_up();
    test_content_bundle_matches_arguments();
    test_driven_matches_headless(argv[1]);
    test_driven_step_takes_orders_given_before_its_target(argv[1]);
    test_phase_timings_preserve_hashes(argv[1]);
    test_perf_feed_runtime_switch(argv[1]);
    test_event_log_outlives_the_history();
    test_event_log_bounds_a_high_event_rate();
    test_event_log_keeps_pad_audio_events();
    test_event_log_keeps_base_attack_metadata();
    test_event_log_keeps_hardpoint_loss();
    test_event_log_keeps_unit_losses();
    test_event_log_keeps_sparse_ability_frames();
    test_event_log_gap_stays_in_the_asked_range();
    test_real_time_records_its_replay(argv[1]);
    test_command_source_and_held_orders(argv[1]);
    test_time_controls_keep_hashes(argv[1]);
    test_simulation_thread_exception();
    test_loading_barrier_and_second_session(argv[1]);
    test_script_presentation_requests();
    if (failures != 0) {
        std::cerr << failures << " live session check(s) failed\n";
        return 1;
    }
    std::cout << "live session contracts passed\n";
    return 0;
}
