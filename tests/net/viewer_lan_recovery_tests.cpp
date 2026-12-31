#include "viewer_lan_fixtures.hpp"
#include "../support/temp_dir.hpp"
#include "lan_match.hpp"
#include "../../src/net/platform_socket.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/net/tcp_transport.hpp"
#include "eawr/net/lan_credentials.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/time_controls.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/net/desync_monitor.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/net/lockstep_session.hpp"
#include "eawr/net/setup.hpp"
#include "eawr/net/tactical_input.hpp"
#include "eawr/net/transport.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace viewer = eawr::presentation::godot_backend;
namespace net = eawr::net;
namespace sim = eawr::sim;
namespace tactical = sim::tactical;

namespace viewer_lan_test {
namespace {
namespace fs = std::filesystem;

struct DiagnosticFolders {
    fs::path root = fs::absolute(fs::temp_directory_path())
        / ("eawr-lan-recovery-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path previous;

    DiagnosticFolders() {
        expect(fs::create_directory(root), "create a fresh folder for loopback diagnostics");
    }
    void isolate_working_folder() {
        previous = fs::current_path();
        fs::create_directory(root / "work");
        fs::current_path(root / "work");
    }
    ~DiagnosticFolders() {
        std::error_code error;
        if (!previous.empty()) fs::current_path(previous, error);
        eawr::testing::remove_temp_directory(root);
    }
};
}


void loopback(bool abrupt, bool departed_ahead, bool closed_before_launch, int final_window,
    bool speed_during_departure, std::shared_ptr<viewer::LanMatch> existing_host,
    std::shared_ptr<viewer::LanMatch> existing_join, unsigned workers, bool fail_recovery,
    int policy_disagreement, bool script_only, LoadCase load) {
        // Names every scenario in the timing log (#4291); output only, no assertion depends on it.
        struct ScenarioTimer {
            std::string name; std::chrono::steady_clock::time_point began{std::chrono::steady_clock::now()};
            ~ScenarioTimer() {
                std::cout << "SCENARIO-SECONDS " << name << ' ' << std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() << '\n';
            }
        } scenario_timer{"loopback abrupt=" + std::to_string(abrupt) + " departed_ahead=" + std::to_string(departed_ahead)
            + " closed_before_launch=" + std::to_string(closed_before_launch) + " final_window=" + std::to_string(final_window)
            + " speed_during_departure=" + std::to_string(speed_during_departure) + " workers=" + std::to_string(workers)
            + " fail_recovery=" + std::to_string(fail_recovery) + " policy_disagreement=" + std::to_string(policy_disagreement)
            + " script_only=" + std::to_string(script_only)};
        stage = abrupt ? "abrupt connection" : "quit connection";
        auto initial = setup();
        initial.players[0].faction_id = eawr::skirmish::faction_id("Rebel");
        initial.players[1].faction_id = eawr::skirmish::faction_id("Empire");
        initial.players[2].faction_id = eawr::skirmish::faction_id("Underworld");
        DiagnosticFolders folders;
        const bool no_host_folder = final_window == 2 && script_only;
        if (no_host_folder) folders.isolate_working_folder();
        unsigned skipped_bundles{};
        auto host = existing_host ? existing_host : make_match(no_host_folder ? fs::path{} : folders.root / "host", 5);
        auto join = existing_join ? existing_join : make_match(folders.root / "join");
        if (no_host_folder) host->set_diagnostic_logger([&](std::string_view line) {
            if (line.find("reason=bundle-not-saved no-diagnostic-folder") != std::string_view::npos) ++skipped_bundles;
        });
        std::optional<net::TcpRejoinAuth> socket_auth;
        if (final_window < 6) {
            // Cases for departure/resync intentionally negotiate no held-seat rejoin.
            net::SetupRecoveryPolicy recovery; recovery.resync = true;
            host->set_recovery_policy(recovery); join->set_recovery_policy(recovery);
        }
        if (policy_disagreement == 1 || policy_disagreement == 2) {
            net::SetupRecoveryPolicy disabled; disabled.resync = true;
            (policy_disagreement == 1 ? join : host)->set_recovery_policy(disabled);
        }
        host->host(0);
        expect(host->view().port != 0, "host presents the actual listening port");
        expect(host->view().credential_provider_available == (final_window >= 6 && policy_disagreement != 2),
            "credential-provider availability survives host view reset");
        // An application-level TCP relay lets the malformed-frame case use the
        // production handshake and monitor without a test hook in the match.
        std::unique_ptr<net::TcpTransport> relay_host, relay_join;
        if (final_window == 4 || final_window >= 6) {
            net::TcpOptions options; options.build_identity = eawr::core::build_identity();
            relay_host = require(net::TcpTransport::host("127.0.0.1", 0, options));
            relay_join = require(net::TcpTransport::connect("127.0.0.1", host->view().port, options));
        }
        join->join("127.0.0.1:" + std::to_string(relay_host ? relay_host->port() : host->view().port));
        expect(join->view().credential_provider_available == (final_window >= 6 && policy_disagreement != 1),
            "credential-provider availability survives join view reset");
        bool dropped{}, rejoined{}, recovery_seen{}, transient_seen{};
        Bytes credential_delivery, credential_ack;
        bool accept_forwarded{};
        unsigned catchup_batches{}, suppressed_repeats{};
        std::array<std::optional<std::uint64_t>, 2> early_seal_tick;
        // #5355 (d), held-seat rejoin (6, 7): the survivor alone changes the shared speed and the relay withholds its
        // seals from the returning peer until the drop, so the returning peer never executes that change before it is
        // restored. It can then only show and run the speed through the staged replay of the recovery.
        const bool missed_speed = (final_window == 6 || final_window == 7) && policy_disagreement == 0;
        const unsigned speed_survivor = final_window == 7 ? 1U : 0U;
        std::optional<unsigned> withheld_from;
        std::optional<net::MatchOptions> returning_options_at_drop;
        std::array<std::optional<std::uint32_t>, 2> activated_rate;
        std::array<bool, 2> failed{};
        std::array<bool, 2> observed_hold{};
        struct PortHold {
            net::socket::Handle handle{net::socket::invalid};
            ~PortHold() { net::socket::close(handle); }
        } occupied;
        const auto relay = [&] {
            if (!relay_host) return;
            const bool repairing_listener = dropped && final_window == 8;
            if (dropped) {
                require(relay_host->repair_closed_links(socket_auth));
                // The temporary listener cannot forward anything. Let the host retry
                // its bind before dialing the host-facing side of the relay.
                if (repairing_listener && (!transient_seen || host->view().diagnostic_code == "EAWR-NET-1017")) return;
                require(relay_join->repair_closed_links(socket_auth));
            }
            for (unsigned i = 0; i < 256; ++i) {
                auto a = relay_join->poll();
                // Poll consumes a frame. Keep the guest's first rejoin request on
                // its stream until the other side can actually forward it.
                auto b = repairing_listener && relay_join->link(0) != net::LinkState::open
                    ? std::optional<net::Received>{} : relay_host->poll();
                if (b && !b->frame.empty() && b->frame[0] == net::lan_credentials_ack_kind) credential_ack = b->frame;
                if (policy_disagreement == 8 && b && b->frame.size() == 37 && b->frame[0] == net::lan_credentials_ack_kind) b->frame[10] ^= 1U;
                if (a && !a->frame.empty() && a->frame.front() == net::lan_credentials_kind) {
                    credential_delivery = a->frame;
                    // The transparent trusted-LAN relay retains the real provider's
                    // roster only to authenticate its own replacement edges.
                    expect(a->frame.size() == 75 && a->frame.back() == 0, "real two-seat pair-key delivery without a room ID on a LAN");
                    socket_auth.emplace(); socket_auth->epoch = 1;
                    std::copy_n(a->frame.begin() + 6, 32, socket_auth->match_identity.begin());
                    socket_auth->seat_tokens.resize(2);
                    for (auto& key : socket_auth->seat_tokens) std::copy_n(a->frame.begin() + 42, 32, key.begin());
                }
                const auto repeated_early_seal = [&](unsigned peer, const auto& received) {
                    if (!received || !early_seal_tick[peer] || received->frame.empty()
                        || received->frame.front() != net::sealed_batch_kind) return false;
                    const auto batch = require(net::decode_batch(received->frame));
                    if (batch.tick < *early_seal_tick[peer] || batch.tick - *early_seal_tick[peer] >= 2) return false;
                    ++suppressed_repeats; return true;
                };
                const bool hold_delivery = a && !a->frame.empty() && a->frame[0] == net::lan_credentials_kind && policy_disagreement == 3;
                const bool hold_ack = b && !b->frame.empty() && b->frame[0] == net::lan_credentials_ack_kind && policy_disagreement == 5;
                const auto withheld = [&](unsigned peer, const auto& received) {
                    return withheld_from == peer && received && !received->frame.empty() && received->frame.front() == net::sealed_batch_kind;
                };
                if (a && !hold_delivery && !repeated_early_seal(0, a) && !withheld(0, a) && relay_host->link(1) == net::LinkState::open) require(relay_host->send(1, a->frame));
                if (b && !hold_ack && !repeated_early_seal(1, b) && !withheld(1, b) && relay_join->link(0) == net::LinkState::open) {
                    require(relay_join->send(0, b->frame));
                    if (!b->frame.empty() && b->frame[0] == net::setup_accept_kind) accept_forwarded = true;
                }
                if (!a && !b) break;
            }
        };
        eawr::skirmish::FixtureOptions selected;
        selected.map = initial.skirmish->map;
        selected.slots = std::vector<eawr::skirmish::LobbySlot>{
            {1, "Rebel", 1, true, {"fleet-a"}}, {2, "Empire", 2, false, {"fleet-b"}}, {3, "Underworld", 3, false, {"fleet-ai"}}};
        // Guards against a hung scenario, not performance: slow or throttled pool hosts missed 20 s (#4282).
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!host->view().connected || !join->view().connected) {
            expect(std::chrono::steady_clock::now() < deadline, "TCP connection deadline");
            relay(); host->pump_setup(selected); join->pump_setup(selected);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        expect(host->view().start_enabled && !join->view().start_enabled && join->view().read_only,
            "only the connected host starts; joiner is read-only");
        expect(!join->offered_setup() && !join->take_start() && !join->view().accept_enabled,
            "connected joiner waits without presenting local defaults as an offer");
        expect(viewer::lan_message(join->view()) == "Connected - waiting for host setup", "explicit waiting state");
        // #12492: 4, 6 and 7 are stray credential messages, which no match may notice; 7 sends them before the setup starts,
        // each kind to the seat that never takes it, and an acknowledgement without a body to the host. 9 sends them while the host
        // waits for the real acknowledgement. In 5 that one never arrives and in 8 it is damaged: both refuse the setup at once.
        const bool stray_credentials = policy_disagreement == 4 || policy_disagreement == 6 || policy_disagreement == 7 || policy_disagreement == 9;
        if (policy_disagreement == 7) {
            while (relay_join->link(0) != net::LinkState::open || relay_host->link(1) != net::LinkState::open) {
                expect(std::chrono::steady_clock::now() < deadline, "stray credential relay deadline");
                relay(); host->pump_setup(selected); join->pump_setup(selected);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            require(relay_join->send(0, Bytes{net::lan_credentials_ack_kind}));
            require(relay_join->send(0, Bytes{net::lan_credentials_kind}));
            require(relay_host->send(1, Bytes{net::lan_credentials_ack_kind}));
            for (unsigned round = 0; round < 50; ++round) {
                relay(); host->pump_setup(selected); join->pump_setup(selected);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        host->start(selected);
        const auto host_start = host->take_start();
        expect(host_start && host_start->slots->at(1).human && !host_start->slots->at(2).human,
            "two human seats preserve the AI slot");
        initial.departure_policy = tactical::MultiplayerDeparturePolicy{{1, 2}};
        // The termination fixture observes link closure without scheduling any
        // departure-recovery world ticks on its deliberately held peer.
        if (final_window == 3) initial.departure_policy.reset();
        // Worker-count determinism is proved inside one run: the peers step with different counts. Runs are
        // not comparable, because the poll timing decides the ticks on which inputs and the drop land.
        const auto executors = std::array{eawr::platform::ThreadWorkerAdapter{workers},
                                          eawr::platform::ThreadWorkerAdapter{8U / workers}};
        auto worlds = std::array{require(tactical::TacticalSession::create(initial, content())),
                                require(tactical::TacticalSession::create(initial, content()))};
        std::array<std::vector<std::string>, 2> hashes;
        std::array<std::vector<std::pair<std::uint64_t, std::uint32_t>>, 2> rates;
        // #5355 (d): target rates a rebuilt (restored) peer's staging context receives while it catches up.
        std::array<std::vector<std::pair<std::uint64_t, std::uint32_t>>, 2> staged_rates;
        std::array<eawr::platform::LiveStepContext, 2> contexts;
        std::array<unsigned, 2> activations{};
        for (std::size_t peer = 0; peer < 2; ++peer) {
            auto& context = contexts[peer];
            context.completed_tick = [&, peer] { return worlds[peer].completed_tick(); };
            context.set_target_rate = [&, peer](std::uint32_t rate) {
                rates[peer].emplace_back(worlds[peer].completed_tick(), rate);
            };
            // script_only: the world hash stays equal and only the full (script) hash diverges from tick 166,
            // so the last window is detected only if the finish row carries the full hash.
            if (script_only) context.world_hash = [&, peer] { return worlds[peer].state_sha256(); };
            context.state_hash = [&, peer] {
                if (final_window == 2 && peer == 1 && (script_only ? worlds[peer].completed_tick() >= 166 : worlds[peer].completed_tick() == 166))
                    return std::string(64, 'b'); // only the final, non-periodic window diverges
                return worlds[peer].state_sha256();
            };
            context.canonical_state = [&, peer] { return worlds[peer].canonical_state_bytes(); };
            context.install = [&, peer](std::span<const tactical::PlayerCommand> commands) {
                for (const auto& command : commands) { auto accepted = worlds[peer].submit(command); if (!accepted) return accepted; }
                return eawr::core::Result<void>::success();
            };
            context.departures = [&, peer] { const auto controls = worlds[peer].departure_controls();
                return std::vector<tactical::DepartureControl>{controls.begin(), controls.end()}; };
            context.snapshot = [&, peer]() -> std::shared_ptr<const tactical::TacticalSnapshot> {
                if (final_window > 0 && final_window < 5 && worlds[peer].completed_tick() >= 167) {
                    // A synthetic normal victory ends between periodic exchanges,
                    // with both humans still active (unlike LAN quit membership).
                    const tactical::BattleOutcome outcome{tactical::VictoryCondition::enemy_starbase_destroyed, 1, 0, 1, 2, 167};
                    return std::make_shared<tactical::TacticalSnapshot>(worlds[peer].completed_tick(),
                        std::vector<tactical::SnapshotPlayer>{}, std::vector<tactical::TacticalInstance>{},
                        std::vector<tactical::Event>{}, std::vector<tactical::CombatEvent>{},
                        std::vector<tactical::Projectile>{}, outcome);
                }
                return worlds[peer].snapshot();
            };
            context.step = [&, peer] {
                if (final_window == 5 && peer == 1 && !dropped && worlds[peer].completed_tick() == 60) {
                    require(worlds[peer].stage_remove(2)); dropped = true;
                }
                auto tick = worlds[peer].step(executors[peer]);
                if (!tick) return eawr::core::Result<void>::failure(tick.error());
                hashes[peer].push_back(worlds[peer].state_sha256()); return eawr::core::Result<void>::success(); };
        }
        if (final_window >= 5) for (std::size_t peer = 0; peer < 2; ++peer) contexts[peer].rebuild = [&, peer] {
            using Context = eawr::platform::LiveStepContext;
            auto staged = std::make_shared<tactical::TacticalSession>(require(tactical::TacticalSession::create(initial, content())));
            auto next = std::make_shared<Context>();
            next->completed_tick = [staged] { return staged->completed_tick(); };
            next->state_hash = [staged] { return staged->state_sha256(); };
            next->canonical_state = [staged] { return staged->canonical_state_bytes(); };
            next->set_target_rate = [&, peer, staged](std::uint32_t rate) { staged_rates[peer].emplace_back(staged->completed_tick(), rate); };
            next->snapshot = [staged] { return staged->snapshot(); };
            next->departures = [staged] { const auto controls = staged->departure_controls();
                return std::vector<tactical::DepartureControl>{controls.begin(), controls.end()}; };
            next->install = [staged](std::span<const tactical::PlayerCommand> commands) {
                for (const auto& command : commands) if (auto installed = staged->submit(command); !installed) return installed;
                return eawr::core::Result<void>::success();
            };
            next->step = [&, peer, staged] {
                if (fail_recovery && staged->completed_tick() == 1) {
                    eawr::core::Diagnostic error; error.code = "EAWR-PLATFORM-0600";
                    error.message = "Synthetic staged replay failure";
                    return eawr::core::Result<void>::failure(std::move(error));
                }
                if (final_window >= 6 && staged->completed_tick() == 1 && catchup_batches == 0) {
                    const auto survivor = 1U - static_cast<unsigned>(peer);
                    early_seal_tick[survivor] = worlds[survivor].completed_tick();
                    for (unsigned count = 0; count < 2; ++count) {
                        // This fixture has no new orders after the hold. Supply its
                        // next two empty survivor seals early, while catch-up runs;
                        // the relay suppresses the survivor's later identical seals,
                        // so successful play requires these catch-up frames to survive.
                        // A gap, duplicate conflict or lost frame prevents resumption.
                        const auto tick = worlds[survivor].completed_tick() + count;
                        const auto frame = require(net::encode_batch({survivor, tick, tick, {}}));
                        require(peer == 0 ? relay_join->send(0, frame) : relay_host->send(1, frame));
                        ++catchup_batches;
                    }
                    relay(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                auto stepped = staged->step(executors[peer]);
                return stepped ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(stepped.error());
            };
            next->activate = [&, peer, staged] {
                ++activations[peer]; worlds[peer] = std::move(*staged);
                // #5355 (d): the rate this staging context holds when it goes live, from its own staged deliveries only.
                if (!staged_rates[peer].empty()) activated_rate[peer] = staged_rates[peer].back().second;
                return eawr::core::Result<void>::success();
            };
            return eawr::core::Result<std::shared_ptr<Context>>::success(std::move(next));
        };
        std::array<eawr::platform::LiveStepDriver, 2> drivers;
        if (load != LoadCase::play) contexts[load == LoadCase::slow_host ? 0 : 1].advance_allowed = false;
        drivers[0] = host->driver(initial);
        std::uint64_t clock = 0;
        if (policy_disagreement) {
            bool injected{policy_disagreement == 7}, accepted{};
            std::uint64_t injected_tick{};
            while (host->view().phase != viewer::LanPhase::ended || join->view().phase != viewer::LanPhase::ended) {
                expect(std::chrono::steady_clock::now() < deadline, "bilateral policy refusal deadline");
                relay();
                (void)drivers[0](contexts[0], {}, clock++);
                if (drivers[1]) (void)drivers[1](contexts[1], {}, clock++);
                else {
                    join->pump_setup(selected);
                    if (join->view().accept_enabled) {
                        if (policy_disagreement == 9 && !injected) {
                            // Strays inside the setup window: the host has sent its delivery and waits for the real acknowledgement.
                            require(relay_join->send(0, Bytes{net::lan_credentials_kind}));
                            Bytes forged(37, 0x5a); forged[0] = net::lan_credentials_ack_kind;
                            require(relay_join->send(0, forged));
                            for (unsigned frame = 0; frame < 300; ++frame) require(relay_join->send(0, Bytes{net::lan_credentials_ack_kind}));
                            require(relay_host->send(1, Bytes{net::lan_credentials_ack_kind}));
                            injected = true;
                        }
                        join->accept(); accepted = true;
                    }
                    if (join->take_start()) drivers[1] = join->driver(initial);
                }
                if ((policy_disagreement == 4 || policy_disagreement == 6) && !injected && host->view().phase == viewer::LanPhase::running
                    && join->view().phase == viewer::LanPhase::running) {
                    if (policy_disagreement == 4) require(relay_host->send(1, credential_delivery));
                    else {
                        expect(credential_ack.size() == 37, "real admitted-seat acknowledgement captured before cap test");
                        for (unsigned frame = 0; frame < 256; ++frame) require(relay_join->send(0, credential_ack));
                        // Each transport pump flushes at most 64 frames. Put the
                        // whole consecutive burst on the stream before its owner polls.
                        for (unsigned flush = 0; flush < 4; ++flush) (void)relay_join->poll();
                    }
                    injected = true; injected_tick = std::max(worlds[0].completed_tick(), worlds[1].completed_tick());
                }
                if (stray_credentials) {
                    expect(host->view().phase != viewer::LanPhase::ended && join->view().phase != viewer::LanPhase::ended,
                        "a stray credential message does not end the match: " + host->view().diagnostic_code + join->view().diagnostic_code);
                    if (injected && std::min(worlds[0].completed_tick(), worlds[1].completed_tick()) >= injected_tick + 40) {
                        expect(host->view().phase == viewer::LanPhase::running && join->view().phase == viewer::LanPhase::running
                            && host->view().diagnostic_code.empty() && join->view().diagnostic_code.empty(),
                            "both seats play on after stray credential messages");
                        host->cancel(); join->cancel(); return;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            expect(worlds[0].completed_tick() == 0 && worlds[1].completed_tick() == 0, "policy disagreement never advances either world");
            if (policy_disagreement == 5 || policy_disagreement == 8) expect(accepted && accept_forwarded, "the guest had accepted");
            expect(!host->view().rejoin_enabled && !join->view().rejoin_enabled, "refused seats cannot rejoin");
            for (const auto& view : {host->view(), join->view()}) {
                const auto expected = policy_disagreement == 3 ? "EAWR-NET-1023"
                    : policy_disagreement == 5 || policy_disagreement == 8 ? "EAWR-NET-1024" : "EAWR-NET-1025";
                expect(view.diagnostic_code == expected, "both peers retain the typed credential refusal");
                expect(view.message.find("credential") != std::string::npos || view.message.find("provider") != std::string::npos || view.message.find("policy") != std::string::npos,
                    "both players see the credential or policy refusal reason");
            }
            host->cancel(); join->cancel(); return;
        }
        while (!drivers[1]) {
            expect(std::chrono::steady_clock::now() < deadline, "offer handover deadline");
            relay();
            require(drivers[0](contexts[0], {}, clock++));
            join->pump_setup(selected);
            if (join->view().accept_enabled) {
                expect(join->offered_setup() && !join->take_start(), "review never launches before Accept");
                expect(join->view().setup_summary.find("fleet-ai") != std::string::npos &&
                    join->view().setup_summary.find("Content:") != std::string::npos, "canonical fleet and identity are presented");
                for (unsigned review = 0; review < 8; ++review) {
                    relay(); require(drivers[0](contexts[0], {}, clock++)); join->pump_setup(selected);
                    expect(worlds[0].completed_tick() == 0 && !join->take_start(), "review holds the host at tick zero");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                clock += 180001;
                require(drivers[0](contexts[0], {}, clock++));
                expect(worlds[0].completed_tick() == 0, "acknowledged human review has no setup deadline");
                join->accept();
                if (closed_before_launch) {
                    host->cancel();
                    while (join->view().phase != viewer::LanPhase::ended) {
                        expect(std::chrono::steady_clock::now() < deadline, "review disconnect deadline");
                        join->pump_setup(selected);
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    expect(join->view().reason == viewer::LanReason::peer_left && !join->take_start(),
                        "connection failure after Accept blocks the queued scene launch");
                    expect(worlds[0].completed_tick() == 0 && worlds[1].completed_tick() == 0,
                        "failed review never advances a world");
                    return;
                }
            }
            if (auto start = join->take_start()) {
                expect(start->slots && start->slots->size() == 3 && start->slots->at(1).human,
                    "joiner rebuilds human and AI roster from the buffered offer");
                drivers[1] = join->driver(initial);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (load != LoadCase::play) {
            stage = "direct loading deadline after manual review";
            for (unsigned round = 0; round < 80; ++round) {
                for (std::size_t peer = 0; peer < 2; ++peer) require(drivers[peer](contexts[peer], {}, clock++));
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            clock += 180'001;
            auto expired = drivers[1](contexts[1], {}, clock++);
            expect(!expired && expired.error().code == "EAWR-NET-0306", "direct guest ends the post-review load wait");
            for (;;) {
                auto result = drivers[0](contexts[0], {}, clock++);
                if (!result) {
                    expect(result.error().code == "EAWR-NET-0306", "direct host receives the guest's timeout refusal");
                    break;
                }
                expect(std::chrono::steady_clock::now() < deadline, "direct timeout reaches host");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            for (const auto& match : {host, join}) {
                expect(match->view().reason == viewer::LanReason::timeout
                    && viewer::lan_message(match->view()).find("finish loading") != std::string::npos, "direct timeout is readable on both sides");
                match->cancel();
            }
            expect(!worlds[0].completed_tick() && !worlds[1].completed_tick(), "direct deadline holds tick zero");
            return;
        }
        stage = "running to tick 150";
        std::array<bool, 2> sent{};
        std::array<std::uint64_t, 2> clicks{};
        std::array<std::shared_ptr<eawr::presentation::ui::CommandScheduler>, 2> schedulers;
        for (std::size_t peer = 0; peer < 2; ++peer) {
            schedulers[peer] = std::make_shared<eawr::presentation::ui::CommandScheduler>(
                static_cast<tactical::PlayerId>(peer + 1), 0, 0,
                [&, peer] { return contexts[peer].completed_tick(); });
            (peer == 0 ? host : join)->set_input_epoch_provider([scheduler = std::weak_ptr(schedulers[peer])] {
                const auto producer = scheduler.lock();
                return producer ? producer->pending_intent_epoch() : std::nullopt;
            });
            (peer == 0 ? host : join)->set_discard_observer([scheduler = std::weak_ptr(schedulers[peer])](std::uint64_t sequence) {
                if (const auto producer = scheduler.lock()) producer->present_result(sequence);
            });
        }
        bool monitor_stall_seen{};
        std::uint64_t stall_tick{}; unsigned stall_polls{};
        bool speed_sent{};
        const auto goal = final_window >= 5 ? 180U : 150U;
        while (worlds[0].completed_tick() < goal || worlds[1].completed_tick() < goal
            || (final_window >= 5 && !recovery_seen)) {
            const auto survivor_applied = [&] { return (speed_survivor == 0 ? host : join)->view().options.tactical_speed == 4; };
            if (final_window >= 6 && !dropped && (missed_speed ? speed_sent && survivor_applied()
                    : worlds[0].completed_tick() >= 60 && worlds[1].completed_tick() >= 60)) {
                if (missed_speed) returning_options_at_drop = (speed_survivor == 0 ? join : host)->view().options;
                relay_host->cancel(); relay_join->cancel(); dropped = true; withheld_from.reset();
                // Let the two real streams observe EOF before rebuilding the relays.
                require(drivers[0](contexts[0], {}, clock++)); require(drivers[1](contexts[1], {}, clock++));
                if (final_window == 8) {
                    // The host listens on every address. macOS would let a listener on 127.0.0.1 share its port.
                    occupied.handle = net::socket::listen("0.0.0.0", host->view().port).handle;
                    expect(occupied.handle != net::socket::invalid, "temporarily occupy the repair listener port");
                }
            }
            if (final_window == 8 && occupied.handle != net::socket::invalid && host->view().diagnostic_code == "EAWR-NET-1017") {
                expect(host->view().phase == viewer::LanPhase::reconnecting, "transient repair failure keeps the seat held");
                net::socket::close(occupied.handle); occupied.handle = net::socket::invalid;
                transient_seen = true; clock += 1000;
            }
            if (final_window >= 6 && dropped && !rejoined && host->view().rejoin_enabled && join->view().rejoin_enabled) {
                auto returning = final_window == 7 ? host : join;
                expect(returning->view().recovery == viewer::LanRecovery::held
                    && viewer::lan_message(returning->view()).starts_with("Connection lost. Reconnecting..."), "held seat overlay");
                if (final_window == 6 || final_window == 7) {
                    const std::size_t peer = final_window == 7 ? 0U : 1U;
                    expect(!returning->request_speed(2), "held recovery refuses shared speed admission");
                    auto& producer = *schedulers[peer]; producer.present_snapshot(worlds[peer].completed_tick());
                    eawr::presentation::ui::TacticalIntent pending; pending.verb = eawr::presentation::ui::TacticalVerb::beacon;
                    require(producer.issue(pending));
                    auto stale = producer.take(worlds[peer].completed_tick());
                    expect(producer.reservations().size() == 1, "accepted-before-hold input retains its UI reservation");
                    require(drivers[peer](contexts[peer], stale, clock++));
                    expect(producer.reservations().empty() && returning->view().input_feedback.find("cancelled") != std::string::npos,
                        "real held drain retires dropped reservations and reports cancellation across worker counts");
                }
                expect(returning->rejoin(), "production rejoin action accepts the held seat");
                if (final_window == 9) {
                    // Consume no further driver poll before cancellation. The next match
                    // reuses both production match owners, so stale intent would tear it down.
                    host->cancel(); join->cancel();
                    expect(!host->rejoin() && !join->rejoin(), "cancel clears rejoin admission");
                    loopback(false, false, false, 0, false, host, join);
                    return;
                }
                rejoined = true; clock += 1000;
            }
            recovery_seen = recovery_seen || host->view().phase == viewer::LanPhase::resyncing
                || join->view().phase == viewer::LanPhase::resyncing || rejoined;
            if (!speed_sent && missed_speed && worlds[0].completed_tick() >= 45 && worlds[1].completed_tick() >= 45) {
                withheld_from = speed_survivor; // from this request on, the returning peer gets none of the survivor's seals
                expect((speed_survivor == 0 ? host : join)->request_speed(4), "the survivor requests the shared 2x");
                speed_sent = true;
            }
            if (!speed_sent && worlds[0].completed_tick() >= 45 && worlds[1].completed_tick() >= 45) {
                expect(host->request_speed(0) && join->request_speed(4), "both humans request shared speed");
                if (!speed_during_departure)
                    // #5355 owner decision: 2 local changes per 10 session seconds.
                    // (Step 2, normal speed, is never refused by the budget; step 3 is.)
                    expect(host->request_speed(1) && !host->request_speed(3), "a local change past the window budget is refused");
                if (!speed_during_departure)
                    // A repeat of the last queued step (= / - pressed again while a change waits) is already requested:
                    // it adds no input and spends no budget, so it is answered even with the budget spent.
                    expect(host->request_speed(1), "a repeated queued step is not queued twice");
                expect(!host->request_speed(5), "invalid speed refused locally");
                expect(host->view().options.tactical_speed == 2 && join->view().options.tactical_speed == 2,
                    "request cannot mutate local pacing before future admission");
                speed_sent = true;
            }
            expect(std::chrono::steady_clock::now() < deadline, "lockstep deadline");
            relay();
            for (std::size_t peer = 0; peer < 2; ++peer) {
                if (failed[peer]) continue;
                // The joiner is held at 140. The asynchronous hash check no longer stalls the host at an
                // exchange point, so the host runs ahead until it waits on the opponent's inputs; once it
                // stops advancing, that wait must show the delayed overlay.
                if (final_window < 5 && !monitor_stall_seen && peer == 0 && worlds[0].completed_tick() > 140
                    && worlds[1].completed_tick() == 140) {
                    stall_polls = worlds[0].completed_tick() == stall_tick ? stall_polls + 1 : 0;
                    stall_tick = worlds[0].completed_tick();
                    if (stall_polls >= 20) {
                        clock += 3001;
                        require(drivers[0](contexts[0], {}, clock));
                        expect(viewer::lan_message(host->view()).find("Waiting for Opponent") != std::string::npos,
                            "a stalled opponent exposes the same delayed overlay");
                        expect(worlds[0].completed_tick() == stall_tick && stall_tick < 150, "the waiting host advanced past its bound");
                        monitor_stall_seen = true;
                    }
                }
                contexts[peer].advance_allowed = worlds[peer].completed_tick() < (speed_sent ? goal : 45U)
                    && (final_window >= 5 || peer == 0 || monitor_stall_seen || worlds[peer].completed_tick() < 140);
                if (final_window >= 6 && rejoined && peer == (final_window == 7 ? 0U : 1U) && activations[peer] == 0)
                    contexts[peer].advance_allowed = false; // Publication must not wait for the next due tick.
                std::vector<tactical::PlayerCommand> commands;
                if (!sent[peer] && host->view().phase == viewer::LanPhase::running && join->view().phase == viewer::LanPhase::running)
                    {
                        // Exercise the real facade after a held pump has visited
                        // this epoch. It must still admit its C+D input slot.
                        clicks[peer] = contexts[peer].completed_tick();
                        (void)schedulers[peer]->take(clicks[peer]);
                        const auto advance = contexts[peer].advance_allowed;
                        contexts[peer].advance_allowed = false;
                        expect(!require(drivers[peer](contexts[peer], {}, clock)), "held facade pump never advances");
                        contexts[peer].advance_allowed = advance;
                        eawr::presentation::ui::TacticalIntent intent;
                        intent.verb = eawr::presentation::ui::TacticalVerb::move;
                        intent.units = {peer + 1};
                        intent.destination = {units(20), units(20), {}};
                        require(schedulers[peer]->issue(intent));
                        sent[peer] = true;
                    }
                // Join drains one simulation frame later; host drains immediately.
                // Both must retain the producer's completed frame as the LAN anchor.
                if (schedulers[peer]->pending() && (peer == 0 || worlds[peer].completed_tick() > clicks[peer])) {
                    commands = schedulers[peer]->take(worlds[peer].completed_tick());
                    expect(commands.size() == 1 && commands.front().key.tick == clicks[peer],
                        "LAN UI drain preserves its producer epoch");
                }
                auto result = drivers[peer](contexts[peer], commands, clock);
                if (const auto seen = (peer == 0 ? host : join)->view().recovery;
                    seen == viewer::LanRecovery::held || seen == viewer::LanRecovery::catching_up || seen == viewer::LanRecovery::proving)
                    observed_hold[peer] = true; // Poll timing decides whether a survivor ever sees the hold.
                if (!result && fail_recovery) {
                    failed[peer] = true;
                    const auto view = (peer == 0 ? host : join)->view();
                    expect(view.phase == viewer::LanPhase::ended && view.reason == viewer::LanReason::desync
                        && view.desync_tick && !view.bundle_path.empty(),
                        "failed single resync ends with the desync result and saved bundle path");
                    expect(viewer::lan_message(view).find(view.bundle_path) != std::string::npos,
                        "desync result copy exposes the bundle path after failed resync");
                    expect(view.recovery == viewer::LanRecovery::failed && !viewer::lan_gameplay_enabled(view),
                        "real failed resync disables gameplay and has failed recovery presentation");
                    const auto match = peer == 0 ? host : join;
                    expect(view.diagnostic_available && match->save_diagnostic_details(), "real local sink retains saved bundle after terminal failure");
                } else require(std::move(result));
            }
            if (fail_recovery && failed[0] && failed[1]) {
                host->cancel(); join->cancel(); return;
            }
            // Port release and rejoin already advance past the retry gates above.
            // Keep the grace period at normal speed while real TCP handshakes run.
            ++clock;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (final_window >= 5) {
            expect(!fail_recovery, "injected resync failure must reach both terminal views");
            expect(dropped && recovery_seen && (final_window == 5 || rejoined), "real TCP recovery path exercised");
            expect(final_window != 8 || transient_seen, "transient repair retries before eventual recovery");
            expect(final_window == 5 || (catchup_batches == 2 && suppressed_repeats == 2),
                "survivor catch-up batches are required: their later duplicate sends were suppressed");
            const auto returning = final_window == 7 ? 0U : 1U;
            expect(activations[returning] == 1, "proved recovery publishes exactly once even while presentation holds advancement");
            expect(worlds[0].state_sha256() == worlds[1].state_sha256() && worlds[0].record() == worlds[1].record(),
                "repaired viewer worlds retain equal final hashes and replay commands");
            expect(host->view().phase == viewer::LanPhase::running && join->view().phase == viewer::LanPhase::running,
                "recovery returns both battle HUDs to play");
            // #5355 (d): the restored peer replays the options inputs while staging: its staging context is given the agreed
            // rate (and goes live with it), and its view ends on the agreed speed.
            expect(speed_sent, "the recovery cases change the shared speed before the recovery");
            const auto agreed = eawr::presentation::ui::speed_step_rates[host->view().options.tactical_speed];
            expect(host->view().options == join->view().options, "a restored peer's view shows the same agreed speed as the survivor");
            for (const auto& match : {host, join})
                expect(match->view().net_tick_ms == 1000.0 / agreed, "the network section's tick length follows the agreed speed");
            expect(!staged_rates[returning].empty() && staged_rates[returning].back().second == agreed,
                "the staged replay gives the restored peer the agreed rate");
            expect(activated_rate[returning] == agreed, "the restored peer goes live at the agreed rate its staging context holds");
            if (missed_speed) {
                // The returning peer never executed the change before the drop; only the staged replay can supply it.
                expect(returning_options_at_drop && returning_options_at_drop->tactical_speed == eawr::presentation::ui::default_speed_step,
                    "the returning peer had not executed the survivor's speed change when the link dropped");
                expect(std::none_of(rates[returning].begin(), rates[returning].end(), [](const auto& row) { return row.second == 60; }),
                    "the returning peer's live context never ran 2x before its recovery");
                expect(host->view().options.tactical_speed == 4 && agreed == 60,
                    "after the rejoin both peers show the 2x the returning peer missed");
            }
            for (const auto& match : {host, join}) {
                const auto view = match->view();
                const bool survivor_saw_hold = observed_hold[match == host ? 0U : 1U];
                if (final_window == 8 && view.active_adapter_publications == 0) {
                    const auto text = viewer::lan_message(view);
                    if (view.phase != viewer::LanPhase::running || view.recovery != viewer::LanRecovery::none || view.desync_tick)
                        std::cerr << "transient survivor view case=8 workers=" << workers << " phase=" << static_cast<int>(view.phase)
                            << " recovery=" << static_cast<int>(view.recovery) << " desync_tick=" << (view.desync_tick ? static_cast<long long>(*view.desync_tick) : -1LL)
                            << " publications=" << view.active_adapter_publications << " message=[" << text << "]\n";
                    // Poll timing decides whether the survivor ever observed the hold; only then may it show the recovered notice.
                    const bool clean = view.recovery == viewer::LanRecovery::none && text.find("Game synchronized.") == std::string::npos;
                    expect(view.phase == viewer::LanPhase::running && (clean || (survivor_saw_hold && view.recovery == viewer::LanRecovery::recovered))
                        && viewer::lan_gameplay_enabled(view) && !view.desync_tick && text.find("Incident at tick") == std::string::npos,
                        "transient-repair survivor resumes ordinary play with no stale recovery notice");
                } else {
                    if (view.recovery != viewer::LanRecovery::recovered || !viewer::lan_gameplay_enabled(view))
                        std::cerr << "recovery view case=" << final_window << " workers=" << workers << " phase=" << static_cast<int>(view.phase)
                            << " recovery=" << static_cast<int>(view.recovery) << " gameplay=" << viewer::lan_gameplay_enabled(view)
                            << " publications=" << view.active_adapter_publications << '\n';
                    expect(view.recovery == viewer::LanRecovery::recovered && viewer::lan_gameplay_enabled(view),
                        "real recovery resumes presentation and gameplay across 1/2/4/8 workers");
                }
                expect(view.grace_ms == 30000 && view.progress_timeout_ms == 30000 && view.hard_cap_ms == 300000,
                    "real recovery presentation retains negotiated policy across worker counts");
            }
            expect((returning == 0 ? host : join)->view().active_adapter_publications == activations[returning],
                "recovered HUD and controller context follow published active_adapter across worker counts");
            if (final_window >= 6) expect(socket_auth.has_value(), "real recovery captured provider delivery");
            if (socket_auth) for (const auto& token : socket_auth->seat_tokens) {
                for (const auto& world : worlds) {
                    const auto canonical = world.canonical_state_bytes();
                    const auto replay = require(tactical::write_replay(world.record()));
                    for (const auto& bytes : {canonical, replay})
                        expect(std::search(bytes.begin(), bytes.end(), token.begin(), token.end()) == bytes.end(),
                            "real credentials excluded from world and replay after rejoin");
                }
                for (const auto& view : {host->view(), join->view()})
                    for (const auto& text : {view.message, view.setup_summary, view.bundle_path, view.diagnostic_code})
                        expect(std::search(text.begin(), text.end(), token.begin(), token.end(),
                            [](char character, std::uint8_t byte) { return static_cast<std::uint8_t>(character) == byte; }) == text.end(),
                            "real credentials excluded from viewer diagnostics and UI");
            }
            std::cout << "viewer recovery case=" << final_window << " workers=" << workers << " state=" << worlds[0].state_sha256() << '\n';
            host->cancel(); join->cancel(); return;
        }
        expect(monitor_stall_seen, "stalled-opponent overlay path exercised");
        expect(hashes[0] == hashes[1] && hashes[0].size() == 150, "two viewer facades advance the existing worlds with identical hashes");
        expect(speed_sent && rates[0] == rates[1] && !rates[0].empty(), "speed choices apply at identical ticks/rates on both peers");
        expect(rates[0].front().first > 45, "speed event executes at a future tick");
        expect(host->view().options == join->view().options && host->view().options.tactical_speed == 4,
            "later canonical join seat wins the speed choices");
        // #5355: every peer names the same seat as the last speed changer, for its notice; presentation only.
        expect(host->view().options_actor && host->view().options_actor == join->view().options_actor
            && host->view().options_change_tick == join->view().options_change_tick && host->view().options_change_tick > 45
            && !host->view().options_name.empty() && !join->view().options_name.empty(),
            "both peers name the same speed changer at the same session tick");
        expect(host->local_player() == 1 && join->local_player() == 2, "each facade binds its own human faction");
        expect(host->view().input_delay == 5 && join->view().input_delay == 5, "monitor and core use the non-default agreed delay");
        expect(sent[0] && sent[1], "both local seat inputs exercised");
        for (const auto& world : worlds) {
            const auto replay = world.record();
            expect(replay.commands.size() == 2, "facade records both human clicks once");
            for (const auto& command : replay.commands) {
                const auto origin = static_cast<std::size_t>(command.key.player_id - 1);
                expect(origin < clicks.size(), "facade latency input has a human origin");
                if (origin < clicks.size()) expect(command.key.tick + 1 - clicks[origin] == 6,
                    "real LAN facade click executes at completed frame C+D+1 for delay 5");
            }
        }
        stage = "draining tick 150 hash exchange";
        contexts[0].advance_allowed = contexts[1].advance_allowed = false;
        for (unsigned i = 0; i < 8; ++i) {
            relay();
            for (std::size_t peer = 0; peer < 2; ++peer) require(drivers[peer](contexts[peer], {}, clock));
            ++clock;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (final_window) {
            stage = "normal victory final-window TCP exchange on separate owner threads";
            contexts[0].advance_allowed = contexts[1].advance_allowed = true;
            bool left{}, delayed{};
            while (host->view().connected || join->view().connected) {
                expect(std::chrono::steady_clock::now() < deadline, "final-window close deadline");
                relay();
                contexts[0].advance_allowed = worlds[0].completed_tick() < 166
                    || worlds[1].completed_tick() >= 166;
                require(drivers[0](contexts[0], {}, clock));
                if ((final_window == 2 || final_window == 3) && !delayed &&
                    host->view().phase == viewer::LanPhase::ended) {
                    stage = "ended host retains final exchange beyond the teardown timeout";
                    expect(worlds[1].completed_tick() == 166, "hold peer before final summary");
                    const auto release = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
                    while (std::chrono::steady_clock::now() < release) {
                        require(drivers[0](contexts[0], {}, clock++));
                        expect(host->view().connected, "no teardown deadline while the end panel owns I/O");
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    delayed = true;
                }
                if (final_window == 4 && host->view().phase == viewer::LanPhase::ended) {
                    stage = "malformed post-end summary produces a typed failure";
                    expect(worlds[1].completed_tick() == 166, "malformed frame arrives before peer final summary");
                    const std::array<std::uint8_t, 1> malformed{net::desync_combined_kind};
                    require(relay_join->send(0, malformed));
                    (void)relay_join->poll();
                    while (host->view().connected) {
                        expect(std::chrono::steady_clock::now() < deadline, "malformed final-frame deadline");
                        auto result = drivers[0](contexts[0], {}, clock++);
                        if (!result) {
                            expect(result.error().code == "EAWR-NET-0401", "ended driver preserves monitor diagnostic code");
                            expect(host->view().reason != viewer::LanReason::desync && !host->view().desync_tick &&
                                host->view().bundle_path.empty(), "protocol failure does not invent a divergence report");
                            expect(host->view().message.find(result.error().code) != std::string::npos,
                                "terminal view retains typed malformed-frame diagnostic");
                            expect(viewer::try_abort_lan(*host, nullptr), "protocol failure allows terminal cleanup");
                            expect(host->view().reason != viewer::LanReason::desync &&
                                host->view().message.find(result.error().code) != std::string::npos,
                                "cleanup does not relabel a protocol failure as an unreported desync");
                            return;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    expect(false, "malformed final frame must fail the ended driver");
                }
                if (final_window == 3 && host->view().phase == viewer::LanPhase::ended) {
                    stage = "viewer termination with an unresponsive final-window drain in flight";
                    expect(worlds[1].completed_tick() == 166, "peer has not produced its final summary");
                    expect(viewer::try_abort_lan(*host, nullptr), "UI hands off the incomplete final exchange");
                    const auto began = std::chrono::steady_clock::now();
                    // The peer does not pump or acknowledge close during shutdown.
                    // This is the same seam invoked before extension unload.
                    viewer::shutdown_lan_drains();
                    const auto elapsed = std::chrono::steady_clock::now() - began;
                    expect(elapsed >= std::chrono::milliseconds(1500),
                        "Leave after a long end panel starts a fresh bounded drain");
                    expect(elapsed < std::chrono::seconds(3),
                        "viewer termination bounds an unresponsive drain, then joins its worker");
                    expect(worlds[0].completed_tick() == 167 && worlds[1].completed_tick() == 166,
                        "termination never advances an ended world or its unresponsive peer");
                    // The held facade diagnoses a closed link only when it needs
                    // another seal/hash voter. Resume it AFTER the shutdown assertion
                    // to observe EOF; this is peer recovery, not drain advancement.
                    contexts[1].advance_allowed = true;
                    while (join->view().connected) {
                        expect(std::chrono::steady_clock::now() < deadline, "terminated drain releases its real socket");
                        (void)drivers[1](contexts[1], {}, clock++);
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    expect(worlds[0].completed_tick() == 167, "released host world remains ended during peer recovery");
                    expect(join->view().phase == viewer::LanPhase::ended,
                        "peer observes the socket released before either match is destroyed");
                    return;
                }
                if (final_window == 1 && !left && host->view().phase == viewer::LanPhase::ended) {
                    // The joiner has not reached the end yet. UI cleanup must return
                    // without waiting for it, while its final exchange still arrives.
                    expect(worlds[1].completed_tick() < 167, "peer is held behind the final tick at UI exit");
                    const auto began = std::chrono::steady_clock::now();
                    expect(viewer::try_abort_lan(*host, nullptr), "terminal UI exit accepted");
                    expect(std::chrono::steady_clock::now() - began < std::chrono::milliseconds(250),
                        "terminal UI exit does not wait for the peer's drain");
                    left = true;
                }
                // Hold the second final tick until A is visibly ended. This
                // deterministically exercises a summary arriving after phase ended.
                contexts[1].advance_allowed = worlds[1].completed_tick() < 166
                    || host->view().phase == viewer::LanPhase::ended;
                std::exception_ptr failure;
                {
                    std::jthread peer([&] {
                        try { require(drivers[1](contexts[1], {}, clock)); }
                        catch (...) { failure = std::current_exception(); }
                    });
                }
                if (failure) std::rethrow_exception(failure);
                ++clock;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            expect(worlds[0].completed_tick() == 167 && worlds[1].completed_tick() == 167,
                "ended drainage never advances either world");
            if (final_window == 2) {
                for (const auto& match : {host, join}) {
                    expect(match->view().reason == viewer::LanReason::desync, "final-only divergence is reported on both peers");
                    const auto view = match->view();
                    expect(view.desync_tick == (script_only ? 167U : 166U), "final rows locate the divergent tick");
                    if (no_host_folder && match == host) {
                        const bool saved = host->save_diagnostic_details();
                        expect(fs::is_empty(folders.root / "work"), "no diagnostic folder leaves the working folder empty");
                        expect(!saved && !view.diagnostic_available && !view.diagnostic_saved && view.bundle_path.empty(),
                            "no automatic or manual save without a folder");
                        expect(skipped_bundles == 1, "log the missing diagnostic folder once per match");
                    } else {
                        const auto root = folders.root / (match == host ? "host" : "join");
                        expect(view.diagnostic_saved && !view.bundle_path.empty() && !fs::is_empty(root),
                            "configured peer saves diagnostics in its own folder before close");
                    }
                }
            } else {
                expect(left && join->view().victory == false && join->view().reason != viewer::LanReason::desync,
                    "non-blocking exit delivers the equal final exchange and preserves the peer result");
            }
            return;
        }
        if (departed_ahead) {
            stage = "departing peer at maximum lead";
            contexts[0].advance_allowed = false;
            contexts[1].advance_allowed = true;
            while (worlds[1].completed_tick() < 155) {
                expect(std::chrono::steady_clock::now() < deadline, "maximum lead deadline");
                for (std::size_t peer = 0; peer < 2; ++peer) require(drivers[peer](contexts[peer], {}, clock));
                ++clock;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            expect(worlds[0].completed_tick() == 150 && worlds[1].completed_tick() == 155,
                "departing peer reaches the held survivor's sealed LAN horizon D");
            contexts[1].advance_allowed = false;
            // Flush the departing peer's new seal horizon before closing the real stream.
            for (unsigned i = 0; i < 8; ++i) {
                for (std::size_t peer = 0; peer < 2; ++peer) require(drivers[peer](contexts[peer], {}, clock));
                ++clock;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            contexts[0].advance_allowed = true;
        } else {
            stage = "completeness stall";
            contexts[0].advance_allowed = true;
            // A stalled presentation peer must produce MP-33 after 3s of completeness wait.
            for (unsigned i = 0; i < 30; ++i) require(drivers[0](contexts[0], {}, clock++));
            clock += 3001;
            require(drivers[0](contexts[0], {}, clock++));
            expect(viewer::lan_message(host->view()).find("Waiting for Opponent") != std::string::npos,
                "production facade exposes the delayed completeness overlay");
            contexts[1].advance_allowed = true;
        }
        if (abrupt) {
            stage = "abrupt disconnect recovery";
            if (speed_during_departure) {
                expect(host->request_speed(3), "UI queues speed just before the loss deadline");
                clock += 30'001;
                const auto result = drivers[0](contexts[0], {}, clock++);
                expect(!result && result.error().code == net::session_errors::stalled,
                    "expired missing input ends as connection loss even with an optional speed request");
                expect(host->view().phase == viewer::LanPhase::ended && !host->view().victory && !host->view().departure,
                    "speed admission cannot turn an expired wait into a departure win");
                expect(host->view().options.tactical_speed == 4 && rates[0] == rates[1],
                    "unexecuted speed request never changes local pacing");
                join->cancel();
                return;
            }
            join->cancel(); // Abort the real ordered TCP stream without a quit frame.
            while (host->view().phase != viewer::LanPhase::ended) {
                expect(std::chrono::steady_clock::now() < deadline, "disconnect result deadline");
                const auto result = drivers[0](contexts[0], {}, clock++);
                if (!result) expect(result.error().code == net::session_errors::stalled, "lone survivor receives typed connection loss");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            expect(!host->view().departure && !host->view().victory
                && viewer::lan_message(host->view()).starts_with("Connection lost: the match could not continue"),
                "unconfirmed two-peer close shows connection loss, never a fabricated opponent quit or win");
            if (departed_ahead) expect(worlds[0].completed_tick() <= 160,
                "maximum-lead loss never executes beyond the validated receive frontier");
            return;
        }
        stage = "intentional quit agreement";
        const tactical::PlayerCommand quit{{150, 1, 1}, {}, tactical::QuitPayload{}};
        require(drivers[0](contexts[0], std::span(&quit, 1), clock++));
        while (!host->view().departure || !join->view().departure) {
            expect(std::chrono::steady_clock::now() < deadline, "quit result deadline");
            for (std::size_t peer = 0; peer < 2; ++peer) require(drivers[peer](contexts[peer], {}, clock));
            ++clock;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        expect(host->view().departure->state == net::DepartureState::match_ended &&
            join->view().departure->state == net::DepartureState::won_by_departure, "per-seat typed quit outcomes");
        expect(host->view().victory == false && join->view().victory == true, "quitter loses and opponent wins");
        expect(!viewer::lan_escape_aborts(host->view()) && !viewer::lan_escape_aborts(join->view()),
            "real decided LAN peers route Escape to their end panels");
        expect(host->view().departure->event.reason == net::DepartureReason::quit, "intentional departure is typed");
        expect(hashes[0] == hashes[1], "quit tick is agreed and replayed identically");
        const auto result = host->view();
        stage = "ended match drains and releases TCP before view destruction";
        const auto end_ticks = std::array{worlds[0].completed_tick(), worlds[1].completed_tick()};
        while (host->view().connected || join->view().connected) {
            expect(std::chrono::steady_clock::now() < deadline, "ordered result close deadline");
            for (std::size_t peer = 0; peer < 2; ++peer) require(drivers[peer](contexts[peer], {}, clock));
            ++clock;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        expect(worlds[0].completed_tick() == end_ticks[0] && worlds[1].completed_tick() == end_ticks[1],
            "close drainage never steps an ended world");
        expect(host->view().departure->event.reason == net::DepartureReason::quit &&
            join->view().departure->event.reason == net::DepartureReason::quit,
            "ordered close cannot replace the final quit with a disconnect");
        expect(viewer::try_abort_lan(*host, nullptr), "ended result cleanup succeeds");
        expect(host->view().phase == result.phase && host->view().victory == result.victory &&
            host->view().message == result.message && host->view().departure->state == result.departure->state,
            "terminal cleanup retains departure and result diagnostics");
}
}
