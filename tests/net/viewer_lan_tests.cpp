#include "viewer_lan_fixtures.hpp"
#include "lan_match.hpp"
#include "lan_match_internal.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "lan_diagnostics.hpp"
#include "../../src/net/platform_socket.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/net/tcp_transport.hpp"
#include "eawr/net/lan_credentials.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "fake_transport.hpp"
#include "setup_test_support.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/net/reconnect.hpp"
#include "eawr/net/match_options.hpp"
#include "eawr/net/transport.hpp"
#include "eawr/presentation/ui/lan_lobby.hpp"
#include "eawr/net/gns_signalling.hpp"
#include "eawr/net/gns_transport.hpp"
#include "eawr/net/lockstep_session.hpp"
#include "eawr/net/mesh_incident.hpp"
#include "eawr/net/mesh_policy.hpp"
#include "eawr/net/port_mapping.hpp"
#include "eawr/net/reconnect.hpp"
#include "eawr/net/setup.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/temp_dir.hpp"
#include <fstream>
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace viewer = eawr::presentation::godot_backend;
namespace net = eawr::net;
namespace sim = eawr::sim;
namespace tactical = sim::tactical;

namespace viewer_lan_test {
std::string stage;
std::shared_ptr<viewer::LanMatch> make_match(std::filesystem::path root, std::uint64_t delay,
    bool progress, std::filesystem::path trace) {
    auto match = viewer::make_lan_match(std::move(root), delay, progress, std::move(trace));
    match->configure_factions({"Rebel", "Empire", "Underworld", "Mod_Fleet_C"});
    return match;
}

// A human quitting while the match is held: the hold survives while another human stays, and clears with the last one.
void pause_departure_contracts() {
    stage = "multiplayer pause with departing humans";
    using Adapter = viewer::lan_detail::LiveAdapter;
    const auto initial = human_setup(2);
    const std::vector<net::SetupSeat> roster{{0, {1}, 1}, {1, {2}, 2}};
    Adapter adapter(initial, roster, nullptr);
    const auto pause_input = [](std::uint32_t seat, std::uint64_t sequence, bool paused) {
        return net::SeatInput{{0, {seat}, sequence}, require(net::encode_match_pause(paused))};
    };
    const auto quit_input = [](std::uint32_t seat, std::uint64_t sequence) {
        return net::SeatInput{{0, {seat}, sequence},
            require(net::encode_tactical_input({0, {seat}, sequence}, {{seat}, seat, true, false}, {{}, tactical::QuitPayload{}}))};
    };
    expect(static_cast<bool>(adapter.install(std::vector{pause_input(1, 0, true)})) && adapter.clock.paused, "seat 1 holds the match");
    expect(static_cast<bool>(adapter.install(std::vector{quit_input(2, 1)})), "the other human quits while held");
    expect(adapter.clock.paused, "one human still present: the hold stays and can be resumed by that human");
    expect(static_cast<bool>(adapter.install(std::vector{quit_input(1, 2)})), "the last human quits while held");
    expect(!adapter.clock.paused, "no human left: the hold is cleared so AI fallback can run");
}

// #12483: orders that wait while the match is paused have a byte budget per seat. A seat that fills its own loses only its own
// further orders: the match goes on, and the other seat's order and every order that fitted run on resume.
void paused_order_budget_is_per_seat() {
    stage = "paused order budget per seat";
    using Adapter = viewer::lan_detail::LiveAdapter;
    const std::vector<net::SetupSeat> roster{{0, {1}, 1}, {1, {2}, 2}};
    std::vector<std::string> hashes;
    for (int peer = 0; peer < 2; ++peer) {
        Adapter adapter(human_setup(2), roster, nullptr);
        eawr::platform::LiveStepContext context;
        context.advance_allowed = true;
        std::uint64_t world = 0, sequence = 0;
        std::map<tactical::PlayerId, std::size_t> ran;
        context.completed_tick = [&] { return world; };
        context.state_hash = [&] { return std::to_string(world); };
        context.install = [&](std::span<const tactical::PlayerCommand> commands) {
            for (const auto& command : commands) ++ran[command.key.player_id];
            return eawr::core::Result<void>::success();
        };
        context.step = [&] { ++world; return eawr::core::Result<void>::success(); };
        adapter.context = &context;
        const auto tick = [&](std::vector<net::SeatInput> inputs) { require(adapter.install(inputs)); require(adapter.step()); };
        const auto pause = [&](bool paused) {
            const sim::SeatCommandKey key{adapter.completed_tick(), {2}, sequence++};
            return net::SeatInput{key, require(net::encode_match_pause(paused))};
        };
        const auto move = [&](std::uint32_t seat, std::uint64_t at) {
            net::LocalIntent intent; intent.payload = tactical::MovePayload{};
            for (std::uint32_t unit = 1; unit <= 1000; ++unit) intent.units.push_back(unit);
            const sim::SeatCommandKey key{adapter.completed_tick(), {seat}, at};
            return net::SeatInput{key, require(net::encode_tactical_input(key, {{seat}, seat, true, false}, intent))};
        };
        tick({pause(true)});
        std::size_t order_bytes = 0;
        for (int round = 0; round < 2; ++round) {
            std::vector<net::SeatInput> turn;
            for (int count = 0; count < 100; ++count) turn.push_back(move(2, sequence++));
            order_bytes = turn.front().bytes.size();
            tick(std::move(turn));
            if (round == 0) expect(adapter.orders_dropped.empty(), "an honest burst of 100 large orders while paused all waits");
        }
        tick({move(1, 0)});
        const auto fitted = net::max_batch_bytes / order_bytes;
        expect(fitted < 200 && adapter.orders_dropped.size() == 1 && adapter.orders_dropped.contains(sim::SeatId{2})
            && adapter.orders_dropped.at(sim::SeatId{2}) == 200 - fitted, "only the flooding seat loses orders");
        tick({pause(false)});
        expect(!adapter.clock.paused && world == 1 && ran[1] == 1 && ran[2] == fitted, "on resume every order that fitted runs");
        tick({move(2, sequence++)});
        expect(ran[2] == fitted + 1, "the budget is free again after the resume");
        const auto share = sim::seat_order_share(tactical::max_commands, roster.size());
        tick({move(1, 1), move(2, share)});
        expect(ran[1] == 2 && ran[2] == fitted + 1, "past its share of the battle's orders a seat's order is dropped, the other's runs");
        hashes.push_back(adapter.state_hash());
    }
    expect(hashes[0] == hashes[1], "both peers agree on the queue and the clock");
}

// A small agreed transfer limit exercises the real catch-up path without a large network fixture.
void history_order_budget_is_per_seat() {
    stage = "reconnect and recording after an order flood";
    using Adapter = viewer::lan_detail::LiveAdapter;
    const auto initial = human_setup(2);
    const std::vector<net::SetupSeat> roster{{0, {1}, 1}, {1, {2}, 2}};
    eawr::testing::FakeNetwork network(2);
    std::array<eawr::testing::FakeTransport, 2> links{{{network, 0}, {network, 1}}};
    std::array<std::unique_ptr<Adapter>, 2> adapters;
    std::array<std::unique_ptr<net::LockstepSession>, 2> sessions;
    std::array<eawr::platform::LiveStepContext, 2> contexts;
    std::array<std::uint64_t, 2> world{};
    const auto start = [&](net::PeerIndex peer, bool returning) {
        sessions[peer].reset();
        world[peer] = 0;
        auto& context = contexts[peer];
        context.advance_allowed = true;
        context.completed_tick = [&, peer] { return world[peer]; };
        context.state_hash = [&, peer] { return std::to_string(world[peer]); };
        context.install = [](std::span<const tactical::PlayerCommand>) { return eawr::core::Result<void>::success(); };
        context.step = [&, peer] { ++world[peer]; return eawr::core::Result<void>::success(); };
        adapters[peer] = std::make_unique<Adapter>(initial, roster, nullptr);
        adapters[peer]->context = &context;
        adapters[peer]->recording.setup = require(net::encode_skirmish_setup(initial));
        net::SessionOptions options;
        options.final_tick_count = 60;
        auto& retention = options.reconnect.emplace();
        retention.setup = {1};
        retention.max_log_bytes = 4096;
        retention.match_identity.fill(42);
        retention.seat_tokens = setup_test::pair_keys(peer, 2);
        if (returning) { retention.rejoin_source = 0; retention.rejoin_epoch = 1; }
        sessions[peer] = std::make_unique<net::LockstepSession>(require(net::LockstepSession::create(
            *adapters[peer], links[peer], {{{1}, true}, {{2}, true}}, options)));
        sessions[peer]->enable_departures([](sim::SeatCommandKey key) {
            return net::encode_tactical_input(key, {key.seat, key.seat.value, true, false}, {{}, tactical::QuitPayload{}});
        });
    };
    start(0, false); start(1, false);
    const auto advance = [&](std::uint64_t tick) {
        for (unsigned round = 0; round < 2000; ++round) {
            ++network.round;
            for (net::PeerIndex peer = 0; peer < 2; ++peer) require(sessions[peer]->pump(network.round));
            if (world[0] >= tick && world[1] >= tick) return;
        }
        throw std::runtime_error("history fixture stalled");
    };
    const auto move = [](sim::SeatCommandKey key) {
        return net::encode_tactical_input(key, {key.seat, key.seat.value, true, false}, {{key.seat.value}, tactical::MovePayload{}});
    };
    for (unsigned i = 0; i < 100; ++i) require(sessions[0]->submit(move));
    advance(10);
    expect(sessions[0]->reconnect_available(), "one seat cannot exhaust the reconnect log");
    network.open[1] = false;
    for (unsigned round = 0; round < 100; ++round) {
        require(sessions[0]->pump(++network.round));
        const auto status = sessions[0]->reconnect_status();
        if (status.phase == net::ReconnectPhase::held && world[0] == status.barrier_tick) break;
    }
    expect(sessions[0]->reconnect_status().phase == net::ReconnectPhase::held, "honest seat held for return");
    network.inbox[1].clear(); network.open[1] = true;
    start(1, true);
    advance(30);
    require(sessions[0]->submit(move)); // the prefix must still count on the rebuilt peer
    const auto honest = require(sessions[1]->submit(move));
    advance(60);
    const auto bytes = require(adapters[0]->record_controls());
    expect(bytes == require(adapters[1]->record_controls()), "returner reconstructs the journal and the same remaining shares");
    const auto journal = require(net::parse_match_pause_replay(bytes));
    const auto& orders = journal.rows.at(honest.tick).inputs;
    expect(orders.size() == 1 && orders.front().key == honest, "recording keeps the returning player's order");

    // Exercise the journal independently of reconnect. Reuse an encoded large move to fill one share.
    Adapter recorder(initial, roster, nullptr);
    world[0] = 0; recorder.context = &contexts[0]; recorder.recording.setup = journal.setup;
    net::LocalIntent intent; intent.payload = tactical::MovePayload{};
    for (std::uint32_t unit = 1; unit <= 1000; ++unit) intent.units.push_back(unit);
    std::size_t sent{};
    while (sent <= net::match_pause_replay_limit) {
        const sim::SeatCommandKey key{recorder.completed_tick(), {1}, recorder.completed_tick()};
        auto payload = require(net::encode_tactical_input(key, {{1}, 1, true, false}, intent));
        sent += 16 + payload.size();
        require(recorder.install(std::array{net::SeatInput{key, std::move(payload)}}));
        require(recorder.step());
    }
    const sim::SeatCommandKey last{recorder.completed_tick(), {2}, 0};
    require(recorder.install(std::array{net::SeatInput{last, require(move(last))}}));
    require(recorder.step());
    const auto saved = require(net::parse_match_pause_replay(require(recorder.record_controls())));
    expect(saved.rows.size() == recorder.completed_tick() && saved.rows.back().inputs.at(0).key == last,
        "journal without recovery keeps every boundary and the other seat's order");
}

void multiplayer_pause_contracts() {
    stage = "multiplayer pause, journal and liveness";
    pause_departure_contracts();
    paused_order_budget_is_per_seat();
    history_order_budget_is_per_seat();
    using Adapter = viewer::lan_detail::LiveAdapter;
    using Change = net::MatchPauseClock::Change;
    net::MatchPauseClock limiter;
    expect(limiter.apply(true, {10, {1}, 0}) == Change::applied, "first pause admitted");
    expect(limiter.apply(true, {10, {2}, 0}) == Change::unchanged && limiter.actor == sim::SeatId{1}, "concurrent pause is a no-op and preserves actor");
    expect(limiter.apply(false, {11, {2}, 1}) == Change::applied, "another human can resume");
    expect(limiter.apply(true, {50, {1}, 1}) == Change::applied, "a spaced second pause admitted");
    expect(limiter.apply(false, {51, {1}, 2}) == Change::applied, "resume is never refused");
    expect(limiter.apply(true, {60, {1}, 3}) == Change::throttled, "a pause right after this seat's resume is debounced");
    expect(limiter.apply(true, {81, {1}, 4}) == Change::applied, "the debounce is one session second");
    for (std::uint64_t round = 0; round < 20; ++round) {
        expect(limiter.apply(false, {100 + round * 40, {2}, 10 + round * 2}) == Change::applied, "repeated resume is never refused");
        expect(limiter.apply(true, {120 + round * 40, {1}, 11 + round * 2}) == Change::applied, "repeated spaced pauses are never refused");
    }
    auto malformed = require(net::encode_match_pause(true)); malformed.push_back(0);
    expect(!net::decode_match_pause(malformed), "control refuses trailing bytes");
    expect(!net::parse_match_pause_replay({}), "older or missing session journal refused by named version");
    for (const unsigned count : {2U, 3U}) for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        const auto initial = human_setup(count);
        const auto tables = content();
        eawr::platform::ThreadWorkerAdapter executor(workers, eawr::platform::ThreadWorkerAdapter::Dispatch::always_pool);
        eawr::testing::FakeNetwork network(count);
        std::vector<net::SetupSeat> roster;
        std::vector<net::PeerSeat> seats;
        for (unsigned peer = 0; peer < count; ++peer) {
            roster.push_back({peer, {peer + 1}, peer + 1}); seats.push_back({{peer + 1}, true});
        }
        std::vector<tactical::TacticalSession> worlds;
        worlds.reserve(count);
        std::vector<eawr::platform::LiveStepContext> contexts(count);
        std::vector<std::unique_ptr<Adapter>> adapters;
        std::vector<std::unique_ptr<eawr::testing::FakeTransport>> transports;
        std::vector<net::LockstepSession> sessions;
        sessions.reserve(count);
        std::vector<std::vector<std::string>> hashes(count);
        for (unsigned peer = 0; peer < count; ++peer) worlds.push_back(require(tactical::TacticalSession::create(initial, tables)));
        const auto bind = [&](eawr::platform::LiveStepContext& context, tactical::TacticalSession& world) {
            auto* target = &world;
            context.completed_tick = [target] { return target->completed_tick(); };
            context.state_hash = [target] { return target->state_sha256(); };
            context.world_hash = context.state_hash;
            context.canonical_state = [target] { return target->canonical_state_bytes(); };
            context.snapshot = [target] { return target->snapshot(); };
            context.install = [target](std::span<const tactical::PlayerCommand> commands) {
                for (const auto& command : commands) { auto accepted = target->submit(command); if (!accepted) return accepted; }
                return eawr::core::Result<void>::success();
            };
            context.step = [target, &executor] {
                auto stepped = target->step(executor);
                return stepped ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(stepped.error());
            };
        };
        for (unsigned peer = 0; peer < count; ++peer) {
            bind(contexts[peer], worlds[peer]);
            adapters.push_back(std::make_unique<Adapter>(initial, roster, nullptr)); adapters.back()->context = &contexts[peer];
            adapters.back()->recording.setup = require(net::encode_skirmish_setup(initial));
            transports.push_back(std::make_unique<eawr::testing::FakeTransport>(network, peer));
            net::SessionOptions options; options.final_tick_count = 25'000;
            sessions.push_back(require(net::LockstepSession::create(*adapters.back(), *transports.back(), seats, options)));
        }
        std::uint64_t now = 0;
        const auto advance = [&](std::uint64_t boundary) {
            for (unsigned attempt = 0; attempt < 100'000; ++attempt) {
                bool complete = true;
                now += 34; network.round = now;
                for (unsigned peer = 0; peer < count; ++peer) {
                    if (adapters[peer]->completed_tick() >= boundary) continue;
                    complete = false;
                    auto result = require(sessions[peer].pump(now));
                    if (result.completed) hashes[peer].push_back(result.completed->state_sha256);
                }
                if (complete) return;
            }
            expect(false, "pause fixture reached its agreed boundary");
        };
        advance(10);
        const auto pause = require(sessions[0].submit([](sim::SeatCommandKey) { return net::encode_match_pause(true); }));
        // Two seats racing to pause must still need only one Resume.
        require(sessions[1].submit([](sim::SeatCommandKey) { return net::encode_match_pause(true); }));
        advance(pause.tick + 1);
        const auto held_tick = worlds[0].completed_tick();
        const auto held_state = worlds[0].canonical_state_bytes();
        for (unsigned peer = 0; peer < count; ++peer)
            expect(adapters[peer]->clock.paused && worlds[peer].completed_tick() == held_tick, "peers pause on the same world boundary");
        const auto unit = std::find_if(initial.units.begin(), initial.units.end(), [](const auto& row) { return row.owner == 1; });
        expect(unit != initial.units.end(), "fixture has a controllable unit");
        require(sessions[0].submit([&](sim::SeatCommandKey key) {
            return net::encode_tactical_input(key, {{1}, 1, true, false}, {{unit->entity_id}, tactical::MovePayload{{units(100), units(100), {}}}});
        }));
        advance(pause.tick + 18'001); // ten nominal minutes of healthy control-only session steps
        for (unsigned peer = 0; peer < count; ++peer) {
            expect(worlds[peer].completed_tick() == held_tick && worlds[peer].canonical_state_bytes() == held_state,
                "ten-minute pause freezes all tactical world state and timers, including queued orders");
            expect(!sessions[peer].waiting_for(), "healthy paused peers are not stalled");
            expect(hashes[peer] == hashes[0], "pause produces equal per-session digests across peers");
        }
        {
            auto restored = require(tactical::TacticalSession::create(initial, tables));
            eawr::platform::LiveStepContext restored_context; bind(restored_context, restored);
            Adapter staged(initial, roster, nullptr); staged.context = &restored_context;
            const auto paused_journal = require(net::parse_match_pause_replay(require(adapters[0]->record_controls())));
            require(net::replay_match_pause(paused_journal, staged, [&] { return restored.completed_tick(); }));
            expect(staged.clock.paused && staged.state_hash() == adapters[0]->state_hash(),
                "a paused recovery prefix restores the hold, actor, limiter and deferred orders");
        }
        const auto resume = require(sessions[1].submit([](sim::SeatCommandKey) { return net::encode_match_pause(false); }));
        advance(resume.tick + 5);
        for (unsigned peer = 0; peer < count; ++peer)
            expect(!adapters[peer]->clock.paused && worlds[peer].completed_tick() > held_tick && hashes[peer] == hashes[0],
                "another active human resumes once with equal world and session digests");
        const auto encoded = require(adapters[0]->record_controls());
        const auto journal = require(net::parse_match_pause_replay(encoded));
        auto replay_world = require(tactical::TacticalSession::create(initial, tables));
        eawr::platform::LiveStepContext replay_context; bind(replay_context, replay_world);
        Adapter replay_adapter(initial, roster, nullptr); replay_adapter.context = &replay_context;
        require(net::replay_match_pause(journal, replay_adapter, [&] { return replay_world.completed_tick(); }));
        expect(replay_world.canonical_state_bytes() == worlds[0].canonical_state_bytes()
            && replay_adapter.state_hash() == adapters[0]->state_hash(), "outer journal reconstructs control and world state without wall waits");
        {
            auto playback = std::make_shared<viewer::lan_detail::LivePauseReplay>(initial, roster, journal);
            eawr::platform::LiveSession::Options playback_options;
            playback_options.workers = workers;
            playback_options.pacing = eawr::platform::LiveSession::Pacing::driven;
            playback_options.recorded_step_driver = [playback](eawr::platform::LiveStepContext& context,
                std::span<const tactical::PlayerCommand> recorded, std::uint64_t) { return playback->step(context, recorded); };
            const auto world_recording = worlds[0].record();
            auto live = require(eawr::platform::LiveSession::start(world_recording, tables, playback_options));
            live->advance_to(world_recording.final_tick_count);
            expect(live->wait_for(world_recording.final_tick_count, std::chrono::seconds(30)), "normal replay source consumes the session journal without wall waits");
            live->stop();
            expect(!live->failure() && playback->complete() && live->record() == world_recording,
                "viewer playback reconstructs every control boundary using the unchanged world recording");
        }
        if (count == 2) {
            // legacy #7472: a journal has no transport, so real-time playback calls its driver for due ticks only, paused or not.
            auto playback = std::make_shared<viewer::lan_detail::LivePauseReplay>(initial, roster, journal);
            auto idle_calls = std::make_shared<std::atomic<unsigned>>(0);
            eawr::platform::LiveSession::Options playback_options;
            playback_options.workers = workers;
            playback_options.pacing = eawr::platform::LiveSession::Pacing::real_time;
            playback_options.target_rate = 60;
            playback_options.initially_paused = true;
            playback_options.recorded_step_driver = [playback, idle_calls](eawr::platform::LiveStepContext& context,
                std::span<const tactical::PlayerCommand> recorded, std::uint64_t) {
                if (!context.advance_allowed) ++*idle_calls;
                return playback->step(context, recorded);
            };
            const auto world_recording = worlds[0].record();
            auto live = require(eawr::platform::LiveSession::start(world_recording, tables, playback_options));
            live->halt_at(world_recording.final_tick_count);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            live->set_paused(false);
            expect(live->wait_for(world_recording.final_tick_count, std::chrono::seconds(30)), "real-time playback reaches the recording's end");
            live->stop();
            expect(idle_calls->load() == 0, "playback is not serviced between ticks: " + std::to_string(idle_calls->load()) + " idle calls");
            expect(!live->failure() && playback->complete() && live->record() == world_recording,
                "real-time playback reproduces the recording and every journalled digest");
        }
        auto truncated = encoded; truncated.pop_back();
        expect(!net::parse_match_pause_replay(truncated), "truncated journal refused");
        // Physical loss still terminates a paused session; no pause exemption hides it.
        require(sessions[0].submit([](sim::SeatCommandKey) { return net::encode_match_pause(true); }));
        advance(adapters[0]->completed_tick() + 10);
        network.open[count - 1] = false;
        bool lost = false;
        for (unsigned attempt = 0; attempt < 100 && !lost; ++attempt) {
            now += 34; network.round = now;
            const auto result = sessions[0].pump(now);
            if (!result) lost = result.error().code == net::session_errors::link_closed;
        }
        expect(lost && adapters[0]->clock.paused, "real drop while paused is still detected");
    }
}

// A live transport driver is serviced between two ticks and while the battle is held (legacy #7472 keeps this for live matches).
void live_driver_service_contract() {
    stage = "live driver service cadence";
    auto idle = std::make_shared<std::atomic<unsigned>>(0);
    eawr::platform::LiveSession::Options options;
    options.workers = 1;
    options.pacing = eawr::platform::LiveSession::Pacing::real_time;
    options.target_rate = 10;
    options.initially_paused = true;
    options.step_driver = [idle](eawr::platform::LiveStepContext& context, std::span<const tactical::PlayerCommand>, std::uint64_t) {
        using Advanced = eawr::core::Result<bool>;
        if (!context.advance_allowed) { ++*idle; return Advanced::success(false); }
        auto stepped = context.step();
        return stepped ? Advanced::success(true) : Advanced::failure(stepped.error());
    };
    auto live = require(eawr::platform::LiveSession::start(human_setup(2), content(), options));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (idle->load() < 3 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    expect(idle->load() >= 3 && live->completed_tick() == 0, "a held live match still services its transport");
    live->set_paused(false);
    expect(live->wait_for(1, std::chrono::seconds(10)), "the resumed live match runs");
    const auto before = idle->load();
    expect(live->wait_for(4, std::chrono::seconds(10)) && idle->load() >= before + 3,
        "a healthy live match services its transport between ticks");
    live->stop();
    expect(!live->failure(), "the live driver ran cleanly");
}

void diagnostic_contract() {
    stage = "bounded normal-log diagnostics";
    viewer::LanDiagnostics log;
    std::vector<std::string> lines;
    log.sink = [&](std::string_view line) { lines.emplace_back(line); };
    log.seat = 0; log.tick = 7314;
    const std::array<net::PeerIndex, 1> peers{1};
    log.stall(true, 0, peers); log.stall(true, 999, peers);
    expect(lines.empty(), "subsecond lockstep gaps do not spam the log");
    log.stall(true, 1000, peers);
    for (std::uint64_t now = 1001; now < 1100; ++now) log.stall(true, now, peers);
    log.stall(false, 1100); log.stall(false, 1999);
    expect(lines.size() == 1 && lines[0].find("event=stall-start") != std::string::npos
        && lines[0].find("peer=1 tick=7314") != std::string::npos, "sustained stall identifies missing peer and tick exactly once");
    log.tick = 7315; log.stall(false, 2000);
    expect(lines.size() == 2 && lines[1].find("event=stall-end") != std::string::npos
        && lines[1].find("duration_ms=1100") != std::string::npos, "quick resume is logged at the one-second rate boundary with actual duration");
    for (std::uint64_t now = 2100; now < 2200; ++now) { log.stall(true, now, peers); log.stall(false, now); }
    expect(lines.size() == 2, "ordinary input gaps do not create per-tick traffic");
    viewer::LanView view; view.phase = viewer::LanPhase::reconnecting;
    view.recovery = viewer::LanRecovery::held; view.reconnect_seat = 1; view.recovery_epoch = 9;
    log.view(view); log.view(view);
    expect(lines.size() == 3 && lines.back().find("reason=held epoch=9") != std::string::npos, "held-seat incident logs once per transition");
    view.phase = viewer::LanPhase::ended; view.reason = viewer::LanReason::timeout;
    view.recovery = viewer::LanRecovery::rejoin_failed; view.diagnostic_code = "EAWR-NET-1005";
    log.view(view); const auto count = lines.size(); log.view(view);
    expect(lines.size() == count && lines.back().find("event=battle-end") != std::string::npos
        && lines.back().find("code=EAWR-NET-1005") != std::string::npos, "terminal diagnostics retain reason code without repeated frame logs");
    struct Transport final : net::MessageTransport {
        net::LinkState state{net::LinkState::open};
        eawr::core::Result<void> send(net::PeerIndex, std::span<const std::uint8_t>) override { return eawr::core::Result<void>::success(); }
        std::optional<net::Received> poll() override { return {}; }
        net::LinkState link(net::PeerIndex) const override { return state; }
        net::PeerIndex self() const override { return 0; }
        std::uint32_t peer_count() const override { return 2; }
    } transport;
    const auto before_links = lines.size();
    const auto reason = [](net::PeerIndex) { return std::string("EAWR-NET-1769"); };
    log.links(transport, reason); log.links(transport, reason);
    transport.state = net::LinkState::closed; log.links(transport, reason); log.links(transport, reason);
    expect(lines.size() == before_links + 3 && lines[before_links + 1].find("event=link-lost") != std::string::npos
        && lines.back().find("reason=EAWR-NET-1769 state=closed") != std::string::npos,
        "pair-specific closure code survives transition deduplication without a fatal whole-room error");
    viewer::LanView loss; loss.phase = viewer::LanPhase::ended; loss.reason = viewer::LanReason::timeout;
    loss.diagnostic_code = "EAWR-NET-0106"; loss.message = "Connection lost: the match could not continue.\nNamed opponent\nEAWR-NET-0106";
    expect(viewer::lan_message(loss) == loss.message && !loss.victory,
        "terminal timeout keeps named connection-loss text instead of generic timeout or victory copy");
    const auto setup_loss = viewer::make_fake_lan_match("failed_peer")->view();
    expect(viewer::lan_connection_loss(setup_loss.diagnostic_code)
        && viewer::lan_message(setup_loss).find("lost during game setup") != std::string::npos
        && viewer::lan_message(setup_loss).find("EAWR-NET-0305") != std::string::npos,
        "a dropped setup link is reported as a connection loss with its code");
    for (const auto code : {net::mesh_errors::no_majority, net::mesh_errors::no_decision, net::mesh_errors::overlap}) {
        expect(!viewer::lan_connection_loss(code), "mesh decisions retain their own curated failure text");
    }
    log.sink = [](std::string_view) { throw std::runtime_error("unavailable log sink"); };
    log.emit("test", "none", 1);
}

// Production reuses the lobby session in both live drivers: campaign timing must be set here too.
void input_timing_wiring_contract() {
    stage = "input timing wiring";
    {
        viewer::OnlineMatchOptions options; options.build_identity = "local-build";
        expect(options.hash_exchange_every == net::default_hash_exchange_every,
            "an online match exchanges desync hashes at the shared default interval unless a caller asks for another");
        auto online = viewer::make_online_match(options);
        net::OnlineRoomAdmission admission; admission.room = std::string(32, 'a');
        admission.build_identity = "foreign-build";
        online->join_admitted(std::move(admission));
        const auto state = online->view();
        expect(state.phase == viewer::LanPhase::ended && state.diagnostic_code == "EAWR-NET-1503"
            && state.message.find("foreign-build") != std::string::npos && state.message.find("local-build") != std::string::npos,
            "a mismatching admitted host build is refused before native transport or setup creation");
    }
    viewer::LanDiagnostics pace;
    expect(pace.input_tick_ms(1, 3, 0) == 0.0 && pace.input_tick_ms(1, 33, 1000) == 1000.0 / 30.0,
        "peer input cadence uses the advancing sealed frontier");
    expect(pace.input_tick_ms(1, 33, 2000) == 0.0 && pace.input_tick_ms(1, 3, 2100) == 0.0,
        "stopped or restored frontiers do not display stale cadence");
    using Mode = net::LobbyGameMode;
    struct Row { bool online; Mode mode; bool adaptive; const char* what; };
    for (const Row& row : {Row{true, Mode::skirmish, true, "online skirmish"}, Row{false, Mode::skirmish, false, "TCP LAN skirmish"},
            Row{true, Mode::galactic, true, "online co-op campaign"}, Row{false, Mode::galactic, false, "LAN co-op campaign"}}) {
        net::SessionOptions options;
        viewer::lan_detail::configure_input_timing(options, row.online, row.mode);
        expect(options.adaptive_timing.has_value() == row.adaptive && options.non_lan == row.adaptive,
            std::string(row.what) + (row.adaptive ? " gets adaptive timing and is non-LAN" : " keeps the fixed delay"));
        if (!row.adaptive) continue;
        expect(options.adaptive_timing->responsive == (row.mode == Mode::galactic), "online campaigns use responsive timing");
        expect(options.adaptive_timing->host == 0 && options.adaptive_timing->broadband && options.adaptive_timing->hold_on_expiry
            && options.adaptive_timing->max_deferrals > 0 && !options.adaptive_timing->rtt_ms,
            "online skirmish: host 0 proposes from the transport's measured RTT with a bounded hold");
    }
}

void recovery_presentation_contract() {
    stage = "recovery presentation table";
    struct Row { const char* state; viewer::LanRecovery recovery; const char* message; bool gameplay; };
    const Row rows[]{
        {"waiting", viewer::LanRecovery::waiting, "Waiting for Opponent...", true},
        {"held", viewer::LanRecovery::held, "Connection lost. Reconnecting...", false},
        {"catching_up", viewer::LanRecovery::catching_up, "Rejoining game...", false},
        {"proving", viewer::LanRecovery::proving, "Checking synchronized state...", false},
        {"recovery_barrier", viewer::LanRecovery::proving, "Checking synchronized state...", false},
        {"rejoin_failed", viewer::LanRecovery::rejoin_failed, "Could not rejoin this game.", false},
        {"desync_paused", viewer::LanRecovery::desync, "Players' game states differ. Play is paused.", false},
        {"resyncing", viewer::LanRecovery::resyncing, "Restoring synchronized game state...", false},
        {"recovered", viewer::LanRecovery::recovered, "Game synchronized.", true},
        {"recovery_failed", viewer::LanRecovery::failed, "Synchronization could not be restored.", false},
        {"recovery_disabled", viewer::LanRecovery::failed, "Synchronization could not be restored.", false},
    };
    for (const auto& row : rows) {
        auto match = viewer::make_fake_lan_match(row.state);
        const auto view = match->view();
        expect(view.recovery == row.recovery, "every recovery table row has a distinct view state");
        expect(viewer::lan_message(view).starts_with(row.message), "recovery table uses curated player text");
        eawr::presentation::ui::CommandScheduler scheduler(1);
        std::string feedback;
        viewer::LanCommandSink sink(scheduler, match, [&](const auto& error) { feedback = error.message; });
        eawr::presentation::ui::TacticalIntent move;
        move.verb = eawr::presentation::ui::TacticalVerb::move; move.units = {1};
        expect(static_cast<bool>(sink.issue(move)) == row.gameplay, "all gameplay routes share recovery admission");
        eawr::presentation::ui::TacticalIntent buy; buy.verb = eawr::presentation::ui::TacticalVerb::buy;
        buy.units = {1}; buy.type = 42;
        eawr::presentation::ui::TacticalIntent beacon; beacon.verb = eawr::presentation::ui::TacticalVerb::beacon;
        expect(static_cast<bool>(sink.issue(buy)) == row.gameplay && static_cast<bool>(sink.issue(beacon)) == row.gameplay,
            "economy and beacon use the same recovery admission as movement");
        expect(row.gameplay ? feedback.empty() : !feedback.empty(), "recovery refusal provides visible feedback");
        expect(scheduler.pending() == (row.gameplay ? 3U : 0U), "recovering input queues nothing");
        expect(scheduler.next_sequence() == (row.gameplay ? 3U : 0U), "refused recovery input consumes no sequence");
        if (row.gameplay) {
            expect(!match->request_abort(), "playing Leave uses agreed command policy");
            eawr::presentation::ui::TacticalIntent leave; leave.verb = eawr::presentation::ui::TacticalVerb::intentional_quit;
            expect(static_cast<bool>(sink.issue(leave)), "playing Leave submits ordinary quit");
        } else {
            bool stopped{};
            expect(viewer::try_abort_lan(*match, [&] { stopped = true; }) && stopped,
                "Leave in every nonplaying recovery state stops the local owner before cleanup");
            expect(!match->view().connected, "Leave ends the local recovery attempt");
        }
    }
    auto held = viewer::make_fake_lan_match("held")->view();
    const auto held_text = viewer::lan_message(held);
    expect(held_text.find("remaining: 12 s") != std::string::npos && held_text.find("Grace 17 s") != std::string::npos
        && held_text.find("timeout 23 s") != std::string::npos && held_text.find("cap 91 s") != std::string::npos,
        "presentation uses negotiated values rather than default timer literals");
    expect(viewer::lan_message(viewer::make_fake_lan_match("catching_up")->view()).find("tick: 87") != std::string::npos,
        "catch-up exposes verified completed-tick progress");
    viewer::LanView wait; wait.phase = viewer::LanPhase::running; wait.recovery = viewer::LanRecovery::waiting;
    wait.peer_name = "Guest\xE2\x80\xAE\xE2\x81\xA6\xD8\x9C\n";
    const auto safe = viewer::lan_message(wait);
    expect(safe.find("\xE2\x80\xAE") == std::string::npos && safe.find("\xE2\x81\xA6") == std::string::npos
        && safe.find("\xD8\x9C") == std::string::npos && safe.starts_with("Waiting for Guest "),
        "peer names cannot inject directional controls or lines");
    auto failed = viewer::make_fake_lan_match("rejoin_failed")->view();
    failed.diagnostic_code = std::string(net::reconnect_errors::auth);
    expect(viewer::lan_message(failed).find("authenticated") != std::string::npos, "authentication failure has a safe reason");
    failed.diagnostic_code = std::string(net::reconnect_errors::timeout);
    expect(viewer::lan_message(failed).find("no longer available") != std::string::npos, "expired seat has a safe reason");
    failed.diagnostic_code = "EAWR-NET-1025";
    expect(viewer::lan_message(failed).find("Local reconnect credentials are unavailable") != std::string::npos,
        "local provider failure is distinct from returning stream authentication");
    failed.diagnostic_code = "EAWR-NET-1026";
    expect(viewer::lan_message(failed).find("credential limit") != std::string::npos, "local limit has its exact reason");
    viewer::LanView terminal; terminal.phase = viewer::LanPhase::ended; terminal.reason = viewer::LanReason::timeout;
    terminal.recovery = viewer::LanRecovery::waiting; terminal.message = "Waiting for Opponent...";
    expect(viewer::lan_message(terminal) == "The other player did not respond in time.", "terminal timeout wins over stale waiting");
    terminal.message = "Reconnect is unavailable for this match. Play can continue.";
    terminal.reason = viewer::LanReason::peer_left;
    expect(viewer::lan_message(terminal) == "Opponent left.", "terminal departure wins over stale unavailable copy");
    terminal.message.clear(); terminal.recovery = viewer::LanRecovery::recovered; terminal.reason = viewer::LanReason::peer_left; terminal.desync_tick = 120;
    expect(viewer::lan_message(terminal) == "Opponent left.", "departure wins over prior recovered incident");
    for (const auto recovery : {viewer::LanRecovery::held, viewer::LanRecovery::catching_up, viewer::LanRecovery::proving,
        viewer::LanRecovery::resyncing, viewer::LanRecovery::desync}) {
        terminal.recovery = recovery;
        expect(!viewer::lan_recovery_audio_suppressed(terminal), "LAN outcome and summary audio bypass recovery suppression at match end");
        terminal.phase = viewer::LanPhase::running;
        expect(viewer::lan_recovery_audio_suppressed(terminal), "live replay recovery suppresses audio cues");
        terminal.phase = viewer::LanPhase::ended;
    }
    auto recovered = viewer::make_fake_lan_match("recovered");
    viewer::LanRecoveredNotice clock;
    expect(!clock.advance(recovered->view(), 1000, false) && !clock.advance(recovered->view(), 1299, false),
        "recovered clock begins at the published tick and holds before ten seconds");
    expect(!clock.advance(recovered->view(), 1500, true), "paused presented frames do not count");
    expect(clock.advance(recovered->view(), 1501, false), "only unpaused game frames complete the ten seconds");
    auto held_clock = viewer::make_fake_lan_match("held");
    expect(!clock.advance(held_clock->view(), 5000, false), "a new recovery incident resets the notice clock");
    expect(!clock.advance(recovered->view(), 8000, false), "a recovery publication jump does not age the notice");
    auto publication = recovered->view(); publication.active_adapter_publications = 1;
    expect(!clock.advance(publication, 20000, false), "a fresh publication restarts the notice even if the UI missed the intermediate recovery phase");
    auto unavailable = viewer::make_fake_lan_match("reconnect_unavailable");
    expect(viewer::lan_message(unavailable->view()).empty() && viewer::lan_gameplay_enabled(unavailable->view())
        && viewer::lan_incident_message(unavailable->view()) == "Reconnect is unavailable for this match. Play can continue.",
        "healthy disabled reconnect stays on the non-modal incident line");
    auto unsaved = viewer::make_fake_lan_match("recovered_unsaved");
    unsaved->acknowledge_recovery();
    expect(unsaved->view().diagnostic_available && !unsaved->view().diagnostic_saved
        && viewer::lan_incident_message(unsaved->view()).find("Retry Save") != std::string::npos,
        "acknowledged recovery retains the unsaved retry action and accurate status");
    expect(unsaved->save_diagnostic_details() && unsaved->view().diagnostic_saved,
        "local save retry updates explicit saved status after acknowledgment");
    expect(viewer::lan_message(unsaved->view()).empty(), "confirming or retrying from the incident line never opens a permanent overlay");
    expect(viewer::lan_incident_message(unsaved->view()).find("saved locally") != std::string::npos,
        "saved state never treats an error message as a saved path");
    for (const auto* code : {"EAWR-NET-1020", "EAWR-NET-1021", "EAWR-NET-1022", "EAWR-NET-1023", "EAWR-NET-1024", "EAWR-NET-1027"}) {
        failed.diagnostic_code = code;
        expect(viewer::lan_message(failed).starts_with("Could not rejoin this game.")
            && viewer::lan_message(failed).find("reserved seat") == std::string::npos,
            "credential policy or delivery failures use generic return copy");
    }
    expect(recovered->save_diagnostic_details() && recovered->view().recovery == viewer::LanRecovery::recovered,
        "saving local details preserves recovered command authority");
    expect(viewer::lan_message(recovered->view()).find("already saved automatically") != std::string::npos, "local save has player feedback");
    recovered->acknowledge_recovery();
    expect(recovered->view().recovery == viewer::LanRecovery::none && recovered->view().diagnostic_available
        && recovered->view().desync_tick == 120 && viewer::lan_gameplay_enabled(recovered->view()),
        "acknowledging recovery keeps incident details and gameplay authority");
    expect(viewer::lan_message(recovered->view()).empty(), "acknowledgment clears the overlay without discarding diagnostics");
}

void canonical_join_ping_key() {
    stage = "join endpoint matches lobby ping key";
    for (const auto& [typed, expected] : std::vector<std::pair<std::string, std::string>>{
        {"127.0.0.1", "127.0.0.1:47624"}, {"[::1]:47624", "::1:47624"}}) {
        auto join = make_match(); join->join(typed);
        expect(join->view().remote_endpoint == expected, "join stores the resolved host and explicit default port");
        viewer::LanView measured = join->view(); measured.connected = true;
        net::LinkStats observation; observation.smoothed_rtt = std::chrono::milliseconds(8); observation.sample_count = 1;
        measured.link_stats = observation;
        std::vector<eawr::presentation::ui::LobbyGame> games(1); games.front().address = expected;
        viewer::apply_lan_lobby_ping(games, measured);
        expect(games.front().ping_ms == 8, "typed endpoint updates the corresponding lobby ping row");
        join->cancel();
    }
}

// #6014: what a stranger really reads first from a host whose match runs. After its seat left, the host repairs the closed edge
// (the retained listener) and sends the seat-credential challenge to whoever connects; a lobby joiner must classify that frame.
void running_host_first_frame() {
    stage = "running host first frame";
    net::TcpOptions options; options.build_identity = "running-host-first-frame";
    options.keepalive = std::chrono::milliseconds(20); options.timeout = std::chrono::milliseconds(1000);
    auto host = require(net::TcpTransport::host("127.0.0.1", 0, options));
    auto seat = require(net::TcpTransport::connect("127.0.0.1", host->port(), options));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    const auto until = [&](const auto& done) {
        while (!done()) {
            expect(std::chrono::steady_clock::now() < deadline, "running host frame deadline");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    until([&] { (void)host->poll(); (void)seat->poll(); return host->link(1) == net::LinkState::open && seat->link(0) == net::LinkState::open; });
    seat->cancel(); // the co-op seat quits
    until([&] { (void)host->poll(); return host->link(1) == net::LinkState::closed; });
    net::TcpRejoinAuth auth; auth.match_identity.fill(42); auth.epoch = 1;
    auth.seat_tokens.resize(2); auth.seat_tokens[0].fill(77); auth.seat_tokens[1].fill(77);
    expect(static_cast<bool>(host->repair_closed_links(auth)), "the running host keeps listening for its seat");
    auto stranger = require(net::TcpTransport::connect("127.0.0.1", host->port(), options));
    std::optional<net::Received> first;
    until([&] { (void)host->poll(); first = stranger->poll(); return first.has_value(); });
    expect(first->from == 0 && viewer::lan_host_match_running(first->frame),
        "the first frame a stranger reads from a running host is match traffic, not a lobby frame");
    expect(first->frame.front() == net::rejoin_hello_kind, "and it is the seat-credential challenge");
}

void transport_failure_copy() {
    stage = "legacy transport failure copy";
    {
        auto first = make_match(); first->host(0);
        const auto port = first->view().port;
        expect(port != 0, "first host acquires a port");
        auto second = make_match(); second->host(port);
        expect(second->view().phase == viewer::LanPhase::ended, "occupied port fails without waiting");
        expect(viewer::lan_message(second->view()).find(std::to_string(port)) != std::string::npos,
               "occupied port failure names the port");
    }
    for (const bool version : {false, true}) {
        net::TcpOptions options; options.build_identity = eawr::core::build_identity();
        if (version) ++options.protocol_version; else options.build_identity += "-different";
        auto host = require(net::TcpTransport::host("127.0.0.1", 0, options));
        auto join = make_match();
        std::vector<std::string> diagnostics;
        join->set_diagnostic_logger([&](std::string_view line) { diagnostics.emplace_back(line); });
        join->join("127.0.0.1:" + std::to_string(host->port()));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (join->view().phase != viewer::LanPhase::ended) {
            expect(std::chrono::steady_clock::now() < deadline, "failure copy handshake deadline");
            (void)host->poll(); join->pump_setup({}); std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        expect(viewer::lan_message(join->view()) == (version ? "The other player uses a different network version." :
            "The other player uses a different game build."), "existing mismatch copy remains curated");
        expect(std::any_of(diagnostics.begin(), diagnostics.end(), [&](const auto& line) {
            return line.find(version ? "reason=EAWR-NET-0201" : "reason=EAWR-NET-0202") != std::string::npos;
        }), "real transport refusal reaches the caller logger without losing its reason code");
        expect(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& line) {
            return line.find("event=battle-end") != std::string::npos;
        }), "setup failure has a normal-log terminal reason");
        // The collector must outlive cancellation and any terminal transport drain.
        join->set_diagnostic_logger({});
        auto viewing_host = make_match(); viewing_host->host(0);
        auto client = require(net::TcpTransport::connect("127.0.0.1", viewing_host->view().port, options));
        while (viewing_host->view().reason == viewer::LanReason::none) {
            expect(std::chrono::steady_clock::now() < deadline, "host failure copy handshake deadline");
            (void)client->poll(); viewing_host->pump_setup({}); std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto curated = version ? "The other player uses a different network version." : "The other player uses a different game build.";
        const auto retry = viewing_host->view().phase == viewer::LanPhase::connecting;
        expect(viewer::lan_message(viewing_host->view()) == std::string(curated) + (retry ? " Waiting for a player to join..." : ""),
            "host mismatch and retry retain complete curated sentences");
    }
}

void connect_failure_copy() {
    stage = "connection refusal and deadline copy";
    for (const bool timeout : {false, true}) {
        const auto listener = net::socket::listen("127.0.0.1", 0);
        expect(listener.handle != net::socket::invalid, "failure copy listener");
        struct Guard { net::socket::Handle handle; ~Guard() { net::socket::close(handle); } } listener_guard{listener.handle};
        auto join = make_match(); join->join("127.0.0.1:" + std::to_string(listener.port));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        net::socket::Handle raw = net::socket::invalid;
        while (raw == net::socket::invalid) {
            expect(std::chrono::steady_clock::now() < deadline, "failure copy accept deadline");
            join->pump_setup({}); raw = net::socket::accept(listener.handle);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Guard raw_guard{raw};
        // Deliver the typed diagnostic through the real TCP refusal envelope, then EOF.
        // Socket contracts separately prove that local connect failures produce this code.
        std::vector<std::uint8_t> body{static_cast<std::uint8_t>(net::TcpMessage::refuse)};
        const auto append = [](auto& bytes, std::uint32_t value) {
            for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
        };
        const auto string = [&](const std::string& value) {
            append(body, static_cast<std::uint32_t>(value.size())); body.insert(body.end(), value.begin(), value.end());
        };
        string("EAWR-NET-0209");
        string(timeout ? "Could not connect to any resolved address before the connection deadline." :
            "Could not connect to any resolved address. Check the host and port.");
        std::vector<std::uint8_t> wire; append(wire, static_cast<std::uint32_t>(body.size())); wire.insert(wire.end(), body.begin(), body.end());
        std::size_t written = 0;
        while (written < wire.size()) {
            expect(std::chrono::steady_clock::now() < deadline, "failure copy write deadline");
            const auto io = net::socket::write(raw, std::span<const std::uint8_t>(wire).subspan(written));
            expect(io.status == net::socket::Status::ready || io.status == net::socket::Status::pending, "failure copy wire send");
            written += io.count;
        }
        expect(net::socket::shutdown_write(raw), "failure copy EOF");
        while (join->view().phase != viewer::LanPhase::ended) {
            expect(std::chrono::steady_clock::now() < deadline, "failure copy delivery deadline");
            join->pump_setup({}); std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        expect(viewer::lan_message(join->view()) == (timeout ? "The other player did not respond in time." :
            "The other player refused the connection."), "connect refusal and timeout retain curated copy");
    }
}

void loading_peer_loss_reaches_driver() {
    stage = "peer loss during scene loading";
    auto initial = setup();
    auto host = make_match(), join = make_match();
    host->host(0); join->join("127.0.0.1:" + std::to_string(host->view().port));
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{
        {1, "Rebel", 1, true, {}}, {2, "Empire", 2, true, {}}};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!host->view().connected || !join->view().connected) {
        host->pump_setup(selected); join->pump_setup(selected);
        expect(std::chrono::steady_clock::now() < deadline, "loading loss peers connect");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    host->start(selected); expect(host->take_start().has_value(), "loading loss hands over host");
    join->cancel();
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    eawr::platform::LiveSession::Options options;
    options.workers = 1; options.initially_paused = true;
    options.pacing = eawr::platform::LiveSession::Pacing::real_time;
    options.step_driver = host->driver(initial);
    auto world = require(eawr::platform::LiveSession::start(initial, content(), options));
    while (host->view().phase != viewer::LanPhase::ended) {
        expect(std::chrono::steady_clock::now() < deadline, "loading loss reaches the live driver");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    world->stop();
    expect(world->failure() && host->view().phase == viewer::LanPhase::ended && !viewer::lan_message(host->view()).empty(),
        "a lost peer fails the live driver with readable status");
    host->cancel();
}

void threaded_loading_pair(int abort_side = -1, bool before_accept = false, bool admission_race = false,
    bool console_cheats = false) {
    stage = "threaded loading and review handover";
    auto initial = setup();
    initial.debug_permitted = console_cheats;
    initial.players[0].faction_id = eawr::skirmish::faction_id("Rebel");
    initial.players[1].faction_id = eawr::skirmish::faction_id("Empire");
    initial.players[2].faction_id = eawr::skirmish::faction_id("Underworld");
    std::vector<std::string> traced_checks, ordinary_checks;
    auto host = make_match({}, 3, true), join = make_match({}, 3, true);
    if (abort_side < 0 && !console_cheats) {
        host->set_diagnostic_logger([&](std::string_view line) {
            if (line.find("event=desync-encode ") != line.npos) traced_checks.emplace_back(line);
        });
        join->set_diagnostic_logger([&](std::string_view line) {
            if (line.find("event=desync-encode ") != line.npos) ordinary_checks.emplace_back(line);
        });
    }
    host->host(0); join->join("127.0.0.1:" + std::to_string(host->view().port));
    expect(host->view().mapping.phase == eawr::net::MappingPhase::disabled, "router mapping is opt-in for ordinary hosts");
    auto mapped_view = host->view(); mapped_view.mapping = {eawr::net::MappingPhase::mapped, "203.0.113.7:40000", {}, "Share 203.0.113.7:40000"};
    expect(viewer::lan_message(mapped_view).find("203.0.113.7:40000") != std::string::npos, "host status exposes router endpoint for sharing");
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{
        {1, "Rebel", 1, true, {"fleet-a"}}, {2, "Empire", 2, true, {"fleet-b"}}, {3, "Underworld", 3, false, {"fleet-ai"}}};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    const auto wait = [&](const auto& condition) {
        while (!condition()) {
            expect(std::chrono::steady_clock::now() < deadline, "threaded LAN deadline");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    wait([&] { host->pump_setup(selected); join->pump_setup(selected); return host->view().connected && join->view().connected; });
    host->start(selected); expect(host->take_start().has_value(), "host scene handover");
    if (abort_side < 0) {
        const auto load_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
        while (std::chrono::steady_clock::now() < load_end) {
            join->pump_setup(selected);
            expect(join->view().phase != viewer::LanPhase::ended, "reviewer stays connected while host loads");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    eawr::platform::LiveSession::Options options;
    options.workers = 2; options.initially_paused = true;
    options.pacing = eawr::platform::LiveSession::Pacing::real_time;
    options.measure_phases = abort_side < 0 && !console_cheats;
    options.target_rate = 1000; options.step_driver = host->driver(initial);
    if (console_cheats) {
        // The host's console, once: four orders aimed at other sides, one the wire cannot carry and one the battle refuses.
        options.command_source = [sent = false, player = host->local_player()](const std::uint64_t tick) mutable {
            std::vector<tactical::PlayerCommand> commands;
            if (sent || tick < 60) return commands;
            sent = true;
            const auto amount = static_cast<tactical::TypeId>(5 * sim::math::Fixed::scale);
            const std::vector<tactical::CommandPayload> payloads{
                tactical::BattleCheatPayload{tactical::BattleCheatKind::grant_credits, 2, amount},
                tactical::BattleCheatPayload{tactical::BattleCheatKind::complete, 2, 0},
                tactical::RevealAllPayload{2, false}, tactical::RevealAllPayload{3, false},
                tactical::RevealAllPayload{0, false}, tactical::RevealAllPayload{9, false}};
            for (std::size_t index = 0; index < payloads.size(); ++index) {
                tactical::PlayerCommand command{{tick, player, index}, {}, payloads[index]};
                command.debug = true;
                commands.push_back(std::move(command));
            }
            return commands;
        };
    }
    auto host_world = require(eawr::platform::LiveSession::start(initial, content(), options));
    options.command_source = {};
    wait([&] { join->pump_setup(selected); return join->view().accept_enabled; });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    expect(host_world->completed_tick() == 0, "host sim thread pumps while loading and reviewing");
    if (before_accept) {
        expect(viewer::lan_can_abort(host->view()), "host has an exit during human review");
        if (abort_side == 0) {
            expect(viewer::try_abort_lan(*host, host_world.get()), "host abort closes without a tick");
            wait([&] { join->pump_setup(selected); return join->view().phase == viewer::LanPhase::ended; });
            expect(viewer::try_abort_lan(*join, nullptr), "reviewer can leave after host abort");
        } else {
            join->cancel();
            wait([&] { return host->view().phase == viewer::LanPhase::ended; });
            expect(viewer::try_abort_lan(*host, host_world.get()), "host exits after reviewer leaves");
        }
        expect(host_world->completed_tick() == 0, "review abort never runs a tick");
        return;
    }
    join->accept(); expect(join->take_start().has_value(), "accepted join scene handover");
    if (abort_side < 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        expect(host->view().phase != viewer::LanPhase::ended, "ready host stays connected while joiner loads");
    }
    options.measure_phases = false;
    options.step_driver = join->driver(initial);
    auto join_world = require(eawr::platform::LiveSession::start(initial, content(), options));
    wait([&] { return host_world->failure() || join_world->failure() ||
        (host->view().phase == viewer::LanPhase::barrier && join->view().phase == viewer::LanPhase::barrier); });
    if (abort_side >= 0) {
        auto leaving = abort_side == 0 ? host : join;
        auto remaining = abort_side == 0 ? join : host;
        auto* leaving_world = abort_side == 0 ? host_world.get() : join_world.get();
        auto* remaining_world = abort_side == 0 ? join_world.get() : host_world.get();
        bool aborted{};
        if (admission_race) {
            stage = "abort races real threaded runtime admission";
            std::barrier start(2);
            std::jthread admission([&] { start.arrive_and_wait(); leaving_world->set_paused(false); });
            start.arrive_and_wait();
            aborted = viewer::try_abort_lan(*leaving, leaving_world);
        } else {
            expect(leaving->request_abort(), "reserve loading abort under match lock");
            // Even if the simulation thread wakes before stop(), its reserved abort
            // must prevent setup admission and the first runtime step.
            leaving_world->set_paused(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            aborted = viewer::try_abort_lan(*leaving, leaving_world);
        }
        if (!aborted) {
            expect(admission_race && leaving->view().phase == viewer::LanPhase::running,
                "admission wins atomically and abort refuses to tear down a running stream");
            expect(!leaving_world->failure(), "refused abort keeps its running driver alive");
            return;
        }
        expect(leaving_world->completed_tick() == 0, "an accepted abort cannot race a first runtime step");
        wait([&] { return remaining->view().phase == viewer::LanPhase::ended; });
        expect(remaining->view().reason == viewer::LanReason::peer_left, "remaining peer receives departure");
        expect(viewer::try_abort_lan(*remaining, remaining_world), "remaining loading peer has an exit");
        expect(host_world->completed_tick() == 0 && join_world->completed_tick() == 0,
            "both peers leave before tick zero without simulation advancement");
        return;
    }
    host_world->set_paused(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    expect(host_world->completed_tick() <= 4 && join_world->completed_tick() == 0,
        "one scene ready cannot run beyond the held peer's sealed horizon");
    join_world->set_paused(false);
    wait([&] { return host_world->failure() || join_world->failure() ||
        (host_world->completed_tick() >= 240 && join_world->completed_tick() >= 240); });
    expect(!host_world->failure() && !join_world->failure(), "threaded viewer facade has no simulation error");
    expect(host_world->snapshot_at(240)->sha256() == join_world->snapshot_at(240)->sha256(),
        "threaded peers publish equal tick 240 snapshots across the monitor boundary");
    expect(!viewer::try_abort_lan(*host, host_world.get()) && !viewer::try_abort_lan(*join, join_world.get()),
        "admitted peers cannot abort outside the agreed quit path");
    // Deterministic admission-wins counterpart to the reserved-abort cases:
    // refusal must leave both drivers and the stream usable for another tick.
    wait([&] { return host_world->completed_tick() >= 241 && join_world->completed_tick() >= 241; });
    expect(!host_world->failure() && !join_world->failure(), "refused abort preserves runtime admission");
    if (!console_cheats) {
        host_world->stop(); join_world->stop();
        expect(ordinary_checks.empty(), "the normal network logger alone does not trace encoding");
        expect(traced_checks.size() == host_world->completed_tick() / net::default_hash_exchange_every,
            "one encoding line per completed desync check, none at setup or between checks");
        for (std::size_t i = 0; i < traced_checks.size(); ++i) {
            const auto& line = traced_checks[i];
            expect(line.size() < 256 && line.find_first_of("\r\n") == line.npos, "one bounded line");
            const auto tick = (i + 1) * net::default_hash_exchange_every;
            constexpr std::string_view size_field = " state_bytes=", time_field = " encode_ms=";
            const auto bytes = line.find(size_field);
            const auto ms = line.find(time_field);
            expect(line.find(" tick=" + std::to_string(tick) + " ") != line.npos
                && bytes != line.npos && std::stoull(line.substr(bytes + size_field.size())) > 0
                && ms != line.npos && std::stod(line.substr(ms + time_field.size())) > 0,
                "the check reports its completed tick, encoded byte count and encoding milliseconds");
        }
    }
    if (console_cheats) {
        stage = "console commands against another side over the LAN";
        expect(host->view().phase == viewer::LanPhase::running && join->view().phase == viewer::LanPhase::running,
            "the match goes on after cross-player and refused console commands");
        expect(host->take_console_refusals().size() == 2, "the typist's console hears of each refused command, and only those");
        expect(join->take_console_refusals().empty(), "the other player's console stays quiet");
        host_world->stop(); join_world->stop();
        const auto cheats = [](const tactical::TacticalReplay& replay) {
            return std::count_if(replay.commands.begin(), replay.commands.end(), [](const auto& command) { return command.debug; });
        };
        expect(cheats(host_world->record()) == 4 && cheats(join_world->record()) == 4,
            "every peer's battle took the four commands aimed at other sides");
    }
}

// Ticket E: long sessions. Synthetic tick counts only; nothing here waits for real hours.
static void long_session_contracts() {
    {
        viewer::LanView online;
        online.phase = viewer::LanPhase::running;
        viewer::LanDepartureNotices notices;
        notices.push("Rex left: their connection to Echo failed.", 0);
        online.mesh_notice = notices.text(0);
        const auto incident = viewer::lan_incident_message(online);
        expect(incident == online.mesh_notice, "the battle shows the confirmed named pair-loss notice exactly once");
        expect(notices.text(viewer::LanDepartureNotices::display_ms - 1) == incident, "the departure notice remains readable briefly");
        online.mesh_notice = notices.text(viewer::LanDepartureNotices::display_ms);
        expect(viewer::lan_incident_message(online).empty(), "a later frame has no expired departure banner");
        expect(notices.text(viewer::LanDepartureNotices::display_ms + 1).empty(), "the incident history cannot republish an expired notice");
        notices.push("Quinn left: their connection to Echo failed.", 20000);
        expect(notices.text(20000).find("Quinn") != std::string::npos && notices.text(20000).find("Rex") == std::string::npos,
            "a later departure shows only its new notice");
        online.phase = viewer::LanPhase::ended;
        online.recovery = viewer::LanRecovery::rejoin_failed;
        online.diagnostic_code = "EAWR-NET-1778";
        online.message = "Connection to Echo could not be restored. You have left the match.";
        const auto ended = viewer::lan_message(online);
        expect(ended.starts_with(online.message), "a final named mesh decision is not hidden by generic recovery text");
        const auto code_at = ended.find(online.diagnostic_code);
        expect(code_at != std::string::npos && ended.find(online.diagnostic_code, code_at + 1) == std::string::npos,
            "the final mesh code is shown once");
        net::GnsPairDiagnostic pair;
        pair.phase = net::GnsPairPhase::signalling;
        expect(viewer::online_pair_message(pair) == "Connecting", "a forming pair is not called connected");
        pair.phase = net::GnsPairPhase::open; pair.route = net::GnsRoute::relayed;
        expect(viewer::online_pair_message(pair) == "Connected through relay", "an established relay is explained");
        pair.phase = net::GnsPairPhase::failed; pair.relay_offered = true;
        expect(viewer::online_pair_message(pair).find("relay was offered") != std::string::npos, "a failed pair says whether relay was offered");
        pair.relay_offered = false;
        expect(viewer::online_pair_message(pair).find("no relay was available") != std::string::npos, "an unoffered relay is never claimed attempted");
        const std::array repair_phases{
            std::pair{net::GnsPairPhase::refreshing, "Refreshing room credentials"},
            std::pair{net::GnsPairPhase::repairing, "Restoring connection"},
            std::pair{net::GnsPairPhase::authenticating, "Checking restored connection"}};
        for (const auto& [phase, expected] : repair_phases) {
            pair.phase = phase;
            expect(viewer::online_pair_message(pair) == expected, "each repair phase has its exact curated text");
        }
        const std::array repair_causes{"Connection repair is unavailable", "Room credentials could not be refreshed",
            "Restored connection could not be authenticated", "Connection repair timed out", "Retained game data could not be restored"};
        const std::array terminal_causes{"Connection repair is unavailable. You have left the match.",
            "The online service could not restore your connection. You have left the match.",
            "The returning connection could not be authenticated. You have left the match.",
            "The connection could not be restored in time. You have left the match.",
            "The connection could not catch up within the recovery limit. You have left the match."};
        for (unsigned code = 1790; code <= 1794; ++code) {
            pair.phase = net::GnsPairPhase::lost; pair.code = code;
            expect(viewer::online_pair_message(pair) == repair_causes[code - 1790], "each pair repair failure has its exact curated cause");
            expect(viewer::online_mesh_failure_text("EAWR-NET-" + std::to_string(code)) == terminal_causes[code - 1790],
                "each terminal repair failure has its exact cause, including unavailable 1790");
        }
        eawr::testing::FakeNetwork failed_delivery(3);
        failed_delivery.fail_send = [](auto, auto, auto) { return true; };
        eawr::testing::FakeTransport delivery_stream(failed_delivery, 0);
        auto repair_offer = offer(); repair_offer.recovery.reconnect = false;
        repair_offer.setup = require(net::encode_skirmish_setup(human_setup(3)));
        repair_offer.seats.push_back({2, sim::SeatId{12}, 3});
        net::LanReconnectCredentials credentials;
        const auto delivery = credentials.provide_mesh_repair(repair_offer, delivery_stream);
        expect(!delivery && delivery.error().code == "EAWR-NET-1022", "a real admitted-stream send failure reports transient credential delivery");
        bool room_open = true;
        std::vector<std::string> start_actions;
        const auto feedback = [&](const eawr::core::Diagnostic& error) { start_actions.push_back("feedback:" + error.code); };
        const auto end_room = [&](const eawr::core::Diagnostic& error) { room_open = false; start_actions.push_back("end:" + error.code); };
        viewer::handle_online_start_failure(delivery.error(), feedback, end_room);
        expect(room_open && start_actions == std::vector<std::string>{"feedback:EAWR-NET-1022"},
            "transient Start delivery failure keeps the host room open and reaches lobby feedback");
        start_actions.clear();
        eawr::core::Diagnostic entropy_failure; entropy_failure.code = "EAWR-NET-1021";
        viewer::handle_online_start_failure(entropy_failure, feedback, end_room);
        expect(!room_open && start_actions == std::vector<std::string>{"feedback:EAWR-NET-1021", "end:EAWR-NET-1021"},
            "OS entropy failure reaches feedback before terminal cleanup");
        online.phase = viewer::LanPhase::reconnecting; online.recovery = viewer::LanRecovery::held;
        online.online_capacity = 9; online.reconnect_enabled = false; online.diagnostic_code.clear();
        online.message = "Connection to Echo: Checking restored connection. Play is paused.";
        const auto repairing = viewer::lan_message(online);
        expect(repairing == online.message && repairing.find("Incident cap") == std::string::npos,
            "the named mesh hold keeps its message without unrelated returning-seat policy timers");
        expect(!viewer::lan_gameplay_enabled(online) && viewer::lan_recovery_audio_suppressed(online), "a mesh hold gates inputs and audio");
        expect(viewer::online_refusal_text({}, {}, 8, true) != viewer::online_refusal_text({}, {}, 8, false),
            "newcomer refusals preserve whether relay was offered at nine seats");
        net::LobbyChat posted; posted.text = "Rex could not connect to Echo and was not admitted.";
        net::LobbyNotice notice; notice.reason = net::LobbyReason::pair_unreachable;
        notice.message = posted.text + " " + net::lobby_diagnostic(notice.reason, "").code;
        expect(viewer::lan_notice_in_chat(notice, {posted}), "the host's pair refusal already in chat is not shown twice");
        expect(!viewer::lan_notice_in_chat(notice, {}), "a notice without its broadcast remains visible");
        notice.reason = net::LobbyReason::kicked;
        expect(!viewer::lan_notice_in_chat(notice, {posted}), "ordinary removal notices are not suppressed");
    }
    constexpr std::uint64_t rate = tactical::logical_frames_per_second;
    const auto ticks_after = [](std::uint64_t hours) { return hours * 3600U * rate; };
    // The net cap equals the simulation's own cap: one agreed final tick count bounds both, so a session can
    // never be offered more ticks than the sim, its replay and its checkpoints can hold.
    expect(net::max_session_ticks == tactical::max_ticks, "net session cap equals the tactical sim cap");
    expect(ticks_after(1) < net::max_session_ticks && ticks_after(4) < net::max_session_ticks, "1 h and 4 h of play fit under the cap");
    expect(ticks_after(12) > net::max_session_ticks && net::max_session_ticks / (3600U * rate) == 9, "12 h of play exceeds it: the cap is 9 h 15 min at the logical rate");
    for (const auto ticks : {std::uint64_t{1}, ticks_after(1), ticks_after(4), net::max_session_ticks}) {
        auto selected = offer(); selected.final_tick_count = ticks;
        expect(static_cast<bool>(net::encode_setup_offer(selected)), "an offer up to the cap is encodable");
    }
    for (const auto ticks : {std::uint64_t{0}, ticks_after(12), net::max_session_ticks + 1}) {
        auto selected = offer(); selected.final_tick_count = ticks;
        expect(!net::encode_setup_offer(selected), "an offer outside 1..cap is refused before it reaches a peer");
    }
    // Match-length warning: silent until 15 minutes before the end, then a curated message with a typed code.
    const auto end = net::max_session_ticks;
    expect(viewer::match_length_notice(end - 15U * 60U * rate - 1U, end).empty(), "no length warning before the last 15 minutes");
    const auto warning = viewer::match_length_notice(end - 15U * 60U * rate, end);
    expect(warning.find("15 min") != std::string::npos && warning.find("EAWR-NET-1738") != std::string::npos, "length warning names minutes and the code");
    expect(viewer::match_length_notice(end - 1, end).find("1 min") != std::string::npos, "last tick rounds up to one minute");
    expect(viewer::match_length_notice(end, end).empty() && viewer::match_length_notice(0, 0).empty(), "no warning at or after the end");
    // A refused newcomer's own text names the player it could not reach (owner decision 1): the host's closed notice cannot
    // reach a seat whose transport is already fatal, so the newcomer composes it from the roster it saw.
    {
        std::vector<net::LobbySeat> seats(3);
        seats[0].peer = 0; seats[0].selection.name = "Host";
        seats[1].peer = 2; seats[1].selection.name = "Rex";
        expect(viewer::online_refusal_name(seats, 2) == "Rex", "the unreachable player is named from the newcomer's roster");
        expect(viewer::online_refusal_name(seats, 5) == "another player in this room", "an unknown slot falls back to the generic name");
        expect(net::mesh_newcomer_refusal_text(viewer::online_refusal_name(seats, 2), true).find("Rex") != std::string::npos,
            "the refusal text carries the name");
        // A refusal that overtakes the admission snapshot: the newcomer holds no roster, the host stream still queues one.
        net::LobbySnapshot snapshot; snapshot.room = "room"; snapshot.capacity = 4;
        snapshot.seats.resize(2);
        snapshot.seats[0].peer = 0; snapshot.seats[0].seat = sim::SeatId{1}; snapshot.seats[0].player = 1; snapshot.seats[0].selection.name = "Host";
        snapshot.seats[1].peer = 2; snapshot.seats[1].seat = sim::SeatId{2}; snapshot.seats[1].player = 2; snapshot.seats[1].selection.name = "Rex";
        const auto snapshot_frame = net::encode_lobby_frame(snapshot);
        expect(snapshot_frame.has_value(), "the snapshot frame encodes");
        const std::vector<net::Received> queued_snapshot{{0, snapshot_frame.value()}};
        expect(viewer::online_refusal_text(queued_snapshot, {}, 2, true).find("Rex") != std::string::npos,
            "a newcomer without a roster still names the player from the queued admission snapshot");
        expect(viewer::online_refusal_text({}, {}, 2, true).find("another player in this room") != std::string::npos,
            "nothing queued and no roster: the generic name");
        expect(viewer::online_refusal_text({}, seats, 2, true).find("Rex") != std::string::npos, "a roster seen earlier names the player");
        // The frame the host really sends: LobbySession::refuse_unreachable removes the newcomer with a LobbyClosed whose text is
        // mesh_newcomer_refusal_text (lobby_session_tests pins that); the newcomer shows the host's words verbatim.
        net::LobbyClosed closed; closed.room = "room"; closed.revision = 2; closed.reason = net::LobbyReason::pair_unreachable;
        closed.message = net::mesh_newcomer_refusal_text("Quinn", true);
        const auto closed_frame = net::encode_lobby_frame(closed);
        expect(closed_frame.has_value(), "the host's refusal frame encodes");
        const std::vector<net::Received> queued_notice{{0, snapshot_frame.value()}, {0, closed_frame.value()}};
        const auto from_host = viewer::online_refusal_text(queued_notice, {}, 2, true);
        expect(from_host == closed.message && from_host.find("Quinn") != std::string::npos && from_host.find("Rex") == std::string::npos,
            "the host's own closed notice wins over the roster");
        expect(viewer::online_refusal_text({{1, closed_frame.value()}}, {}, 2, true).find("another player in this room") != std::string::npos,
            "a notice that did not come from the host is not trusted");
        net::LobbyClosed other_reason = closed; other_reason.reason = net::LobbyReason::host_closed;
        expect(viewer::online_refusal_text({{0, net::encode_lobby_frame(other_reason).value()}}, {}, 2, true).find("Quinn") == std::string::npos,
            "only a pair-unreachable notice is shown as the refusal");
    }
    // #6014: a stranger dialling a running host reads match traffic first, not a lobby snapshot; it is told in words.
    {
        const std::vector<std::uint8_t> proof{net::rejoin_hello_kind, 0, 0, 0}, input{net::sealed_batch_kind, 1};
        expect(viewer::lan_host_match_running(proof) && viewer::lan_host_match_running(input),
            "rejoin proofs and lockstep input mean the host's match is running");
        net::LobbyClosed closing; closing.room = "room"; closing.revision = 2; closing.reason = net::LobbyReason::host_closed; closing.message = "closed";
        net::LobbySnapshot first; first.room = "room"; first.capacity = 4;
        first.seats.resize(2);
        first.seats[0].peer = 0; first.seats[0].seat = sim::SeatId{1}; first.seats[0].player = 1; first.seats[0].selection.name = "Host";
        first.seats[1].peer = 2; first.seats[1].seat = sim::SeatId{2}; first.seats[1].player = 2; first.seats[1].selection.name = "Rex";
        const auto first_frame = net::encode_lobby_frame(first), closing_frame = net::encode_lobby_frame(closing);
        expect(first_frame.has_value() && closing_frame.has_value(), "the lobby frames encode");
        expect(!viewer::lan_host_match_running(first_frame.value()) && !viewer::lan_host_match_running(closing_frame.value()),
            "lobby frames are not match traffic");
        expect(!viewer::lan_host_match_running({}), "an empty frame stays malformed");
        expect(std::string(viewer::lan_match_running_refusal).find("already running") != std::string::npos
            && std::string(viewer::lan_match_running_refusal).find("EAWR") == std::string::npos, "the refusal is plain words");
        // What the joiner is shown: set_failure keeps a 1600-range LAN refusal's own message and its code, and lan_message adds
        // the code once under it (the support hook every network error carries).
        const auto refusal = net::lobby_diagnostic(net::LobbyReason::frozen, viewer::lan_match_running_refusal);
        viewer::LanView shown;
        shown.phase = viewer::LanPhase::ended; shown.reason = viewer::LanReason::refused;
        shown.message = refusal.message; shown.diagnostic_code = refusal.code;
        const auto text = viewer::lan_message(shown);
        expect(text == std::string(viewer::lan_match_running_refusal) + "\n" + refusal.code,
            "the joiner sees the plain sentence with its code once underneath");
        expect(text.find("authoritative") == std::string::npos && text.find("EAWR-NET-1600") == std::string::npos,
            "the old malformed-lobby wording is gone");
    }
    // Service lease warning: a renewable lease is silent until its last two minutes; a final lease warns earlier.
    const auto now = std::chrono::steady_clock::now();
    net::GnsSessionLease lease; lease.renewable = true; lease.ends = now + std::chrono::minutes(30);
    expect(viewer::online_lease_notice({}, now).empty() && viewer::online_lease_notice(lease, now).empty(), "healthy renewable lease shows nothing");
    lease.ends = now + std::chrono::seconds(90);
    expect(viewer::online_lease_notice(lease, now).find("EAWR-NET-1735") != std::string::npos, "renewal in progress is shown near the end");
    lease.last_refusal = "EAWR-NET-1733";
    expect(viewer::online_lease_notice(lease, now).find("EAWR-NET-1733") != std::string::npos, "failed renewal is shown with its code");
    lease.ends = now + std::chrono::minutes(10);
    expect(viewer::online_lease_notice(lease, now).find("EAWR-NET-1733") != std::string::npos, "failed renewal is visible before the last two minutes");
    lease.last_refusal.clear();
    lease.renewable = false; lease.ends = now + std::chrono::minutes(40);
    expect(viewer::online_lease_notice(lease, now).empty(), "final lease is quiet while far from its end");
    lease.ends = now + std::chrono::minutes(10);
    const auto final_notice = viewer::online_lease_notice(lease, now);
    expect(final_notice.find("10 min") != std::string::npos && final_notice.find("EAWR-NET-1730") != std::string::npos, "final lease warns with minutes and the code");
    for (const bool renewable : {false, true}) {
        lease.renewable = renewable; lease.ends = now - std::chrono::seconds(1);
        const auto ended = viewer::online_lease_notice(lease, now, renewable ? "EAWR-NET-1731" : "EAWR-NET-1730");
        expect(ended.find("service session has ended") != std::string::npos && ended.find("being renewed") == std::string::npos,
            "A stale lease and failed endpoint never promise renewal");
        expect(ended.find(renewable ? "EAWR-NET-1731" : "EAWR-NET-1730") != std::string::npos, "Ended session preserves its curated ending code");
        expect(viewer::online_lease_notice(lease, now).find("has ended") != std::string::npos, "Expiry alone ends the notice even before endpoint failure");
    }
    lease.ends = now + std::chrono::minutes(30);
    expect(viewer::online_lease_notice(lease, now, "EAWR-NET-1528").find("has ended") != std::string::npos,
        "Endpoint failure is visible even when the stale lease still has time left");
    const auto paired = now - std::chrono::hours(24);
    net::GnsTurnCredentials turn{"turn:127.0.0.1:3478", "private-user", "private-password", std::chrono::hours(24) + std::chrono::minutes(16)};
    expect(viewer::online_credential_notice({}, paired, now).empty() && viewer::online_credential_notice(turn, paired, now).empty(),
        "No relay warning without credentials or before the last 15 minutes");
    const auto first_credential_warning = viewer::online_credential_notice(turn, paired, now + std::chrono::minutes(1));
    const auto urgent_credential_warning = viewer::online_credential_notice(turn, paired, now + std::chrono::minutes(14));
    expect(first_credential_warning.find("15 min") != std::string::npos && first_credential_warning.find("EAWR-NET-1736") != std::string::npos,
        "Relay credential warning begins at 15 minutes independently of a renewed healthy lease");
    expect(urgent_credential_warning.find("2 min") != std::string::npos && urgent_credential_warning.find("about to") != std::string::npos,
        "Relay credential warning escalates at two minutes");
    expect(!viewer::online_relay_allocation_ended(viewer::LanReason::peer_left, turn, paired, now + std::chrono::minutes(16) - std::chrono::seconds(1))
        && viewer::online_relay_allocation_ended(viewer::LanReason::peer_left, turn, paired, now + std::chrono::minutes(16)), "1737 mapping begins exactly at the credential boundary");
    expect(!viewer::online_relay_allocation_ended(viewer::LanReason::cancelled, turn, paired, now + std::chrono::minutes(20))
        && !viewer::online_relay_allocation_ended(viewer::LanReason::peer_left, {}, paired, now + std::chrono::minutes(20)), "1737 requires peer loss and relay credentials");
    for (const auto& text : {warning, final_notice, first_credential_warning, urgent_credential_warning}) {
        expect(text.find("token") == std::string::npos && text.find("password") == std::string::npos && text.find("turn:") == std::string::npos && text.find("private-user") == std::string::npos,
            "notices carry no credentials or service addresses");
    }
}
}
using namespace viewer_lan_test;

static void deferred_content_start_contract() {
    stage = "deferred skirmish content recheck handoff";
    const auto initial = human_setup(2);
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map; selected.match = initial.skirmish->match; selected.seed = initial.seed;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 1, true, {}, 0}, {2, "Empire", 2, true, {}, 1}};
    eawr::skirmish::SetupMap map; map.path = *selected.map; map.metadata.capacity = 2;
    map.metadata.new_markers = true; map.metadata.start_positions.emplace(3);
    map.teams = {{1, {"Rebel"}, 1}, {2, {"Empire"}, 1}};
    const viewer::LanLobbyBuilder builder = [initial](const auto& options) {
        auto built = initial; built.seed = options.seed.value_or(initial.seed); built.skirmish->match = *options.match;
        for (const auto& slot : *options.slots) {
            built.players[slot.slot - 1].faction_id = eawr::skirmish::faction_id(slot.faction);
            built.players[slot.slot - 1].team_id = slot.team;
            built.skirmish->slots[slot.slot - 1].colour_index = slot.colour_index;
        }
        return eawr::core::Result<tactical::TacticalSetup>::success(std::move(built));
    };
    std::promise<void> release;
    const auto gate = release.get_future().share();
    auto reads = std::make_shared<std::atomic<unsigned>>(0);
    std::promise<void> guest_release;
    const auto guest_gate = guest_release.get_future().share();
    auto guest_reads = std::make_shared<std::atomic<unsigned>>(0);
    eawr::core::PreparedContentIdentity content(sim::identity_domain("admission", "same").digest);
    content.layers.push_back({"Fixture", sim::identity_domain("layer", "same").digest});
    auto host = make_match(), guest = make_match();
    host->configure_skirmish_content([content, reads, gate] {
        if (reads->fetch_add(1) != 0) gate.wait();
        return eawr::core::Result<eawr::core::PreparedContentIdentity>::success(content);
    });
    guest->configure_skirmish_content([content, guest_reads, guest_gate] {
        if (guest_reads->fetch_add(1) != 0) guest_gate.wait();
        return eawr::core::Result<eawr::core::PreparedContentIdentity>::success(content);
    });
    host->configure_lobby("Host", 0, {map}, builder); guest->configure_lobby("Guest", 1, {map}, builder);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    const auto pump = [&] { host->pump_setup(selected); guest->pump_setup({}); };
    const auto wait = [&](const auto& predicate) {
        while (!predicate()) {
            expect(std::chrono::steady_clock::now() < deadline, "deferred content Start deadline");
            pump(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    host->host(0); wait([&] { return host->lobby_state().has_value(); });
    guest->join("127.0.0.1:" + std::to_string(host->view().port));
    wait([&] { return guest->lobby_state() && host->lobby_state()->snapshot.seats.size() == 2
        && guest->lobby_state()->snapshot == host->lobby_state()->snapshot && !guest->lobby_state()->identity_pending; });
    expect(host->lobby_ready(true) && guest->lobby_ready(true), "equal admission content can Ready");
    wait([&] { return host->view().start_enabled; });
    host->start(selected);
    for (unsigned i = 0; i < 10; ++i) {
        pump();
        expect(!host->take_start() && host->lobby_state()->snapshot.phase == net::LobbyPhase::staging,
            "a pending recheck never hands an uncreated setup to the live driver");
    }
    {
        // A skirmish Start waiting on the content check tells the room so, never the campaign text.
        bool checking = false, campaign = false;
        for (const auto* peer : {host.get(), guest.get()}) {
            const auto state = peer->lobby_state();
            for (const auto& line : state->chat) {
                checking = checking || line.text.find("Checking mod content before Start.") != std::string::npos;
                campaign = campaign || line.text.find("preparing the campaign") != std::string::npos;
            }
        }
        expect(checking && !campaign, "a pending skirmish Start posts the content-check text, not the campaign text");
    }
    wait([&] { return reads->load() >= 2; });
    expect(host->lobby_ready(false), "Unready cancels the pending content check attempt");
    expect(host->lobby_ready(true), "the same choices can Ready after cancellation");
    wait([&] { return host->view().start_enabled; });
    host->start(selected);
    wait([&] { return reads->load() >= 3; });
    expect(!host->take_start(), "a retry starts a fresh content read instead of reusing the cancelled attempt");
    release.set_value();
    std::optional<eawr::skirmish::FixtureOptions> started;
    wait([&] { started = host->take_start(); return started.has_value(); });
    expect(host->lobby_state()->snapshot.phase == net::LobbyPhase::starting,
        "a resumed recheck publishes frozen setup before host handoff");
    wait([&] { return guest->lobby_state()->snapshot.phase == net::LobbyPhase::starting; });
    for (unsigned i = 0; i < 10; ++i) {
        pump();
        expect(!guest->take_start(), "the guest also waits for its own recheck and setup before handoff");
    }
    guest_release.set_value();
    wait([&] { return guest->take_start().has_value(); });
    guest->cancel(); host->cancel();
}

static void admission_content_contracts() {
    const auto refused = net::lobby_diagnostic(net::LobbyReason::setup_failed,
        "mod content/order differs at layer 1: Build version mod; host abcdef01 vs you abcdef02; update the Workshop item 123 on both PCs");
    expect(viewer::online_start_failure_text(refused, viewer::LanReason::refused, false) == refused.message,
        "online skirmish content refusal retains both values and Workshop hint in player text");
    const auto missing_map = net::lobby_missing_map_diagnostic("data/art/maps/test.ted");
    expect(viewer::online_start_failure_text(missing_map, viewer::LanReason::refused, false) == missing_map.message,
        "online skirmish retains the selected-map refusal");
    const auto root = std::filesystem::temp_directory_path() / ("eawr-room-content-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path root; ~Cleanup() { eawr::testing::remove_temp_directory(root); } } cleanup{root};
    for (const auto* copy : {"host", "guest"}) {
        std::filesystem::create_directories(root / copy / "xml");
        std::filesystem::create_directories(root / copy / "scripts");
        std::filesystem::create_directories(root / copy / "art/maps");
        std::ofstream(root / copy / "xml/unit.xml") << "<Unit speed=\"1\"/>";
        std::ofstream(root / copy / "scripts/test.lua") << "return 1";
        std::ofstream(root / copy / "art/maps/test.ted") << "map bytes";
    }
    eawr::skirmish::SetupMap map; map.path = "data/art/maps/test.ted";
    const std::array maps{map};
    const auto identify = [&](const char* copy, const std::string& label, std::span<const eawr::skirmish::SetupMap> available) {
        const std::array specs{eawr::vfs::MountSpec{"local-path-key", root / copy, "data", {}}};
        auto filesystem = require(eawr::vfs::Vfs::mount(specs));
        return require(viewer::skirmish_room_content(filesystem, available, {label}));
    };
    const auto host = identify("host", "Fixture (Workshop 123)", maps);
    const auto same = identify("guest", "A different local profile name", maps);
    expect(host.digest == same.digest && host.layers[0].digest == same.layers[0].digest,
        "equal effective bytes have equal identities across locations and diagnostic names");
    std::ofstream(root / "guest/xml/unit.xml") << "<Unit speed=\"2\"/>";
    expect(identify("guest", "Fixture", maps).digest != host.digest, "changed XML refuses before the unit/start setup is built");
    std::ofstream(root / "guest/xml/unit.xml") << "<Unit speed=\"1\"/>";
    std::ofstream(root / "guest/scripts/test.lua") << "return 2";
    expect(identify("guest", "Fixture", maps).digest != host.digest, "changed effective Lua is an admission difference");
    std::ofstream(root / "guest/scripts/test.lua") << "return 1";
    std::ofstream(root / "guest/art/maps/test.ted") << "changed map";
    std::ofstream(root / "guest/art/maps/extra.ted") << "extra map";
    eawr::skirmish::SetupMap extra; extra.path = "data/art/maps/extra.ted";
    const std::array guest_maps{map, extra};
    const auto different_maps = identify("guest", "Fixture", guest_maps);
    expect(different_maps.digest == host.digest && static_cast<bool>(net::validate_lobby_content(host, different_maps)),
        "an extra and a changed unselected map leave room admission compatible");
    eawr::testing::FakeNetwork network(2);
    eawr::testing::FakeTransport host_transport(network, 0), guest_transport(network, 1);
    net::LobbyHooks host_hooks, guest_hooks;
    const auto init_hooks = [](net::LobbyHooks& hooks) {
        hooks.validate = [](const auto&, bool) { return eawr::core::Result<void>::success(); };
        hooks.offer = [](const auto&, const auto&) {
            return eawr::core::Result<net::SetupOffer>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "not started"));
        };
        hooks.setup = [](auto&, const auto&) {
            return eawr::core::Result<net::LobbySetupContext>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "not started"));
        };
        hooks.remove_peer = [](auto, auto) {};
    };
    init_hooks(host_hooks); init_hooks(guest_hooks);
    host_hooks.admission_content = host; guest_hooks.admission_content = different_maps;
    auto host_room = require(net::LobbySession::host(host_transport, "map-fixture", 2,
        {"Host", "Empire", 0, 1, 1}, 1, {"data/art/maps/test.ted", {0}}, host_hooks));
    auto guest_room = require(net::LobbySession::join(guest_transport, "map-fixture", 0, guest_hooks));
    require(host_room.admit(1, "guest", {"Guest", "Rebel", 1, 2, 2}, 2, host_room.snapshot().revision));
    for (unsigned i = 0; i < 3; ++i) { ++network.round; require(host_room.pump(network.round)); require(guest_room.pump(network.round)); }
    expect(guest_room.snapshot().seats.size() == 2 && !guest_room.notice(),
        "a guest with a different map collection is admitted to the room");
    eawr::testing::FakeNetwork missing_network(2);
    eawr::testing::FakeTransport missing_host(missing_network, 0), missing_guest(missing_network, 1);
    auto missing_hooks = guest_hooks;
    missing_hooks.validate = [missing_map](const auto&, bool) { return eawr::core::Result<void>::failure(missing_map); };
    auto missing_room_host = require(net::LobbySession::host(missing_host, "missing-map", 2,
        {"Host", "Empire", 0, 1, 1}, 1, {"data/art/maps/test.ted", {0}}, host_hooks));
    auto missing_room_guest = require(net::LobbySession::join(missing_guest, "missing-map", 0, missing_hooks));
    require(missing_room_host.admit(1, "guest", {"Guest", "Rebel", 1, 2, 2}, 2, missing_room_host.snapshot().revision));
    require(missing_room_guest.pump(++missing_network.round));
    require(missing_room_host.pump(++missing_network.round));
    const auto missing_result = missing_room_guest.pump(++missing_network.round);
    expect(!missing_result && missing_result.error().message == missing_map.message
        && missing_result.error().code != "EAWR-NET-1609" && missing_result.error().code != "EAWR-NET-1760",
        "a missing selected map returns its own refusal at admission");
    expect(missing_room_host.notice() && missing_room_host.notice()->message == "Guest: " + missing_map.message
        && missing_room_host.snapshot().seats.size() == 1, "the host is told which player lacks which map");
    std::filesystem::remove(root / "guest/art/maps/test.ted");
    expect(identify("guest", "Fixture", {}).digest == host.digest, "a different local map list does not affect room admission");
    deferred_content_start_contract();
}

static void load_transport_pump_contracts() {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    struct Pair {
        viewer::lan_detail::BufferedTransport host;
        std::unique_ptr<net::TcpTransport> peer, extra;
        explicit Pair(bool three_seats = false) {
            net::TcpOptions options; options.build_identity = "load-pump-test";
            if (three_seats) options.peers = 3;
            options.keepalive = 50ms; options.timeout = 1000ms;
            auto listener = require(net::TcpTransport::host("127.0.0.1", 0, options));
            const auto port = listener->port();
            host.tcp = std::make_unique<viewer::MatchTransport>(std::move(listener));
            const auto connect = [&](net::PeerIndex seat) {
                options.seat = seat;
                return require(net::TcpTransport::connect("127.0.0.1", port, options));
            };
            peer = connect(1);
            if (three_seats) extra = connect(2);
            const auto deadline = Clock::now() + 5s;
            do {
                (void)host.tcp->poll(); (void)peer->poll();
                if (extra) (void)extra->poll();
                if (host.tcp->link(1) == net::LinkState::open && peer->link(0) == net::LinkState::open
                    && (!extra || (host.tcp->link(2) == net::LinkState::open && extra->link(0) == net::LinkState::open))) return;
                expect(Clock::now() < deadline, "load pump pair connects");
                std::this_thread::sleep_for(1ms);
            } while (true);
        }
    };
    {
        Pair room(true);
        // Seed the handover just below one sender's share so the native receive queue
        // never has to overflow. Interleave another seat's reports with that backlog.
        const std::vector<std::uint8_t> payload(1024 * 1024, 7);
        std::vector<std::vector<std::uint8_t>> reports;
        for (unsigned i = 0; i < 7; ++i) {
            room.host.pending.push_back({2, payload});
            net::MeshLinkReport report;
            report.revision = i;
            reports.push_back(require(net::encode_mesh_report(report, 0, 3)));
            room.host.pending.push_back({1, reports.back()});
            room.host.pending_bytes += payload.size() + reports.back().size();
        }
        viewer::lan_detail::LoadTransportPump pump(room.host);
        expect(static_cast<bool>(room.extra->send(0, payload)), "queue the frame crossing the sender's loading budget");
        const auto deadline = Clock::now() + 5s;
        while (room.extra->link(0) == net::LinkState::open && Clock::now() < deadline) {
            (void)room.peer->poll(); (void)room.extra->poll();
            std::this_thread::sleep_for(1ms);
        }
        pump.stop();
        expect(!pump.failure(), "one sender cannot fail the loading handover");
        expect(room.host.link(2) == net::LinkState::closed && room.extra->link(0) == net::LinkState::closed,
            "exceeding the loading budget closes the sender's link");
        expect(room.host.link(1) == net::LinkState::open && room.peer->link(0) == net::LinkState::open,
            "the other seat stays connected");
        for (const auto& report : reports) {
            const auto received = room.host.poll();
            expect(received && received->from == 1 && received->frame == report, "other seat's reports retain their order");
        }
        expect(room.host.pending_bytes == 0 && !room.host.poll(), "discarded frames leave no backlog or byte charge");
    }
    {
        Pair pair;
        viewer::lan_detail::LoadTransportPump pump(pair.host);
        net::MeshLinkReport report;
        std::vector<std::vector<std::uint8_t>> expected;
        const auto started = Clock::now();
        for (std::uint64_t revision = 0; revision < 320; ++revision) {
            report.revision = revision;
            expected.push_back(require(net::encode_mesh_report(report, 0, 3)));
            expect(static_cast<bool>(pair.peer->send(0, expected.back())), "ready peer queues a mesh report");
            (void)pair.peer->poll();
            std::this_thread::sleep_for(10ms);
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started);
        expect(elapsed > 1000ms && pair.peer->link(0) == net::LinkState::open,
            "ready peer remains connected while loading exceeds timeout");
        std::cout << "loading reports=" << expected.size() << " bytes=" << expected.front().size()
                  << " elapsed_ms=" << elapsed.count() << '\n';
        // Flush the final report and give the sole loading owner a chance to read it.
        for (unsigned i = 0; i < 20; ++i) { (void)pair.peer->poll(); std::this_thread::sleep_for(10ms); }
        pump.stop();
        expect(!pump.failure(), "loading pump did not fail");
        for (const auto& sent : expected) {
            auto received = pair.host.poll();
            expect(received && received->frame == sent, "handover replays every report in order");
        }
    }
    {
        Pair pair;
        viewer::lan_detail::LoadTransportPump pump(pair.host);
        pair.peer.reset();
        std::this_thread::sleep_for(1800ms);
        pump.stop();
        expect(!pump.failure(), "peer loss is left for the next transport owner");
        expect(pair.host.link(1) == net::LinkState::closed, "the next owner observes the closed link");
    }
    {
        Pair pair;
        const auto start = Clock::now();
        { viewer::lan_detail::LoadTransportPump pump(pair.host); }
        expect(Clock::now() - start < 1s, "cancelling load joins the transport worker");
        (void)pair.host.tcp->poll(); // ownership returned to this thread
    }
    // A slow local derivation (the campaign session build) on the thread that owns the stream. The peer polls and
    // sends throughout, as a live lobby does; the fake load is far past the 1 s link timeout.
    const auto slow_load = [](Pair& pair, std::vector<std::vector<std::uint8_t>>& sent, bool fail) {
        net::MeshLinkReport report;
        const auto until = Clock::now() + 2500ms;
        for (std::uint64_t revision = 0; Clock::now() < until; ++revision) {
            report.revision = revision;
            sent.push_back(require(net::encode_mesh_report(report, 0, 3)));
            if (revision % 10 == 0) (void)pair.peer->send(0, sent.back());
            else sent.pop_back();
            (void)pair.peer->poll();
            std::this_thread::sleep_for(10ms);
        }
        if (fail) {
            eawr::core::Diagnostic failure; failure.code = "EAWR-TEST-0042"; failure.message = "fake build failed";
            return eawr::core::Result<int>::failure(std::move(failure));
        }
        return eawr::core::Result<int>::success(7);
    };
    {   // Control: without the pump the same load drops the link. This is the campaign-start bug.
        Pair pair;
        std::vector<std::vector<std::uint8_t>> sent;
        const auto loaded = slow_load(pair, sent, false);
        expect(loaded && pair.peer->link(0) == net::LinkState::closed,
            "control: an unserviced stream times out during a slow load");
    }
    {   // Pumped: the peer stays connected, the result passes through, queued frames replay in order.
        Pair pair;
        std::vector<std::vector<std::uint8_t>> sent;
        auto loaded = viewer::lan_detail::while_pumping<int>(pair.host, [&] { return slow_load(pair, sent, false); });
        expect(loaded && loaded.value() == 7, "the slow load's result passes through the pump");
        expect(pair.peer->link(0) == net::LinkState::open && pair.host.link(1) == net::LinkState::open,
            "both seats stay connected across a load longer than the link timeout");
        for (unsigned i = 0; i < 20; ++i) { (void)pair.peer->poll(); std::this_thread::sleep_for(10ms); }
        // The pump is joined: the owner thread polls again, queued frames first, in send order.
        for (const auto& frame : sent) {
            auto received = pair.host.poll();
            expect(received && received->frame == frame, "frames that arrived during the load replay in order");
        }
        expect(!pair.host.poll(), "nothing extra or duplicated after the replay");
    }
    {   // A failed build reports its own error and still joins the worker.
        Pair pair;
        std::vector<std::vector<std::uint8_t>> sent;
        auto loaded = viewer::lan_detail::while_pumping<int>(pair.host, [&] { return slow_load(pair, sent, true); });
        expect(!loaded && loaded.error().code == "EAWR-TEST-0042", "a failed build keeps its own diagnostic");
        expect(pair.peer->link(0) == net::LinkState::open, "a failed slow build still kept the link alive");
        (void)pair.host.tcp->poll(); // ownership is back on this thread
    }
    {   // No transport yet: the load simply runs.
        viewer::lan_detail::BufferedTransport empty;
        auto loaded = viewer::lan_detail::while_pumping<int>(empty, [] { return eawr::core::Result<int>::success(3); });
        expect(loaded && loaded.value() == 3, "a load without a stream runs inline");
    }
}

// #12492: credential messages reach the match transport before the lobby or the lockstep session sees them, from any peer.
static void stray_credential_contracts() {
    using namespace std::chrono_literals;
    struct Room {
        std::array<viewer::lan_detail::BufferedTransport, 3> seat; // By dialling order; seat[0] is the host.
        Room() {
            net::TcpOptions options; options.build_identity = "stray-credential-test"; options.peers = 3;
            auto listener = require(net::TcpTransport::host("127.0.0.1", 0, options));
            const auto port = listener->port();
            seat[0].tcp = std::make_unique<viewer::MatchTransport>(std::move(listener));
            for (unsigned guest = 1; guest < 3; ++guest)
                seat[guest].tcp = std::make_unique<viewer::MatchTransport>(require(net::TcpTransport::connect("127.0.0.1", port, options)));
            const auto deadline = std::chrono::steady_clock::now() + 10s;
            const auto open = [&] {
                for (auto& peer : seat) for (net::PeerIndex other = 0; other < 3; ++other)
                    if (other != peer.self() && peer.link(other) != net::LinkState::open) return false;
                return true;
            };
            while (!open()) {
                expect(std::chrono::steady_clock::now() < deadline, "stray credential room connects");
                for (auto& peer : seat) (void)peer.tcp->poll();
                std::this_thread::sleep_for(1ms);
            }
        }
        // Sends the frames, then an ordinary message on the same stream. True when that message arrives behind them.
        bool passes(unsigned from, unsigned to, const std::vector<Bytes>& frames) {
            for (const auto& frame : frames) require(seat[from].send(seat[to].self(), frame));
            const Bytes ordinary{net::sealed_batch_kind, 1, 2, 3};
            require(seat[from].send(seat[to].self(), ordinary));
            for (unsigned round = 0; round < 500; ++round) {
                (void)seat[from].tcp->poll();
                if (const auto received = seat[to].poll()) return received->from == seat[from].self() && received->frame == ordinary;
                std::this_thread::sleep_for(1ms);
            }
            return false;
        }
    };
    const Bytes delivery{net::lan_credentials_kind}, acknowledgement{net::lan_credentials_ack_kind};
    for (const bool provider : {false, true}) {
        Room room;
        if (provider) for (auto& peer : room.seat) peer.credentials = std::make_shared<net::LanReconnectCredentials>();
        const std::string with = provider ? " with a provider" : " without a provider";
        const auto quiet = [&](unsigned from, unsigned to, const std::vector<Bytes>& frames, const std::string& what) {
            expect(room.passes(from, to, frames), what + with + ": the next message of that seat still arrives");
            expect(!room.seat[to].credential_error, what + with + " is dropped");
        };
        quiet(1, 0, {acknowledgement, delivery}, "a guest's credential message at the host");
        quiet(1, 2, {delivery, acknowledgement}, "a guest's credential message at another guest");
        quiet(0, 1, {acknowledgement}, "an acknowledgement at a guest");
        quiet(1, 0, std::vector<Bytes>(300, acknowledgement), "a long run of acknowledgements");
        // The host does have the authority to deliver: what a guest cannot use refuses the setup, with the same codes as before.
        expect(room.passes(0, 1, {delivery}), "the host's delivery does not block its stream");
        expect(room.seat[1].credential_error && room.seat[1].credential_error->code == (provider ? "EAWR-NET-1024" : "EAWR-NET-1025"),
            "an unusable delivery from the host" + with + " refuses the setup");
        // Once the match runs, that is over: nothing is carried in, and not even the host can end it this way.
        for (auto& peer : room.seat) peer.start_match();
        expect(!room.seat[1].credential_error, "a refusal from the lobby is not carried into the match");
        quiet(0, 1, {delivery, acknowledgement}, "the host's credential message during the match");
        quiet(2, 0, {acknowledgement, delivery}, "a guest's credential message during the match");
    }
}

// #11178: the match plays through BufferedTransport over MatchTransport; an online link's send-rate control and statistics reach
// GNS through both (the mid-match recovery transfer is paced through them).
static void send_rate_forwarding_contract() {
    using namespace std::chrono_literals;
    net::GnsOptions options; options.build_identity = "rate-forwarding";
    auto hosted = require(net::GnsTransport::host("127.0.0.1", 0, options));
    auto peer = require(net::GnsTransport::connect("127.0.0.1", hosted->port(), options));
    viewer::lan_detail::BufferedTransport host;
    expect(!host.set_send_rate_limits(1, 65'536, 65'536).controlled, "no stream means no send-rate control");
    host.tcp = std::make_unique<viewer::MatchTransport>(std::move(hosted));
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (host.tcp->link(1) != net::LinkState::open || peer->link(0) != net::LinkState::open) {
        (void)host.tcp->poll(); (void)peer->poll();
        expect(std::chrono::steady_clock::now() < deadline, "the GNS pair connects");
        std::this_thread::sleep_for(1ms);
    }
    const auto limited = host.set_send_rate_limits(1, 524'288, 524'288);
    expect(limited.controlled, "send-rate limits reach the GNS connection");
    expect(host.link_stats(1).has_value() == host.tcp->link_stats(1).has_value(), "link statistics are the GNS connection's");
    expect(host.set_send_rate_limits(1, 65'536, 64U * 1024U * 1024U).controlled, "the bounds can be put back");
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--send-rate-forwarding") {
            if (!net::GnsTransport::available()) { std::cout << "skipped: GNS disabled\n"; return 77; }
            send_rate_forwarding_contract(); viewer::shutdown_lan_drains(); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--room-content") {
            admission_content_contracts(); viewer::shutdown_lan_drains(); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--load-pump") {
            load_transport_pump_contracts(); viewer::shutdown_lan_drains(); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--stray-credentials") {
            stray_credential_contracts();
            authoritative_staging(true);
            for (const auto disagreement : {1, 2, 3, 4, 5, 6, 7, 8, 9}) loopback(false, false, false, 6, false, {}, {}, 1, false, disagreement);
            viewer::shutdown_lan_drains();
            std::cout << "stray credential contracts passed\n";
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--pause") {
            multiplayer_pause_contracts(); viewer::shutdown_lan_drains(); return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--pending-inputs") {
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                separate_mesh(2, false, true, workers);
            }
            viewer::shutdown_lan_drains();
            std::cout << "pending input contracts passed on two peers and 1/2/4/8 workers\n";
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--transient-repair-loop") {
            for (int run = 0, count = std::atoi(argv[2]); run < count; ++run) loopback(false, false, false, 8);
            viewer::shutdown_lan_drains();
            std::cout << "transient-repair loop passed\n";
            return 0;
        }
        admission_content_contracts(); load_transport_pump_contracts(); stray_credential_contracts();
        long_session_contracts();
        viewer::LanView measured;
        measured.connected = true; measured.remote_endpoint = "127.0.0.1:47624";
        std::vector<eawr::presentation::ui::LobbyGame> games(2);
        games[0].address = measured.remote_endpoint; games[1].address = "127.0.0.2:47624";
        viewer::apply_lan_lobby_ping(games, measured);
        expect(eawr::presentation::ui::lobby_row_text(games[0]).ping == "?", "unknown transport ping remains unknown");
        measured.link_stats = eawr::net::LinkStats{std::chrono::microseconds(82000), std::chrono::microseconds(80500),
            std::chrono::microseconds(2000), 4, 0.0};
        viewer::apply_lan_lobby_ping(games, measured);
        expect(eawr::presentation::ui::lobby_row_text(games[0]).ping == "80ms" &&
            eawr::presentation::ui::lobby_row_text(games[1]).ping == "?", "only linked endpoint displays measured ping");
        measured.link_stats->smoothed_rtt = std::chrono::microseconds(50);
        expect(viewer::lan_lobby_ping(measured.link_stats) == 1, "submillisecond measured LAN RTT stays known");
        measured.connected = false; games[0].ping_ms = 0;
        viewer::apply_lan_lobby_ping(games, measured);
        expect(games[0].ping_ms == 0, "disconnected snapshot does not apply stale ping");
        eawr::net::MatchSpeedWindow window;
        // #5355 owner decision: 2 requests per 10 session seconds (window_ticks 300).
        constexpr auto requests = eawr::net::ClockThrottle::speed_changes_per_window;
        constexpr auto window_ticks = eawr::net::ClockThrottle::window_ticks;
        static_assert(requests == 2 && window_ticks == 300);
        for (std::uint64_t request = 0; request < requests; ++request) expect(window.accept(3 + request * 3), "MP-U1 requests per session window");
        expect(!window.accept(3 + requests * 3 + 3), "the request past the budget is refused");
        expect(!window.accept(3 + window_ticks) && window.accept(4 + window_ticks), "oldest expires strictly after the window");
        expect(!window.accept(4 + window_ticks) && window.accept(7 + window_ticks), "expiry retains the younger accepted requests");
        // Owner online test 2026-11-17: a full budget never refuses the return to normal speed, and that return
        // spends nothing.
        expect(window.accept(8 + window_ticks, true) && window.accept(9 + window_ticks, true), "normal speed is always accepted");
        expect(!window.accept(9 + window_ticks), "the return to normal spent no budget for a faster request");
        for (std::uint32_t tactical_speed = 0; tactical_speed < 5; ++tactical_speed)
            for (std::uint32_t strategic_speed = 0; strategic_speed < 5; ++strategic_speed) {
                const eawr::net::MatchOptions options{tactical_speed, strategic_speed};
                const auto encoded = require(eawr::net::encode_match_options(options));
                expect(encoded.size() == eawr::net::match_options_domain.size() + 8, "MP-06 two 32-bit choices");
                expect(require(eawr::net::decode_match_options(encoded)) == options, "all mode choices round-trip");
                auto malformed = encoded; malformed.push_back(0);
                expect(!eawr::net::decode_match_options(malformed), "trailing options bytes refused");
            }
        expect(!eawr::net::encode_match_options({5, 2}) && !eawr::net::encode_match_options({2, 5}), "both options ranges checked");
        expect(!make_match()->request_speed(4), "speed requests refused outside running match");
        viewer::LanView recovery_copy; recovery_copy.phase = viewer::LanPhase::setup;
        expect(!viewer::lan_reconnect_disabled_notice(recovery_copy), "production lobby has no disabled-reconnect line without a provider");
        recovery_copy.credential_provider_available = true;
        expect(viewer::lan_reconnect_disabled_notice(recovery_copy), "wired but disabled policy explains reconnect in the lobby");
        recovery_copy.reconnect_enabled = true;
        expect(!viewer::lan_reconnect_disabled_notice(recovery_copy), "enabled reconnect has no disabled notice");
        for (const auto* state : {"host_waiting", "joined", "review", "refused", "waiting", "desync", "result", "loss"}) {
            const auto fake = viewer::make_fake_lan_match(state);
            expect(!viewer::lan_message(fake->view()).empty(), "fake state has plain-language presentation");
        }
        auto invalid = make_match(); invalid->join("invalid:0");
        expect(invalid->view().phase == viewer::LanPhase::ended, "invalid endpoint is refused without a socket");
        expect(invalid->view().message.find("EAWR-NET-0211") != std::string::npos &&
            invalid->view().message.find("hostname") != std::string::npos, "invalid endpoint has clear corrective error text");
        recovery_presentation_contract();
        lan_ai_defaults_follow_authored_constraints(); lan_overflow_human_keeps_its_seat(); lobby_refusal_and_placeholder_contracts(); shared_builder_matches_former_live_encoding(); terminal_lobby_commands_are_inert();
        close_one_mesh_edge(); editable_staging_team_rules(); ready_reaches_host_before_prepare(); left_room_prepare_failure_is_silent(); advanced_options_three_peers(); cheats_flag_two_peers(); ai_difficulty_two_peers(); seat_controls_three_peers(); seat_controls_three_peers(true); lowest_vacant_row_admission_and_refill(); refusal_before_the_first_snapshot(); authoritative_staging(false); authoritative_staging(true);
        authoritative_staging(true, net::LobbyReason::kicked); authoritative_staging(true, net::LobbyReason::host_closed);
        for (const auto load : {LoadCase::slow_guest, LoadCase::slow_host}) {
            authoritative_staging(true, {}, load);
            loopback(false, false, false, 0, false, {}, {}, 1, false, 0, false, load);
        }
        authoritative_staging(true, {}, LoadCase::silent_host);
        seat_controls_three_peers(false, LoadCase::slow_guest);
        capacity_does_not_create_players();
        arrival_during_a_departure();
        nine_seat_staging({1, 2, 3, 4, 5, 6, 7, 8, 9});
        nine_seat_staging({1, 2});
        staging_ingress_bounds();
        multiplayer_pause_contracts();
        diagnostic_contract(); live_driver_service_contract(); input_timing_wiring_contract(); player_row_parser(); refused_rosters(); edition_hint_contract();
        for (const auto count : {3U, 4U, 9U}) separate_mesh(count, false);
        for (const auto workers : {1U, 2U, 4U, 8U}) separate_mesh(8, false, false, workers);
        separate_mesh(4, true);
        canonical_join_ping_key(); running_host_first_frame(); transport_failure_copy(); connect_failure_copy();
        loading_peer_loss_reaches_driver();
        threaded_loading_pair();
        threaded_loading_pair(-1, false, false, true);
        expect(viewer::live_begin_barrier(false) && !viewer::live_begin_barrier(true), "SP Begin, LAN readiness");
        expect(!viewer::lan_can_abort(viewer::make_fake_lan_match("waiting")->view()), "running quit uses agreement");
        for (const auto* state : {"result", "loss"})
            expect(!viewer::lan_escape_aborts(viewer::make_fake_lan_match(state)->view()),
                "Escape on either decided result follows the end-panel input route");
        for (const auto* state : {"barrier", "peer_left", "failed_peer", "reconnecting", "resyncing"})
            expect(viewer::lan_escape_aborts(viewer::make_fake_lan_match(state)->view()),
                "pending and failed pre-tick-zero battles retain Escape exit");
        for (int side : {0, 1}) {
            threaded_loading_pair(side, true);
            threaded_loading_pair(side);
            for (unsigned race = 0; race < 4; ++race) threaded_loading_pair(side, false, true);
        }
        for (const auto workers : {1U, 2U, 4U, 8U})
            for (const auto recovery : {5, 6, 7}) loopback(false, false, false, recovery, false, {}, {}, workers);
        for (const auto disagreement : {1, 2, 3, 4, 5, 6, 7, 8, 9}) loopback(false, false, false, 6, false, {}, {}, 1, false, disagreement);
        for (const auto recovery : {8, 9}) loopback(false, false, false, recovery);
        for (const auto workers : {1U, 2U, 4U, 8U}) loopback(false, false, false, 5, false, {}, {}, workers, true);
        loopback(false, false, true);
        loopback(false, false, false, 2);
        loopback(false, false, false, 2, false, {}, {}, 1, false, 0, true); // script-only divergence in the last window
        loopback(false, false, false, 1);
        loopback(false, false, false, 4);
        loopback(false);
        loopback(true);
        loopback(true, false, false, 0, true);
        loopback(true, true);
        loopback(false, false, false, 3); // last: terminator refuses any later worker launch
        viewer::shutdown_lan_drains();
        std::cout << "viewer LAN facade contracts passed\n";
    } catch (const std::exception& error) { viewer::shutdown_lan_drains(); std::cerr << stage << ": " << error.what() << '\n'; return 1; }
    return 0;
}
