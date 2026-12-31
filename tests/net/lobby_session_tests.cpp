#include "eawr/net/lobby_session.hpp"
#include "eawr/net/galactic_lobby.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "fake_transport.hpp"
#include "setup_test_support.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/mods/save_description.hpp"
#include "../../apps/viewer/src/checkpoint_lobby_model.hpp"
#include "../support/temp_dir.hpp"
#include <functional>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

#include <iostream>
#include <map>
#include <set>

namespace {
using namespace setup_test;
using eawr::core::Result;
net::LobbySelection selection(unsigned peer) {
    return {"guest-" + std::to_string(peer), "mod-side-" + std::to_string(peer % 3), peer, peer % 3 + 1, peer + 1};
}
struct ProviderOwner {
    std::shared_ptr<eawr::platform::ThreadWorkerAdapter> executor;
    net::DesyncMonitor monitor;
    ProviderOwner(std::shared_ptr<eawr::platform::ThreadWorkerAdapter> workers, net::MessageTransport& transport)
        : executor(std::move(workers)), monitor(transport) {}
};
struct Room {
    eawr::testing::FakeNetwork network;
    std::shared_ptr<eawr::platform::ThreadWorkerAdapter> executor;
    std::vector<std::unique_ptr<eawr::testing::FakeTransport>> transports;
    std::vector<net::LobbySession> sessions;
    std::vector<net::MessageTransport*> streams;
    std::vector<std::pair<net::PeerIndex, net::LobbyReason>> removed;
    std::function<void(net::PeerIndex)> on_remove; // runs inside the host's remove_peer hook
    bool mismatch{}, perturb{}, invalid_start{}, fail_provider{}, team_rules{}, fail_credential_offer{}, follow_other{}, guest_lacks_map{};
    std::optional<sim::MatchAgreement> host_identity, client_identity;
    // Online room mesh hooks (N4): the Start gate and the Lock before the commitment. Off unless `gate` is set.
    bool gate{}, mesh_ok{true}, lock_ok{true};
    unsigned contexts{}, builds{}, locks{}, lock_polls{}, lock_calls{};
    bool async_lock{}, async_confirm{}, async_refuse{}, early_lock{};
    // #6045: the offer hook answers "pending" for the peers in `held_offers` (a campaign derivation still running on a worker)
    // and, once `offer_fails` is set, fails with its own diagnostic instead.
    std::set<unsigned> held_offers;
    bool offer_fails{};
    bool any_options{}; // The validator accepts option bytes of any mode, not only this fixture's single byte.
    unsigned offer_calls{};
    bool concurrent_prepare{}, bad_offer{}, bad_map{};
    std::string bad_input_domain, bad_state_domain;
    // The preparation inputs are the skirmish's real match identity; with `old_sandbox_peer`, peer 1 claims the previous Lua sandbox policy.
    bool skirmish_inputs{}, old_sandbox_peer{};
    unsigned bad_mounts{};
    bool alias_mount_names{};
    std::vector<std::uint8_t> host_mods; // The mod description the host opens its room with.
    std::optional<eawr::core::PreparedContentIdentity> admission_content;
    std::vector<std::string> setup_evidence;
    std::map<unsigned, unsigned> offers_by_peer, discarded;
    explicit Room(unsigned count = 2, std::size_t workers = 1, net::LobbyLimits limits = {}, bool early = false, bool concurrent = false,
        std::vector<std::uint8_t> initial_host_mods = {},
        std::optional<eawr::core::PreparedContentIdentity> content = {}, bool defer_initial_pumps = false)
        : network(count), executor(std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers)), streams(count, nullptr), early_lock(early) {
        concurrent_prepare = concurrent; host_mods = std::move(initial_host_mods);
        admission_content = std::move(content);
        for (unsigned peer = 0; peer < count; ++peer) transports.push_back(std::make_unique<eawr::testing::FakeTransport>(network, peer));
        sessions.push_back(require(net::LobbySession::host(*transports[0], "test-room", std::min(count, net::max_lobby_seats),
            selection(0), 1, {"data/art/maps/test.ted", {0}}, hooks(0), limits)));
        for (unsigned peer = 1; peer < count; ++peer) sessions.push_back(require(net::LobbySession::join(*transports[peer], "test-room", 0, hooks(peer), limits)));
        for (unsigned peer = 1; peer < std::min(count, net::max_lobby_seats); ++peer)
            require(host().admit(peer, "identity-" + std::to_string(peer), selection(peer), peer + 1, revision()));
        if (!defer_initial_pumps) rounds(3);
    }
    net::LobbySession& host() { return sessions[0]; }
    net::LobbySession& client() { return sessions[1]; }
    std::uint64_t revision() { return host().snapshot().revision; }
    net::LobbyHooks hooks(unsigned peer) {
        net::LobbyHooks value;
        value.admission_content = admission_content;
        value.setup_difference = [this](std::string summary) { setup_evidence.push_back(std::move(summary)); };
        if (peer == 0) value.mounted_mods = host_mods;
        if (concurrent_prepare) {
            value.preparation_mounts = [this, peer](const net::LobbySnapshot&, const net::SetupOffer* prepared) {
                std::vector<eawr::core::ContentLayerIdentity> layers{
                    {"Fixture leaf", sim::identity_domain("leaf", "content A").digest},
                    {"Fixture parent", sim::identity_domain("parent", "content B").digest}};
                if (peer == 1 && alias_mount_names) { layers[0].name = "Workshop copy"; layers[1].name = "Manual folder"; }
                if (peer == 1 && ((bad_mounts == 1 && !prepared) || (bad_mounts == 2 && prepared))) layers[0].digest[0] ^= 1;
                if (peer == 1 && bad_mounts == 3) std::swap(layers[0], layers[1]);
                if (peer == 1 && bad_mounts == 4 && !prepared) return Result<std::vector<eawr::core::ContentLayerIdentity>>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, ""));
                if (peer == 1 && bad_mounts == 5 && !prepared) return Result<std::vector<eawr::core::ContentLayerIdentity>>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, " 	 "));
                return Result<std::vector<eawr::core::ContentLayerIdentity>>::success(std::move(layers));
            };
            value.preparation_inputs = [this, peer](const net::LobbySnapshot&, const std::vector<net::SetupSeat>&) {
                if (skirmish_inputs) {
                    eawr::units::UnitTables tables;
                    eawr::skirmish::StartInputs inputs;
                    inputs.map = "data/art/maps/test.ted"; inputs.map_sha256 = std::string(64, 'a'); inputs.tables = &tables;
                    if (peer == 1 && old_sandbox_peer) inputs.sandbox_policy = "eawr-lua-sandbox-v3";
                    return Result<std::vector<sim::IdentityDomain>>::success(eawr::skirmish::match_identity(inputs).domains);
                }
                sim::MatchIdentity identity;
                for (const auto* domain : {"build", "mod-order", "mod-bytes", "roster", "seats", "seed", "options", "rules"})
                    identity.domains.push_back(sim::identity_domain(domain, peer == 1 && bad_input_domain == domain ? "different" : "same"));
                return Result<std::vector<sim::IdentityDomain>>::success(sim::compute_match_identity(std::move(identity)).domains);
            };
            value.preparation_domains = [this, peer](const net::SetupOffer&) {
                sim::MatchIdentity identity;
                for (const auto* domain : {"gc-ai-controllers", "gc-prepared-owner", "gc-prepared-provider", "gc-tick-zero"})
                    identity.domains.push_back(sim::identity_domain(domain, peer == 1 && bad_state_domain == domain ? "different" : "same"));
                return Result<std::vector<sim::IdentityDomain>>::success(sim::compute_match_identity(std::move(identity)).domains);
            };
            value.discard_preparation = [this, peer] { ++discarded[peer]; };
        }
        value.follow_choice = [this](const net::LobbySnapshot&, net::LobbySnapshot& candidate, net::PeerIndex who) {
            if (follow_other) for (auto& seat : candidate.seats) if (seat.peer != who && seat.peer != 0) ++seat.selection.colour;
            return Result<void>::success();
        };
        value.validate = [this, peer](const net::LobbySnapshot& snapshot, bool starting) {
            if (guest_lacks_map && peer == 1) return Result<void>::failure(net::lobby_missing_map_diagnostic(snapshot.game.map));
            if (snapshot.game.map != "data/art/maps/test.ted"
                || (!any_options && (snapshot.game.options.size() != 1 || snapshot.game.options[0] > 5)) || (starting && invalid_start))
                return Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::invalid_choice, "synthetic map/options/team validation"));
            for (const auto& seat : snapshot.seats) if (seat.selection.name.empty() || seat.selection.faction == "unavailable"
                || seat.selection.colour > 100 || seat.selection.team > 100 || seat.selection.slot > 100)
                return Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::invalid_choice, "synthetic loaded choice validation"));
            if (starting && team_rules) {
                std::map<std::uint32_t, std::string> teams;
                for (const auto& seat : snapshot.seats) {
                    const auto [team, inserted] = teams.emplace(seat.selection.team, seat.selection.faction);
                    if (!inserted && team->second != seat.selection.faction)
                        return Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::invalid_choice,
                            "Players sharing a team must choose the same faction."));
                }
                if (teams.size() < 2) return Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::invalid_choice,
                    "Choose at least two different teams."));
            }
            return Result<void>::success();
        };
        value.offer = [this, peer](const net::LobbySnapshot& snapshot, const std::vector<net::SetupSeat>& roster) {
            ++offer_calls;
            ++offers_by_peer[peer];
            if (offer_fails) return Result<net::SetupOffer>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "synthetic derivation failure"));
            if (held_offers.contains(peer)) return Result<net::SetupOffer>::failure(net::start_pending_diagnostic("derivation running"));
            if (fail_credential_offer) {
                eawr::core::Diagnostic error; error.code = "EAWR-NET-1022"; error.message = "Partial credential row delivery failed.";
                return Result<net::SetupOffer>::failure(std::move(error));
            }
            auto initial = human_setup(static_cast<unsigned>(snapshot.capacity)); initial.seed += snapshot.game.options[0];
            if (bad_map && peer == 1) {
                initial.skirmish->map_sha256 = std::string(64, 'b');
                for (auto& domain : initial.match_identity->domains) if (domain.name == "map-digest")
                    domain = sim::identity_domain("map-digest", initial.skirmish->map_sha256);
                *initial.match_identity = sim::compute_match_identity(std::move(*initial.match_identity));
            }
            for (auto& player : initial.players) player.team_id = (player.player_id - 1) % 3 + 1;
            for (auto& slot : initial.skirmish->slots) slot.human = std::any_of(roster.begin(), roster.end(), [&](const auto& seat) { return seat.player == slot.player; });
            for (const auto& seat : snapshot.seats) {
                auto& owner = initial.players[seat.player - 1]; owner.team_id = seat.selection.team;
                initial.skirmish->slots[seat.player - 1].colour_index = seat.selection.colour;
            }
            auto selected = offer(); selected.seed = initial.seed;
            if (host_identity) { selected.identity = *host_identity; initial.match_identity = host_identity->content; }
            selected.setup = require(net::encode_skirmish_setup(initial)); selected.seats = roster;
            if (bad_offer && peer == 1) ++selected.input_delay;
            return Result<net::SetupOffer>::success(std::move(selected));
        };
        value.setup = [this, peer](net::MessageTransport& transport, const net::LobbySnapshot&) {
            ++contexts;
            streams[peer] = &transport;
            if (fail_provider && peer == 1) return Result<net::LobbySetupContext>::failure(net::lobby_diagnostic(net::LobbyReason::setup_failed, "provider failed"));
            auto owner = std::make_shared<ProviderOwner>(executor, transport);
            auto local = peer == 0 ? host_identity.value_or(identity()) : client_identity.value_or(identity());
            if (mismatch && peer == 1) local.build = "different-build";
            auto supplied = providers(owner->monitor, *executor, std::move(local), perturb && peer == 1);
            auto build = supplied.build;
            supplied.build = [this, build = std::move(build)](const auto& selected) { ++builds; return build(selected); };
            net::LobbySetupContext context; context.providers = std::move(supplied); context.lifetime = std::move(owner);
            return Result<net::LobbySetupContext>::success(std::move(context));
        };
        value.remove_peer = [this](auto who, auto reason) { removed.emplace_back(who, reason); if (on_remove) on_remove(who); };
        value.mesh_complete = [this] {
            return gate && !mesh_ok ? Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::mesh_incomplete, "synthetic incomplete mesh"))
                : Result<void>::success();
        };
        value.lock_at_start = early_lock && peer == 0;
        value.lock_room_progress = [this] {
            ++lock_calls;
            if (!async_lock) return Result<bool>::success(true);
            ++lock_polls;
            if (async_refuse) {
                auto error = net::lobby_diagnostic(net::LobbyReason::mesh_incomplete, "Start raced a player joining.");
                error.code = "EAWR-NET-1774"; return Result<bool>::failure(std::move(error));
            }
            return Result<bool>::success(async_confirm);
        };
        value.lock_room = [this] {
            if (gate) ++locks;
            return gate && !lock_ok ? Result<void>::failure(net::lobby_diagnostic(net::LobbyReason::mesh_incomplete, "synthetic lock refusal"))
                : Result<void>::success();
        };
        return value;
    }
    void round(std::uint64_t delta = 1) {
        network.round += delta;
        for (auto& session : sessions) require(session.pump(network.round));
    }
    void rounds(unsigned count) { for (unsigned i = 0; i < count; ++i) round(); }
    void all_ready() {
        round(2000); // Human-paced actions begin a fresh bounded request window.
        for (auto& session : sessions) require(session.request(net::LobbyAction::ready, revision()));
        rounds(3);
        for (const auto& seat : host().snapshot().seats) expect(seat.ready, "every seat explicitly readies same revision");
    }
    void propose() { all_ready(); require(host().start(revision())); rounds(3); }
    void commit() {
        propose();
        for (unsigned peer = 1; peer < sessions.size(); ++peer) require(sessions[peer].accept_setup());
        for (unsigned i = 0; i < 50 && client().snapshot().phase != net::LobbyPhase::committed; ++i) round();
        expect(host().snapshot().phase == net::LobbyPhase::committed && client().snapshot().phase == net::LobbyPhase::committed, "host commits only after setup agreement");
    }
    void inject(unsigned from, unsigned to, net::LobbyFrame frame) { require(transports[from]->send(to, require(net::encode_lobby_frame(frame)))); }
};
void skirmish_content_admission() {
    eawr::core::PreparedContentIdentity content(sim::identity_domain("room", "same").digest);
    content.layers.push_back({"Fixture (Workshop 123)", sim::identity_domain("layer", "same").digest});
    Room equal(2, 1, {}, false, false, {}, content);
    expect(std::get<net::LobbySnapshot>(require(net::decode_lobby_frame(require(net::encode_lobby_frame(equal.host().snapshot())))))
        == equal.host().snapshot(), "room content survives the canonical codec");
    equal.commit();
    Room changed(2, 1, {}, false, false, {}, content, true);
    auto snapshot = changed.host().snapshot(); snapshot.content->layers[0].digest[0] ^= 1;
    changed.network.inbox[1].clear();
    changed.inject(0, 1, snapshot);
    changed.network.round += 10;
    require(changed.client().pump(changed.network.round));
    expect(!changed.client().notice(), "guest keeps the reliable stream alive until the host acknowledges the refusal");
    changed.network.round += 10; require(changed.client().pump(changed.network.round));
    expect(changed.contexts == 0, "waiting for acknowledgement never creates setup");
    auto renamed_host = changed.host().snapshot().seats.front().selection; renamed_host.name = "Renamed host";
    require(changed.host().request(net::LobbyAction::select, changed.host().snapshot().revision, std::move(renamed_host)));
    changed.network.round += 10; require(changed.host().pump(changed.network.round));
    changed.network.round += 10;
    const auto refused = changed.client().pump(changed.network.round);
    expect(!refused && refused.error().code == "EAWR-NET-1609"
        && refused.error().message.find("mod content/order differs at layer 1") != std::string::npos
        && refused.error().message.find("; host ") != std::string::npos
        && refused.error().message.find(" vs you ") != std::string::npos
        && refused.error().message.find("update the Workshop item 123 on both PCs") != std::string::npos,
        "changed content is refused at JOIN with the existing named layer diagnostic and both values");
    expect(changed.contexts == 0, "content refusal precedes setup and cannot become 0304");
    expect(changed.host().notice() && changed.host().notice()->message == refused.error().message
        && changed.host().snapshot().phase == net::LobbyPhase::staging && changed.host().snapshot().seats.size() == 1,
        "host retains the named refusal across a newer staging revision and frees only the refusing seat");
    Room no_ack(2, 1, {}, false, false, {}, content, true);
    auto invalid_content = no_ack.host().snapshot(); invalid_content.content->digest[0] ^= 1;
    no_ack.network.inbox[1].clear(); no_ack.inject(0, 1, invalid_content); no_ack.network.round += 10;
    require(no_ack.client().pump(no_ack.network.round));
    const auto timed_out = no_ack.client().pump(no_ack.network.round + 5'000);
    expect(!timed_out && timed_out.error().code == "EAWR-NET-1609"
        && timed_out.error().message.starts_with("mod content differs"),
        "a missing refusal acknowledgement stays bounded and preserves the named local cause");
    Room closed(2, 1, {}, false, false, {}, content, true);
    auto closed_content = closed.host().snapshot(); closed_content.content->digest[0] ^= 1;
    closed.network.inbox[1].clear(); closed.inject(0, 1, closed_content); closed.network.round += 10;
    require(closed.client().pump(closed.network.round));
    closed.network.open[0] = false;
    const auto closed_result = closed.client().pump(++closed.network.round);
    expect(!closed_result && closed_result.error().code == "EAWR-NET-1609"
        && closed_result.error().message.starts_with("mod content differs"),
        "an attachment close preserves the pending admission mismatch");
    Room different_map;
    different_map.bad_map = true; different_map.propose();
    static_cast<void>(different_map.client().accept_setup()); different_map.rounds(5);
    expect(!different_map.setup_evidence.empty()
        && different_map.setup_evidence.front().starts_with("The selected map differs between players."),
        "a different selected map produces a clear refusal before start");
    Room evidence;
    evidence.bad_offer = true; evidence.propose(); static_cast<void>(evidence.client().accept_setup()); evidence.rounds(5);
    expect(!evidence.setup_evidence.empty(), "an offer mismatch keeps full local evidence before wire truncation");
    const auto& summary = evidence.setup_evidence.front();
    const auto wire_at = summary.find(",wire_hex=");
    expect(wire_at != std::string::npos, "failure evidence retains the decodable frozen snapshot bytes");
    const auto wire_end = summary.find('}', wire_at);
    const auto wire = summary.substr(wire_at + 10, wire_end - wire_at - 10);
    Bytes snapshot_wire;
    for (std::size_t i = 0; i < wire.size(); i += 2)
        snapshot_wire.push_back(static_cast<std::uint8_t>(std::stoul(wire.substr(i, 2), nullptr, 16)));
    const auto frozen = std::get<net::LobbySnapshot>(require(net::decode_lobby_frame(snapshot_wire)));
    expect(frozen.phase == net::LobbyPhase::starting && frozen.frozen_revision != 0,
        "the retained snapshot decodes to the exact frozen Start revision");
    for (const auto* field : {"expected_snapshot={room=", "revision=", "frozen_revision=", "snapshot=", "expected_offer={", "received_offer={",
            "seed=", "domain=", "setup=", "seats=", "input_delay=", "final_tick_count=", "recovery="})
        expect(summary.find(field) != std::string::npos, std::string("offer evidence retains ") + field);
}
// #11308: a guest without the selected map tells the host before it leaves; the room does not need a content identity for it.
void missing_map_admission() {
    constexpr std::string_view reason = "The selected map is unavailable: test.ted. Install the same map on both computers.";
    const auto missing = net::lobby_missing_map_diagnostic("data/art/maps/test.ted");
    expect(missing.message == reason && missing.code == "EAWR-NET-1603" && net::is_lobby_missing_map(missing), "a missing map is refused by its file name");
    expect(net::lobby_missing_map_diagnostic("bare").message.find(": bare.") != std::string::npos
        && net::is_lobby_missing_map(net::lobby_missing_map_diagnostic(""))
        && net::lobby_missing_map_diagnostic(std::string(1024, 'm')).message.ends_with("Install the same map on both computers."),
        "a bare, empty or oversized map name keeps the whole sentence");
    // The host changes the map while the guest sits in the room.
    const auto change_map = [](Room& room) {
        room.guest_lacks_map = true;
        require(room.host().set_game({"data/art/maps/test.ted", {1}}, room.revision()));
        ++room.network.round;
        require(room.client().pump(room.network.round));
    };
    const auto refused_locally = [&](const Result<void>& result) { return !result && result.error().message == reason && result.error().code == missing.code; };
    Room room(3);
    change_map(room);
    require(room.host().pump(++room.network.round));
    expect(refused_locally(room.client().pump(++room.network.round)), "the guest leaves with its own named reason once the host has it");
    expect(room.host().notice() && room.host().notice()->reason == net::LobbyReason::invalid_choice
        && room.host().notice()->message == "guest-1: " + std::string(reason), "the host's notice names the player, the reason and the map");
    expect(!room.host().chat_history().empty() && room.host().chat_history().back().text == room.host().notice()->message,
        "the room's chat says why the seat emptied");
    const auto& seats = room.host().snapshot().seats;
    expect(room.host().snapshot().phase == net::LobbyPhase::staging && seats.size() == 2 && seats[0].peer == 0 && seats[1].peer == 2,
        "only the refusing seat is freed and the room stays open");
    expect(std::count(room.removed.begin(), room.removed.end(), std::pair{net::PeerIndex{1}, net::LobbyReason::invalid_choice}) == 1,
        "the seat is released once, by its reason");
    // An older host does not know this report: it answers with its ordinary rejection, and the guest must not wait any longer.
    Room older;
    change_map(older);
    older.network.inbox[0].clear();
    older.inject(0, 1, net::LobbyRejected{{"test-room", older.revision(), net::LobbyReason::malformed, "invalid guest content refusal"}});
    expect(refused_locally(older.client().pump(++older.network.round)), "an older host's rejection ends the wait at once with the local reason");
    Room silent;
    change_map(silent);
    expect(refused_locally(silent.client().pump(silent.network.round + 5'000)), "a missing acknowledgement stays bounded");
    Room closed;
    change_map(closed);
    closed.network.open[0] = false;
    expect(refused_locally(closed.client().pump(++closed.network.round)), "a closed link keeps the named local reason");
    // Any other refusal from a guest is still not one the host acts on.
    Room other;
    other.inject(1, 0, net::LobbyRejected{{"test-room", other.revision(), net::LobbyReason::invalid_choice, "another reason"}});
    other.inject(1, 0, net::LobbyRejected{{"test-room", other.revision(), net::LobbyReason::setup_failed, std::string(reason)}});
    other.inject(1, 0, net::LobbyRejected{{"test-room", other.revision() + 1, net::LobbyReason::invalid_choice, std::string(reason)}});
    require(other.host().pump(++other.network.round));
    expect(other.host().snapshot().seats.size() == 2 && !other.host().notice(), "a guest cannot report an unknown reason, a wrong category or a future revision");
}
void revised_layer_join() {
    const auto root = std::filesystem::temp_directory_path() / ("eawr-revised-lobby-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path root; ~Cleanup() { eawr::testing::remove_temp_directory(root); } } cleanup{root};
    const auto base = root / "base";
    const auto revised = root / "revised";
    std::filesystem::create_directories(base / "xml");
    std::filesystem::create_directories(revised / "xml");
    std::ofstream(base / "xml" / "SelectionControls.xml") << "stock";
    std::ofstream(revised / "xml" / "SelectionControls.xml") << "presentation";
    const eawr::vfs::MountSpec stock{"base", base, "data", {}};
    const eawr::vfs::MountSpec layer{std::string(eawr::vfs::revised_layer_id), revised, "data", {}};
    const auto make_identity = [&](std::vector<eawr::vfs::MountSpec> mounts) {
        auto filesystem = require(eawr::vfs::Vfs::mount(mounts));
        auto data = require(eawr::skirmish::read_data_identity(filesystem));
        auto result = identity();
        for (auto& domain : result.content.domains) {
            if (domain.name == "ai-data") domain = sim::identity_domain("ai-data", data.ai_data_digest);
            if (domain.name == "script-manifest") domain = sim::identity_domain("script-manifest", data.script_manifest_digest);
        }
        result.content = sim::compute_match_identity(std::move(result.content));
        return result;
    };
    Room room;
    room.host_identity = make_identity({layer, stock});
    room.client_identity = make_identity({stock});
    room.commit();
    auto host = require(room.host().take_result());
    auto guest = require(room.client().take_result());
    expect(host.setup().adapter().state_hash() == guest.setup().adapter().state_hash(),
        "host with Revised and guest without agree on the simulation digest");
}
void codec() {
    expect(net::sanitize_lobby_text("a\xe2\x80\x8e" "b\xe2\x80\x8f" "c\xd8\x9c" "d", 128) == "abcd", "all directional marks are stripped from room labels/chat");
    expect(net::lobby_diagnostic(net::LobbyReason::recovery_unavailable, "").code == "EAWR-NET-1615", "coordinator-reserved recovery refusal reason");
    Room room;
    const auto snapshot = room.host().snapshot();
    const std::vector<net::LobbyFrame> frames{
        snapshot, net::LobbyRequest{"test-room", snapshot.revision, net::LobbyAction::select, selection(1)},
        net::LobbyChatRequest{"test-room", "hello"}, net::LobbyChat{"test-room", 1, sim::SeatId{1}, "guest-0", "hello"},
        net::LobbySetupFrame{"test-room", snapshot.revision, {net::setup_start_kind}},
        net::LobbyCancel{{"test-room", snapshot.revision, net::LobbyReason::not_ready, "not ready"}},
        net::LobbyClosed{{"test-room", snapshot.revision, net::LobbyReason::host_closed, "closed"}},
        net::LobbyRejected{{"test-room", snapshot.revision, net::LobbyReason::stale_revision, "stale"}},
        net::LobbyModsRefresh{"test-room", {3, 1, 0, 0, 0, 0}}
    };
    for (const auto& frame : frames) {
        auto bytes = require(net::encode_lobby_frame(frame));
        expect(require(net::encode_lobby_frame(require(net::decode_lobby_frame(bytes)))) == bytes, "canonical room frame round trip");
        for (std::size_t size = 0; size < bytes.size(); ++size) expect(!net::decode_lobby_frame(std::span(bytes).first(size)), "truncated room frame refused");
        bytes.push_back(0); expect(!net::decode_lobby_frame(bytes), "trailing room bytes refused");
    }
    expect(!net::encode_lobby_frame(net::LobbyModsRefresh{"test-room", {}}), "an empty host mod refresh is refused");
    expect(!net::encode_lobby_frame(net::LobbyModsRefresh{"test-room", {9, 1, 0, 0, 0, 0}}), "an invalid host mod refresh is refused");
    expect(!net::decode_lobby_frame(Bytes(net::max_lobby_frame_bytes + 1)), "oversized frame rejected before allocation");
    auto bytes = require(net::encode_lobby_frame(snapshot)); bytes[1] = 1;
    expect(!net::decode_lobby_frame(bytes), "unsupported frame version");
    bytes = require(net::encode_lobby_frame(snapshot)); std::fill_n(bytes.begin() + 5, 4, std::uint8_t{255});
    expect(!net::decode_lobby_frame(bytes), "forged text length rejected");
    auto invalid = snapshot; invalid.seats[1].seat = invalid.seats[0].seat;
    expect(!net::encode_lobby_frame(invalid), "duplicate seat rejected");
    invalid = snapshot; invalid.seats[1].peer = invalid.host;
    expect(!net::encode_lobby_frame(invalid), "duplicate peer rejected");
    invalid = snapshot; invalid.phase = net::LobbyPhase::starting;
    expect(!net::encode_lobby_frame(invalid), "Start snapshot requires exact frozen revision and readiness");
    expect(net::sanitize_lobby_text("a\n\t\x1b" "b\xE2\x80\xAE" "c", 64) == "a   bc", "control and directional override sanitization");
    auto chat = require(net::encode_lobby_frame(net::LobbyChatRequest{"test-room", "a b"}));
    chat[chat.size() - 2] = 0;
    const auto repaired = std::get<net::LobbyChatRequest>(require(net::decode_lobby_frame(chat)));
    expect(repaired.text.find('\0') == std::string::npos, "embedded NUL text is sanitized at intake");
    invalid = snapshot; invalid.seats[1].selection.name = "GuEsT-0";
    expect(!net::encode_lobby_frame(invalid), "case-insensitive duplicate guest names refused");
    invalid = snapshot; invalid.mounted_mods = {3, 1, 0, 0, 0, 0};
    const auto with_mods = require(net::encode_lobby_frame(invalid));
    expect(std::get<net::LobbySnapshot>(require(net::decode_lobby_frame(with_mods))).mounted_mods == invalid.mounted_mods,
        "mounted description survives the lobby snapshot");
    auto old_mods = with_mods;
    // #6552: the refusal names the version it got and the one the mods library writes today.
    const auto written = eawr::mods::encode_description({true, {}});
    expect(written && *written == invalid.mounted_mods, "the lobby takes the description format this build writes");
    for (const unsigned version : {1U, 2U, eawr::mods::kDescriptionVersion + 1U}) {
        const auto refusal = "mod list version " + std::to_string(version) + ", this build needs version "
            + std::to_string(eawr::mods::kDescriptionVersion);
        old_mods[old_mods.size() - 7] = static_cast<std::uint8_t>(version);
        const auto received = net::decode_lobby_frame(old_mods);
        auto sent = invalid; sent.mounted_mods.front() = static_cast<std::uint8_t>(version);
        const auto encoded = net::encode_lobby_frame(sent);
        const auto refreshed = net::encode_lobby_frame(net::LobbyModsRefresh{"test-room", sent.mounted_mods});
        expect(!received && received.error().message.find(refusal) != std::string::npos,
            "a received mod description of another version is refused by name: " + std::to_string(version));
        expect(!encoded && encoded.error().message.find(refusal) != std::string::npos && !refreshed
            && refreshed.error().message.find(refusal) != std::string::npos,
            "a sent mod description of another version is refused by name: " + std::to_string(version));
    }
    auto forged_mods = with_mods;
    forged_mods[forged_mods.size() - 3] = 1;
    expect(!net::decode_lobby_frame(forged_mods), "an oversized mod count in a received snapshot is refused");
    invalid.mounted_mods = {3, 1, 1, 1, 0, 0};
    expect(!net::encode_lobby_frame(invalid), "excessive mounted mod count is refused");
    invalid.mounted_mods = {3, 1, 1, 0, 0, 0, 1, 255, 255, 255, 255};
    expect(!net::encode_lobby_frame(invalid), "excessive mounted mod string is refused");
}
void authority_and_revisions() {
    Room room;
    expect(room.host().snapshot() == room.client().snapshot(), "host owns authoritative room snapshots");
    expect(!room.client().set_game({"data/art/maps/test.ted", {1}}, room.revision())
        && !room.client().assign(0, selection(0), 1, room.revision()) && !room.client().start(room.revision())
        && !room.client().kick(0, room.revision()) && !room.client().close(), "host-only controls denied locally");
    room.all_ready(); const auto old_revision = room.revision();
    auto name = selection(1); name.name = "another guest";
    require(room.client().request(net::LobbyAction::select, old_revision, name)); room.rounds(3);
    expect(room.revision() > old_revision && room.host().snapshot().seats[0].ready && room.host().snapshot().seats[1].ready,
        "name-only change preserves all ready flags");
    require(room.client().chat("hello")); room.rounds(3);
    expect(room.host().snapshot().seats[1].ready, "chat preserves readiness");
    room.inject(1, 0, net::LobbyRequest{"test-room", old_revision, net::LobbyAction::unready, {}}); room.rounds(3);
    expect(room.host().snapshot().seats[1].ready && room.client().notice()->reason == net::LobbyReason::stale_revision, "stale requests cannot change room state");
    for (unsigned field = 0; field < 5; ++field) {
        room.all_ready(); const auto before = room.revision(); auto changed = room.host().snapshot().seats[1].selection;
        if (field == 0) ++changed.colour;
        if (field == 1) ++changed.team;
        if (field == 2) changed.faction = "mod-extra-side";
        if (field == 3) ++changed.slot;
        require(room.host().assign(1, changed, field == 4 ? 1 : 2, before)); room.rounds(3);
        expect(room.host().snapshot().seats[0].ready && !room.host().snapshot().seats[1].ready && room.revision() > before,
            "colour/team/faction/slot/owner edits clear only the edited seat's ready flag");
    }
    room.all_ready(); require(room.host().set_game({"data/art/maps/test.ted", {1}}, room.revision())); room.rounds(3);
    expect(!room.client().snapshot().seats[1].ready, "advanced option changes clear readiness");
    const auto before = room.host().snapshot();
    expect(!room.host().set_game({"missing-map", {0}}, room.revision()), "loaded map validator rejects missing map");
    auto invalid = selection(1); invalid.faction = "unavailable";
    require(room.client().request(net::LobbyAction::select, room.revision(), invalid)); room.rounds(3);
    expect(room.host().snapshot() == before, "invalid choice leaves snapshot unchanged");
    auto duplicate = selection(1); duplicate.name = "GUEST-0";
    require(room.client().request(net::LobbyAction::select, room.revision(), duplicate)); room.rounds(3);
    expect(room.host().snapshot() == before, "duplicate guest name never changes authoritative state");
    room.inject(1, 0, room.host().snapshot()); room.rounds(3);
    expect(room.host().snapshot() == before, "joiner cannot forge authoritative snapshots");
    room.inject(1, 0, net::LobbyRequest{"another-room", room.revision(), net::LobbyAction::leave, {}}); room.rounds(3);
    expect(room.host().snapshot() == before, "room identity isolates requests");
    require(room.transports[1]->send(0, Bytes(net::max_lobby_frame_bytes + 1))); room.rounds(3);
    expect(room.host().snapshot() == before, "oversized sender frame never mutates room");
    expect(!room.host().pump(room.network.round - 1), "caller clock must be monotonic");
}
void chat_contracts() {
    net::LobbyLimits limits; limits.chat_history = 3;
    Room room(3, 1, limits);
    for (unsigned i = 0; i < 4; ++i) require(room.client().chat("line-" + std::to_string(i)));
    room.rounds(3);
    expect(room.host().chat_history().size() == 3 && room.client().chat_history() == room.host().chat_history()
        && room.sessions[2].chat_history() == room.host().chat_history(), "bounded host-sequenced chat is identical at every peer");
    expect(room.host().chat_history().front().sequence == 2 && room.host().chat_history().back().sequence == 4, "chat sequence survives history eviction");
    require(room.client().chat("rate-limited")); room.rounds(3);
    expect(room.host().chat_history().back().sequence == 4 && room.client().notice()->reason == net::LobbyReason::chat_limit, "host bounds per-peer chat rate");
    require(room.sessions[2].chat("independent budget")); room.rounds(3);
    expect(room.host().chat_history().back().sequence == 5, "different seats have independent chat budgets");
    std::string unicode;
    for (unsigned i = 0; i < 200; ++i) unicode += "\xE2\x82\xAC";
    room.round(2000); require(room.client().chat(unicode)); room.rounds(3);
    expect(room.host().chat_history().back().text.size() == 510, "local oversized chat truncates safely at a three-byte character boundary");
    room.inject(1, 0, net::LobbyChat{"test-room", 999, sim::SeatId{1}, "guest-0", "forged"}); room.rounds(3);
    expect(room.host().chat_history().back().sequence == 6, "joiner cannot assign chat sequence or sender");
    room.inject(0, 1, net::LobbyChat{"test-room", 8, sim::SeatId{1}, "guest-0", "gap"});
    room.rounds(4);
    expect(room.client().snapshot() == room.host().snapshot(), "chat gap requests and adopts a fresh authoritative cursor");
    require(room.host().chat("after resync")); room.rounds(3);
    expect(room.client().chat_history().back().sequence == 7, "chat continues in order after snapshot resync");
}

void recovery_and_budgets() {
    Room stale;
    bool dropped_snapshot{};
    stale.network.fault = [&](auto from, auto to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery fault;
        if (!dropped_snapshot && from == 0 && to == 1 && bytes.front() == net::lobby_snapshot_kind) { fault.drop = true; dropped_snapshot = true; }
        return fault;
    };
    auto renamed = selection(0); renamed.name = "host renamed";
    require(stale.host().assign(0, renamed, 1, stale.revision())); stale.rounds(3);
    expect(stale.client().snapshot().revision < stale.revision(), "fixture withheld one snapshot");
    require(stale.client().request(net::LobbyAction::ready, stale.client().snapshot().revision)); stale.rounds(4);
    expect(stale.client().notice()->reason == net::LobbyReason::stale_revision && stale.client().snapshot() == stale.host().snapshot(),
        "stale rejection carries a fresh snapshot instead of stranding the client");

    Room gap;
    bool dropped_chat{};
    gap.network.fault = [&](auto from, auto to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery fault;
        if (!dropped_chat && from == 0 && to == 1 && bytes.front() == net::lobby_chat_kind) { fault.drop = true; dropped_chat = true; }
        return fault;
    };
    require(gap.host().chat("missed")); require(gap.host().chat("gap")); gap.rounds(5);
    expect(gap.client().snapshot().chat_sequence == 2, "chat gap resynchronizes to the authoritative cursor");
    require(gap.host().chat("third")); gap.rounds(3);
    expect(gap.client().chat_history().back().sequence == 3, "resynchronized client receives subsequent chat");

    Room cursor;
    cursor.network.fault = [](auto from, auto to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery fault;
        fault.drop = from == 0 && to == 1 && bytes.front() == net::lobby_chat_kind; return fault;
    };
    require(cursor.host().chat("withheld")); require(cursor.host().assign(0, renamed, 1, cursor.revision())); cursor.rounds(5);
    expect(cursor.client().snapshot() == cursor.host().snapshot(), "snapshot cursor mismatch also initiates bounded resynchronization");

    Room no_op; no_op.all_ready();
    unsigned snapshots{};
    no_op.network.before_send = [&](auto from, auto, std::span<const std::uint8_t> bytes) { if (from == 0 && bytes.front() == net::lobby_snapshot_kind) ++snapshots; };
    require(no_op.client().request(net::LobbyAction::ready, no_op.revision())); no_op.rounds(3);
    expect(snapshots == 0, "no-op Ready never broadcasts a roster");
    no_op.round(2000);
    require(no_op.client().request(net::LobbyAction::unready, no_op.revision())); no_op.rounds(3);
    expect(snapshots == 1, "changed Unready broadcasts exactly once");
    snapshots = 0;
    require(no_op.client().request(net::LobbyAction::unready, no_op.revision())); no_op.rounds(3);
    expect(snapshots == 0, "no-op Unready never broadcasts a roster");
    no_op.round(2000);
    for (unsigned i = 0; i < 64; ++i) no_op.inject(1, 0, net::LobbyRequest{"test-room", no_op.revision(), net::LobbyAction::unready, {}});
    no_op.rounds(3);
    expect(snapshots == 0 && no_op.client().notice()->reason == net::LobbyReason::resource_limit, "request surplus has a typed budget refusal and no roster amplification");

    Room peers(3);
    peers.inject(2, 1, peers.host().snapshot()); peers.inject(2, 1, net::LobbyRequest{"test-room", peers.revision(), net::LobbyAction::leave, {}});
    peers.rounds(3);
    expect(peers.client().dropped_frames() == 2 && peers.client().snapshot() == peers.host().snapshot(), "joiner drops and counts peer-forged authority frames without failing pump");
}

void send_failures_and_envelopes() {
    Room snapshot_loss(4);
    bool failed{};
    snapshot_loss.network.fail_send = [&](auto from, auto to, std::span<const std::uint8_t> bytes) {
        if (!failed && from == 0 && to == 1 && bytes.front() == net::lobby_snapshot_kind) { failed = true; return true; } return false;
    };
    auto name = selection(0); name.name = "new host name";
    expect(!snapshot_loss.host().assign(0, name, 1, snapshot_loss.revision()), "injected snapshot send failure is reported");
    snapshot_loss.rounds(4);
    expect(snapshot_loss.host().snapshot().seats.size() == 3 && snapshot_loss.sessions[2].snapshot() == snapshot_loss.host().snapshot()
        && snapshot_loss.sessions[3].snapshot() == snapshot_loss.host().snapshot(), "partial snapshot broadcast removes the failed seat and reaches every survivor");

    Room chat_loss(3);
    chat_loss.network.fail_send = [](auto from, auto to, std::span<const std::uint8_t> bytes) { return from == 0 && to == 1 && bytes.front() == net::lobby_chat_kind; };
    expect(!chat_loss.host().chat("send failure"), "injected chat send failure reported"); chat_loss.rounds(3);
    require(chat_loss.host().chat("survivor message")); chat_loss.rounds(3);
    expect(chat_loss.sessions[2].chat_history().back().sequence == 2 && chat_loss.sessions[2].snapshot() == chat_loss.host().snapshot(), "chat failure does not strand a later survivor behind a cursor gap");

    Room kick;
    kick.network.fail_send = [](auto from, auto to, std::span<const std::uint8_t> bytes) { return from == 0 && to == 1 && bytes.front() == net::lobby_closed_kind; };
    require(kick.host().kick(1, kick.revision()));
    expect(kick.host().snapshot().seats.size() == 1 && kick.removed.back().second == net::LobbyReason::kicked
        && !kick.host().admit(1, "identity-1", selection(1), 2, kick.revision()), "failed kick notice cannot retain the seat, identity or reservation");

    Room start(3);
    auto coop = selection(2); coop.team = 1;
    require(start.host().assign(2, coop, 3, start.revision())); start.rounds(3); start.all_ready();
    start.network.fail_send = [](auto from, auto to, std::span<const std::uint8_t> bytes) {
        auto decoded = net::decode_lobby_frame(bytes);
        const auto* snapshot = decoded ? std::get_if<net::LobbySnapshot>(&decoded.value()) : nullptr;
        return from == 0 && to == 1 && snapshot && snapshot->phase == net::LobbyPhase::starting;
    };
    expect(!start.host().start(start.revision()), "failed Start announcement reports the transport failure"); start.rounds(4);
    expect(start.host().snapshot().phase == net::LobbyPhase::staging && !start.host().setup_phase()
        && start.sessions[2].snapshot() == start.host().snapshot(), "failed Start announcement aborts and returns all survivors to staging");
    start.round(2000); require(start.host().request(net::LobbyAction::ready, start.revision()));
    require(start.sessions[2].request(net::LobbyAction::ready, start.revision())); start.rounds(3);
    require(start.host().start(start.revision()));
    expect(start.host().snapshot().phase == net::LobbyPhase::starting, "host can retry Start after announcement failure");

    Room commitment(3);
    require(commitment.host().assign(2, coop, 3, commitment.revision())); commitment.rounds(3); commitment.propose();
    unsigned commit_sends{};
    commitment.network.fail_send = [&](auto from, auto to, std::span<const std::uint8_t> bytes) {
        auto decoded = net::decode_lobby_frame(bytes);
        const auto* snapshot = decoded ? std::get_if<net::LobbySnapshot>(&decoded.value()) : nullptr;
        const bool committing = from == 0 && snapshot && snapshot->phase == net::LobbyPhase::committed;
        if (committing) ++commit_sends;
        return from == 0 && to == 1 && (committing || bytes.front() == net::lobby_closed_kind);
    };
    require(commitment.client().accept_setup()); require(commitment.sessions[2].accept_setup());
    bool commit_failed{};
    for (unsigned i = 0; i < 50 && commitment.sessions[2].snapshot().phase != net::LobbyPhase::closed; ++i) {
        ++commitment.network.round;
        if (!commitment.host().pump(commitment.network.round)) commit_failed = true;
        require(commitment.client().pump(commitment.network.round)); require(commitment.sessions[2].pump(commitment.network.round));
    }
    expect(commit_failed && commit_sends == 2 && commitment.host().snapshot().phase == net::LobbyPhase::closed
        && commitment.sessions[2].snapshot().phase == net::LobbyPhase::closed && !commitment.host().take_result(), "commit failure closes all reachable survivors even when the failed seat also rejects Closed");

    Room envelope; envelope.commit();
    auto host_result = require(envelope.host().take_result()), client_result = require(envelope.client().take_result());
    static_cast<void>(host_result); static_cast<void>(client_result);
    const auto batch = require(net::encode_batch({0, 1, 1, {{{1, sim::SeatId{1}, 0}, Bytes(net::max_batch_bytes - 41, 0xA5)}}}));
    expect(batch.size() == net::max_batch_bytes && net::decode_batch(batch).has_value(), "fixture is a maximal legal sealed batch");
    const auto before = envelope.network.inbox[1].size();
    require(envelope.streams[0]->send(1, batch));
    auto wrapped = require(net::decode_lobby_frame(envelope.network.inbox[1].back().received.frame));
    expect(envelope.network.inbox[1].size() == before + 1 && std::get<net::LobbySetupFrame>(wrapped).frame == batch,
        "maximal legal lockstep batch survives the post-transfer wrapper unchanged");
    require(envelope.streams[0]->send(1, Bytes(net::max_batch_bytes + 5, 0xA5)));
    expect(!envelope.streams[0]->send(1, Bytes(net::max_lobby_payload_bytes + 1, 0xA5)), "wrapper accepts the lockstep inbound bound and rejects excess payload");
}
void admission_kick_close() {
    Room room(3);
    expect(!room.host().admit(1, "extra", selection(1), 2, room.revision()), "occupied stream cannot get a second seat");
    expect(!room.host().kick(0, room.revision()), "host cannot kick itself");
    room.all_ready(); const auto departed_id = room.host().snapshot().seats[1].seat;
    require(room.host().kick(1, room.revision())); room.rounds(3);
    expect(room.client().snapshot().phase == net::LobbyPhase::closed && room.client().notice()->reason == net::LobbyReason::kicked
        && room.removed.back() == std::pair{net::PeerIndex{1}, net::LobbyReason::kicked}, "typed kick closes seat and invokes stream/reservation removal");
    expect(room.host().snapshot().seats[0].ready && room.host().snapshot().seats[1].ready, "a leaving seat keeps the remaining seats ready");
    expect(!room.host().admit(1, "identity-1", selection(1), 2, room.revision()), "kicked admitted identity denied for room lifetime");
    require(room.host().admit(1, "new-identity", selection(1), 2, room.revision()));
    expect(room.host().snapshot().seats[0].ready && room.host().snapshot().seats[1].ready && !room.host().snapshot().seats.back().ready,
        "a joining seat arrives unready and does not unready anyone else");
    expect(room.host().snapshot().seats.back().seat != departed_id, "vacated seat cannot silently become another command identity");
    // New identity requires a fresh local room client, just as the bridge does.
    room.sessions[1] = require(net::LobbySession::join(*room.transports[1], "test-room", 0, room.hooks(1)));
    room.rounds(3); require(room.host().close()); room.rounds(3);
    expect(room.sessions[1].snapshot().phase == net::LobbyPhase::closed && room.sessions[2].snapshot().phase == net::LobbyPhase::closed,
        "host close ends staging for every admitted peer");
    Room leave;
    require(leave.client().request(net::LobbyAction::leave, leave.revision())); leave.rounds(3);
    expect(leave.host().snapshot().seats.size() == 1 && leave.client().notice()->reason == net::LobbyReason::left, "voluntary leave frees seat");
    Room lost; lost.network.open[0] = false; lost.rounds(2);
    expect(lost.client().snapshot().phase == net::LobbyPhase::closed && lost.client().notice()->reason == net::LobbyReason::host_closed, "host loss closes staging without election");
    Room lost_seat; lost_seat.network.open[1] = false; lost_seat.rounds(2);
    expect(lost_seat.host().snapshot().seats.size() == 1, "closed joiner stream frees its stable seat");
}
void failed_malformed_frame_refusal() {
    for (const bool disconnect : {true, false}) {
        Room room(3);
        const std::uint8_t damaged[]{0};
        room.network.deliver(2, 0, damaged);
        if (disconnect) {
            // The close becomes visible with the frame, after the host's loss scan.
            room.network.before_poll = [&](auto peer) { if (peer == 0) room.network.open[2] = false; };
        } else {
            room.network.fail_send = [](auto from, auto to, std::span<const std::uint8_t> bytes) {
                return from == 0 && to == 2 && bytes.front() == net::lobby_rejected_kind;
            };
        }
        const auto pumped = room.host().pump(++room.network.round);
        expect(room.removed.size() == 1 && room.removed.front().first == 2 && room.host().snapshot().seats.size() == 2,
            "a failed refusal frees only the sender's seat");
        expect(pumped && room.host().snapshot().phase == net::LobbyPhase::staging, "a failed refusal keeps the host room open");
        require(room.client().pump(++room.network.round));
        expect(room.client().snapshot() == room.host().snapshot(), "the remaining guest receives the updated roster");
    }
}
void damaged_frames_during_departures() {
    const std::uint8_t damaged[]{0};
    for (const unsigned gone : {1U, 2U}) {
        Room room(4);
        room.all_ready();
        require(room.host().start(room.revision()));
        expect(room.host().snapshot().phase == net::LobbyPhase::starting, "Start is announced");
        for (unsigned i = 0; i < gone; ++i) room.network.deliver(2 + i, 0, damaged);
        room.network.before_poll = [&](auto peer) {
            if (peer == 0) for (unsigned i = 0; i < gone; ++i) room.network.open[2 + i] = false;
        };
        const auto pumped = room.host().pump(++room.network.round);
        room.network.before_poll = {};
        expect(static_cast<bool>(pumped), "a damaged message during Start does not end the room");
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.host().snapshot().seats.size() == 4 - gone,
            "Start is cancelled for everybody");
        for (unsigned i = 0; i < 3; ++i) {
            require(room.host().pump(++room.network.round));
            require(room.client().pump(room.network.round));
        }
        expect(room.client().snapshot() == room.host().snapshot() && room.client().notice().has_value(),
            "the remaining guest returns to staging with a cancellation notice");
    }

    // The other guest's queue fills while the host removes the sender.
    Room other(4);
    other.network.deliver(2, 0, damaged);
    other.network.before_poll = [&](auto peer) { if (peer == 0) other.network.open[2] = false; };
    other.network.fail_send = [](auto from, auto to, auto) { return from == 0 && to == 3; };
    const auto second = other.host().pump(++other.network.round);
    expect(second && other.host().snapshot().phase == net::LobbyPhase::staging && other.host().snapshot().seats.size() == 2,
        "a second loss while publishing the roster keeps the room open");
    other.network.before_poll = {};
    other.network.fail_send = {};
    for (unsigned i = 0; i < 2; ++i) {
        require(other.host().pump(++other.network.round));
        require(other.client().pump(other.network.round));
    }
    expect(other.client().snapshot() == other.host().snapshot(), "the remaining guest has the final roster");
}
void second_departure_during_loss_scan() {
    enum class Scenario { staging, starting, unread_leave };
    std::string failures;
    for (const auto scenario : {Scenario::staging, Scenario::starting, Scenario::unread_leave}) {
        Room room(4);
        if (scenario == Scenario::starting) {
            room.all_ready();
            require(room.host().start(room.revision()));
        }
        if (scenario == Scenario::unread_leave) {
            // Guest 3 left first. Its stream still looks open until the host polls the queued Leave.
            require(room.sessions[3].request(net::LobbyAction::leave, room.revision()));
            room.network.before_poll = [&](auto peer) { if (peer == 0) room.network.open[3] = false; };
        }
        room.network.open[2] = false;
        room.network.fail_send = [](auto from, auto to, auto) { return from == 0 && to == 3; };
        const auto pumped = room.host().pump(++room.network.round);
        if (!pumped) {
            failures += scenario == Scenario::starting ? " Start" : scenario == Scenario::unread_leave ? " unread Leave" : " staging";
            continue;
        }
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.host().snapshot().seats.size() == 2,
            "the loss scan frees both seats and keeps the room open");
        if (scenario == Scenario::unread_leave)
            expect(!room.network.open[3] && room.network.inbox[0].empty(), "the host drains the departed guest's Leave");
        require(room.client().pump(++room.network.round));
        expect(room.client().snapshot() == room.host().snapshot(), "the remaining guest sees both departures");
    }
    expect(failures.empty(), "a second departure failed the host pump during" + failures);
}
void concurrent_staging_departures() {
    for (const auto count : {3U, 9U}) {
        Room room(count);
        const auto before = room.revision();
        for (unsigned peer = 1; peer < count; ++peer) room.network.open[peer] = false;
        require(room.host().pump(++room.network.round));
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.host().snapshot().seats.size() == 1
            && room.revision() == before + 1 && room.removed.size() == count - 1,
            "concurrent closed guest links become one vacancy revision without a host failure");
        for (unsigned peer = 1; peer < count; ++peer) {
            room.network.open[peer] = true;
            room.sessions[peer] = require(net::LobbySession::join(*room.transports[peer], "test-room", 0, room.hooks(peer)));
            require(room.host().admit(peer, "refill-" + std::to_string(peer), selection(peer), peer + 1, room.revision()));
        }
        room.rounds(3);
        room.commit();
    }
    // #8944: a second guest's stream closes after the loss scan, while the first one is being removed. The host keeps its room.
    Room between(4);
    const auto scanned = between.revision();
    between.on_remove = [&](net::PeerIndex peer) { if (peer == 1) between.network.open[2] = false; };
    between.network.open[1] = false;
    require(between.host().pump(++between.network.round));
    between.on_remove = {};
    expect(between.host().snapshot().phase == net::LobbyPhase::staging && between.host().snapshot().seats.size() == 2
        && between.removed.size() == 2 && between.revision() > scanned && !between.host().notice(),
        "a departure found while the roster is published is one more vacancy, not a host failure");
    between.rounds(3);
    expect(between.sessions[3].snapshot() == between.host().snapshot(), "the remaining guest has the roster without both");
    // A newcomer is admitted (and a host choice applied) although another player's stream closed a moment before.
    Room refill(4);
    refill.network.open[1] = false; require(refill.host().pump(++refill.network.round));
    refill.network.open[1] = true;
    refill.sessions[1] = require(net::LobbySession::join(*refill.transports[1], "test-room", 0, refill.hooks(1)));
    refill.network.open[2] = false;
    require(refill.host().admit(1, "refill-1", selection(1), 2, refill.revision()));
    expect(refill.host().snapshot().seats.size() == 3 && std::none_of(refill.host().snapshot().seats.begin(), refill.host().snapshot().seats.end(),
        [](const auto& seat) { return seat.peer == 2; }), "the newcomer sits, the departed player's seat is free");
    refill.network.open[3] = false;
    auto renamed = refill.host().snapshot().seats.front().selection; renamed.name = "Renamed host";
    require(refill.host().assign(0, renamed, 1, refill.revision()));
    refill.rounds(3);
    expect(refill.host().snapshot().seats.size() == 2 && refill.sessions[1].snapshot() == refill.host().snapshot(),
        "the host's choice reaches the remaining guest");
    Room starting(3);
    starting.propose();
    starting.network.open[1] = starting.network.open[2] = false;
    require(starting.host().pump(++starting.network.round));
    expect(starting.host().snapshot().phase == net::LobbyPhase::staging && !starting.host().setup_phase()
        && starting.host().snapshot().seats.size() == 1, "concurrent losses during Start still abort the frozen attempt");
}
std::string close_inside_start_drain(unsigned count, std::size_t workers) {
    Room room(count, workers);
    room.propose();
    const auto frozen = room.revision();
    bool closed{};
    room.network.before_poll = [&](auto peer) {
        if (peer == 0 && !closed) { room.network.open[count - 1] = false; closed = true; }
    };
    require(room.host().pump(++room.network.round));
    room.network.before_poll = {};
    const auto& staging = room.host().snapshot();
    expect(closed && staging.phase == net::LobbyPhase::staging && staging.revision == frozen + 1
        && staging.frozen_revision == 0 && staging.seats.size() == count - 1 && !room.host().setup_phase(),
        "a close observed inside the Start drain cancels to one fresh vacancy revision");
    expect(room.removed.size() == 1 && room.removed.front() == std::pair{net::PeerIndex{count - 1}, net::LobbyReason::link_closed},
        "the closed guest's credentials and stream are removed once");
    ++room.network.round;
    for (unsigned peer = 0; peer < count - 1; ++peer) {
        expect(!staging.seats[peer].ready, "Start cancellation clears every survivor's readiness");
        if (peer) require(room.sessions[peer].pump(room.network.round));
        expect(room.sessions[peer].snapshot() == staging && !room.sessions[peer].setup_phase(),
            "survivors receive the cancellation and authoritative vacancy snapshot");
    }
    room.network.inbox[count - 1].clear();
    room.network.open[count - 1] = true;
    room.sessions[count - 1] = require(net::LobbySession::join(*room.transports[count - 1], "test-room", 0, room.hooks(count - 1)));
    require(room.host().admit(count - 1, "replacement", selection(count - 1), count, room.revision()));
    room.rounds(3);
    room.commit();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) results.push_back(require(session.take_result()));
    for (unsigned round = 0; round < 200; ++round) {
        ++room.network.round;
        for (auto& result : results) if (result.setup().adapter().completed_tick() < 10)
            require(result.setup().session().pump(room.network.round));
    }
    const auto hash = results.front().setup().adapter().state_hash();
    for (auto& result : results) expect(result.setup().adapter().completed_tick() == 10
        && result.setup().adapter().state_hash() == hash, "refilled Start reaches equal tick-10 hashes");
    return hash;
}
void cancel_send_failure() {
    Room room(3); room.propose();
    room.network.before_poll = [&](auto peer) { if (peer == 0) room.network.open[2] = false; };
    room.network.fail_send = [](auto from, auto to, std::span<const std::uint8_t> bytes) {
        return from == 0 && to == 1 && bytes.front() == net::lobby_cancel_kind;
    };
    const auto pumped = room.host().pump(++room.network.round);
    expect(!pumped && pumped.error().code == "EAWR-TEST-FAKE-SEND",
        "an open survivor's cancellation send failure still propagates");
}
void mesh_refusal_and_start_gate() {
    // Owner decision 1 (#3669): a newcomer that cannot reach one player is refused, not the room.
    Room room(3);
    const auto before = room.revision();
    expect(!room.client().refuse_unreachable(2, 1, true), "only the host refuses a newcomer");
    require(room.host().refuse_unreachable(2, 1, true));
    room.rounds(3);
    expect(room.host().snapshot().seats.size() == 2 && room.host().snapshot().revision > before
        && room.client().snapshot() == room.host().snapshot(), "everyone else sees a roster revision without the newcomer");
    expect(room.removed.back() == std::pair{net::PeerIndex{2}, net::LobbyReason::pair_unreachable}, "the slot and stream are released with the typed reason");
    const std::string line = "guest-2 (Seat 3) could not connect to guest-1 (Seat 2) and was not admitted.";
    expect(!room.host().chat_history().empty() && room.host().chat_history().back().text == line
        && room.host().chat_history().back().seat == sim::SeatId{1}, "the host posts one room line naming both players");
    expect(!room.client().chat_history().empty() && room.client().chat_history().back().text == line, "the player it could not reach hears who and why");
    expect(room.host().notice() && room.host().notice()->reason == net::LobbyReason::pair_unreachable
        && room.host().notice()->message == line + " EAWR-NET-1762", "the host's notice carries the diagnostic ID");
    expect(room.sessions[2].snapshot().phase == net::LobbyPhase::closed && room.sessions[2].notice()
        && room.sessions[2].notice()->reason == net::LobbyReason::pair_unreachable
        && room.sessions[2].notice()->message == net::mesh_newcomer_refusal_text("guest-1", true), "the newcomer gets the curated refusal text");
    expect(net::lobby_diagnostic(net::LobbyReason::pair_unreachable, "").code == "EAWR-NET-1762"
        && net::lobby_diagnostic(net::LobbyReason::mesh_incomplete, "").code == "EAWR-NET-1764"
        && net::lobby_diagnostic(net::LobbyReason::recovery_unavailable, "").code == "EAWR-NET-1615", "new reasons take the 1760..1779 diagnostics");
    require(room.host().refuse_unreachable(2, 1, true)); // already gone: only the room line is posted
    expect(room.host().chat_history().back().text == "A player (Seat 3) could not connect to guest-1 (Seat 2) and was not admitted.", "a newcomer that never took a seat is still reported");
    require(room.host().admit(2, "identity-2", selection(2), 3, room.revision()));
    expect(room.host().snapshot().seats.size() == 3, "no ban: the freed slot takes the same identity again");
    expect(!room.host().refuse_unreachable(0, 1, true) && !room.host().refuse_unreachable(1, 1, true), "the host and the unreachable seat itself cannot be refused");
    Room no_relay(3);
    require(no_relay.host().refuse_unreachable(2, 1, false)); no_relay.rounds(3);
    expect(no_relay.sessions[2].notice() && no_relay.sessions[2].notice()->message.find("no relay is configured on this server") != std::string::npos,
        "the text says when the server has no relay");
    Room starting(2); starting.propose();
    require(starting.host().refuse_unreachable(1, 0, true)); starting.rounds(3);
    expect(starting.host().snapshot().phase == net::LobbyPhase::staging && starting.host().snapshot().seats.size() == 1,
        "a refusal during Start cancels Start and leaves staging");

    // Start is gated on completeness; the Lock comes with the commitment, so a cancelled Start leaves the room open.
    Room gated(2); gated.gate = true; gated.mesh_ok = false; gated.all_ready();
    const auto incomplete = gated.host().start(gated.revision());
    expect(!incomplete && incomplete.error().code == "EAWR-NET-1764" && gated.host().snapshot().phase == net::LobbyPhase::staging && gated.locks == 0,
        "Start is refused while the mesh is incomplete");
    gated.mesh_ok = true; gated.commit();
    expect(gated.locks == 1, "the room is locked exactly once, as Start commits");
    Room unlockable(2); unlockable.gate = true; unlockable.lock_ok = false; unlockable.propose();
    require(unlockable.client().accept_setup());
    for (unsigned i = 0; i < 50 && unlockable.host().snapshot().phase == net::LobbyPhase::starting; ++i) unlockable.round();
    expect(unlockable.host().snapshot().phase == net::LobbyPhase::staging && unlockable.locks == 1 && unlockable.host().notice()
        && unlockable.host().notice()->reason == net::LobbyReason::mesh_incomplete, "a refused Lock returns the room to staging");
}
std::string nine_seats_three_sides(std::size_t workers) {
    Room room(9, workers);
    expect(room.host().snapshot().capacity == 9 && room.host().snapshot().seats.size() == 9, "staging supports nine seats");
    std::set<sim::tactical::PlayerId> owners;
    for (const auto& seat : room.host().snapshot().seats) owners.insert(seat.player);
    expect(owners.size() == 9, "nine independently controlled human owners in 3v3v3 roster");
    room.commit();
    std::vector<net::LobbyResult> results;
    for (auto& session : room.sessions) {
        expect(session.snapshot().phase == net::LobbyPhase::committed, "nine-seat Start commits only after setup and tick-zero agreement");
        auto result = require(session.take_result());
        expect(result.setup().offer().seats.size() == 9, "each transferred setup retains all nine command seats");
        results.push_back(std::move(result));
    }
    for (std::size_t peer = 0; peer < results.size(); ++peer) {
        auto& result = results[peer];
        const auto& seat = result.setup().offer().seats[peer];
        const auto binding = tactical::SeatBinding{seat.seat, seat.player, true, false};
        require(result.setup().session().submit([binding](sim::SeatCommandKey key) {
            return net::encode_tactical_input(key, binding, {{binding.player}, tactical::AttackPayload{binding.player % 3 + 1}});
        }));
    }
    for (unsigned round = 0; round < 200; ++round) {
        ++room.network.round;
        for (auto& result : results) if (result.setup().adapter().completed_tick() < 12)
            require(result.setup().session().pump(room.network.round));
    }
    const auto hash = results.front().setup().adapter().state_hash();
    for (auto& result : results) expect(result.setup().adapter().completed_tick() == 12
        && result.setup().adapter().state_hash() == hash, "nine committed command seats advance identical battles");
    Room full(10);
    expect(!full.host().admit(9, "identity-9", selection(9), 1, full.revision()), "fixed connected room capacity bounds admission");
    require(full.host().kick(1, full.revision())); full.rounds(3);
    expect(!full.host().admit(9, "identity-1", selection(9), 1, full.revision()), "kick denial survives replacement transport identity");
    Room vacant(9, workers); vacant.all_ready();
    require(vacant.sessions[8].request(net::LobbyAction::leave, vacant.revision())); vacant.rounds(3);
    expect(vacant.host().snapshot().seats.size() == 8 && vacant.host().snapshot().seats.back().ready, "leaving ninth seat keeps the others ready");
    require(vacant.host().admit(8, "replacement", selection(8), 9, vacant.revision())); vacant.rounds(3);
    expect(vacant.host().snapshot().seats.size() == 9 && !vacant.host().snapshot().seats.back().ready, "vacant ninth seat admits a fresh unready controller");
    for (const bool kick : {false, true}) {
        Room race(9, workers); race.propose();
        if (kick) require(race.host().kick(8, race.revision()));
        else require(race.sessions[8].request(net::LobbyAction::leave, race.revision()));
        race.rounds(4);
        expect(race.host().snapshot().phase == net::LobbyPhase::staging && race.host().snapshot().seats.size() == 8,
            "ninth-seat kick or leave cancels Start before commitment");
        for (const auto& seat : race.host().snapshot().seats) expect(!seat.ready, "nine-seat Start race clears every controller's readiness");
    }
    return hash;
}
void editable_team_rules() {
    Room room; room.team_rules = true;
    const auto player = room.host().snapshot().seats[1].player;
    auto choice = room.host().snapshot().seats[1].selection;
    const auto opposing_team = choice.team;
    const auto shared_team = room.host().snapshot().seats.front().selection.team;
    expect(opposing_team != shared_team && choice.faction != room.host().snapshot().seats.front().selection.faction,
        "fixture begins with different factions on opposing teams");
    choice.team = shared_team;
    require(room.host().assign(1, choice, player, room.revision()));
    room.rounds(3);
    expect(room.host().snapshot() == room.client().snapshot() && !room.client().notice(),
        "mixed-faction staging edits are shared without an error event");
    choice.faction = "another-side";
    require(room.client().request(net::LobbyAction::select, room.revision(), choice)); room.rounds(3);
    expect(room.host().snapshot().seats[1].selection == choice && room.host().snapshot() == room.client().snapshot()
        && !room.client().notice(), "remote faction edit is applied despite invalid teams");
    const auto refused = room.host().request(net::LobbyAction::ready, room.revision());
    expect(!refused && refused.error().message == "Players sharing a team must choose the same faction."
        && !room.host().snapshot().seats.front().ready, "host Ready refuses with the team faction reason");
    require(room.client().request(net::LobbyAction::ready, room.revision())); room.rounds(3);
    expect(room.client().notice() && room.client().notice()->message == refused.error().message
        && !room.host().snapshot().seats[1].ready, "authoritative host refuses remote Ready with the same reason");
    const auto start = room.host().start(room.revision());
    expect(!start && start.error().message == refused.error().message, "Start reports setup reason before readiness");
    choice.faction = room.host().snapshot().seats.front().selection.faction;
    require(room.host().assign(1, choice, player, room.revision())); room.rounds(3);
    const auto one_team = room.host().request(net::LobbyAction::ready, room.revision());
    expect(!one_team && one_team.error().message == "Choose at least two different teams.", "same-faction one-team setup still blocks Ready");
    const auto one_team_start = room.host().start(room.revision());
    expect(!one_team_start && one_team_start.error().message == one_team.error().message, "one-team setup still blocks Start");
    choice.team = opposing_team;
    require(room.host().assign(1, choice, player, room.revision())); room.rounds(3);
    room.all_ready();
    expect(room.host().snapshot() == room.client().snapshot(), "corrected teams can Ready on the shared revision");
}
void start_races() {
    Room room;
    expect(!room.host().start(room.revision()), "host readiness required before Start");
    room.all_ready(); room.invalid_start = true;
    expect(!room.host().start(room.revision()), "loaded data/teams validated at Start"); room.invalid_start = false;
    require(room.host().start(room.revision())); room.rounds(3);
    expect(room.client().setup_phase() == net::SetupPhase::reviewing_offer && room.builds == 1 && !room.client().take_result(),
        "UI Ready does not accept/build client setup or permit stepping");
    expect(!room.host().set_game({"data/art/maps/test.ted", {1}}, room.revision()), "frozen offer is immutable");
    const auto frozen = room.revision();
    require(room.client().request(net::LobbyAction::unready, frozen)); room.rounds(3);
    expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.client().snapshot() == room.host().snapshot()
        && room.revision() > frozen && !room.client().setup_phase(), "Unready aborts Start and clears readiness at new revision");
    // Delayed old setup traffic cannot poison a second attempt.
    room.inject(1, 0, net::LobbySetupFrame{"test-room", frozen, {net::setup_accept_kind}});
    room.inject(0, 1, net::LobbySetupFrame{"test-room", frozen, {net::setup_start_kind}});
    room.rounds(3); room.commit();
    expect(!room.client().request(net::LobbyAction::unready, room.revision()) && !room.host().kick(1, room.revision()) && !room.host().close(),
        "after reliable commitment controls use session departure rather than staging mutation");
    auto host_result = require(room.host().take_result()), client_result = require(room.client().take_result());
    expect(host_result.setup().adapter().completed_tick() == 0 && client_result.setup().adapter().completed_tick() == 0
        && host_result.snapshot().frozen_revision == frozen + 1, "committed result freezes exact revision and tick-zero barrier");
    expect(!room.host().take_result() && !room.host().pump(room.network.round), "result transfer gives game exclusive transport ownership");
    Room leaving; leaving.propose(); require(leaving.client().request(net::LobbyAction::leave, leaving.revision())); leaving.rounds(3);
    expect(leaving.host().snapshot().phase == net::LobbyPhase::staging && leaving.host().snapshot().seats.size() == 1, "Leave before commitment aborts Start");
    Room kicking; kicking.propose(); require(kicking.host().kick(1, kicking.revision())); kicking.rounds(3);
    expect(kicking.host().snapshot().phase == net::LobbyPhase::staging && kicking.client().notice()->reason == net::LobbyReason::kicked, "Kick before commitment aborts Start");
    Room disconnected; disconnected.propose(); disconnected.network.open[1] = false; disconnected.rounds(3);
    expect(disconnected.host().snapshot().phase == net::LobbyPhase::staging && disconnected.host().snapshot().seats.size() == 1, "disconnect before commitment aborts Start");
    Room refusal; refusal.mismatch = true; refusal.propose(); expect(!refusal.client().accept_setup(), "content/build mismatch refuses setup acceptance"); refusal.rounds(4);
    expect(refusal.host().snapshot().phase == net::LobbyPhase::staging && !refusal.host().snapshot().seats[0].ready, "setup refusal returns everyone to staging");
    refusal.mismatch = false; refusal.commit(); expect(refusal.contexts == 4, "retry creates fresh setup providers and monitors");
    Room divergence; divergence.perturb = true; divergence.propose(); require(divergence.client().accept_setup()); divergence.rounds(10);
    expect(divergence.host().snapshot().phase == net::LobbyPhase::staging, "tick-zero mismatch never commits");
    Room provider; provider.fail_provider = true; provider.propose(); provider.rounds(6);
    expect(provider.host().snapshot().phase == net::LobbyPhase::staging, "failed joiner setup provider sends refusal and cancels attempt");
    Room barrier;
    // Delay client proof so the core Start is in flight while commitment waits.
    barrier.network.fault = [](auto from, auto to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery delay;
        auto decoded = net::decode_lobby_frame(bytes);
        if (decoded) if (const auto* frame = std::get_if<net::LobbySetupFrame>(&decoded.value()))
            if (from == 1 && to == 0 && frame->frame.front() == net::desync_combined_kind) delay.ordered_delay = 20;
        return delay;
    };
    barrier.propose(); require(barrier.client().accept_setup()); barrier.rounds(3);
    expect(barrier.host().snapshot().phase == net::LobbyPhase::starting, "tick-zero proof prevents early room commitment");
    require(barrier.client().request(net::LobbyAction::unready, barrier.revision())); barrier.rounds(25);
    expect(barrier.host().snapshot().phase == net::LobbyPhase::staging, "ordered Unready queued with final proof wins over commitment in same pump");
    net::LobbyLimits bounded; bounded.frames_per_pump = 1;
    Room batch(2, 1, bounded); batch.propose();
    require(batch.client().request(net::LobbyAction::unready, batch.revision())); batch.rounds(12);
    expect(batch.host().snapshot().phase == net::LobbyPhase::staging, "full inbound batch defers setup commitment until cancellation drains");
}
// #3929: a guest that sees the host's commitment before its own tick-zero barrier agrees must wait locally.
void guest_waits_for_own_barrier() {
    Room room(3);
    constexpr std::uint64_t delay_rounds = 40;
    room.network.fault = [](auto from, auto to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery delay;
        auto decoded = net::decode_lobby_frame(bytes);
        if (decoded) if (const auto* frame = std::get_if<net::LobbySetupFrame>(&decoded.value()))
            if (from == 1 && to == 2 && frame->frame.front() == net::desync_combined_kind) delay.ordered_delay = delay_rounds;
        return delay;
    };
    room.propose();
    for (unsigned peer = 1; peer < room.sessions.size(); ++peer) require(room.sessions[peer].accept_setup());
    auto& late = room.sessions[2];
    // The viewer's order: pump, and take the result the moment the room reads committed once the local barrier allows it.
    const auto viewer_take = [&](net::LobbySession& session) -> std::optional<net::LobbyResult> {
        if (session.snapshot().phase != net::LobbyPhase::committed || !session.result_ready()) return std::nullopt;
        return require(session.take_result());
    };
    unsigned waited = 0;
    for (unsigned i = 0; i < 30 && late.snapshot().phase != net::LobbyPhase::committed; ++i) room.round();
    expect(room.host().snapshot().phase == net::LobbyPhase::committed && late.snapshot().phase == net::LobbyPhase::committed,
        "the host commits on its own readiness while one guest's peer summary is still in flight");
    expect(late.setup_phase() != net::SetupPhase::ready && !late.result_ready() && !viewer_take(late),
        "the delayed guest's own barrier is still pending when it sees the commitment");
    // The pre-fix viewer took the result here; the setup layer's refusal is the bug's NET-0301.
    const auto premature = late.take_result();
    expect(!premature && premature.error().code == "EAWR-NET-0301" && !late.result_ready(),
        "taking the result before the local barrier is the NET-0301 race the viewer must not trigger");
    expect(late.snapshot().phase == net::LobbyPhase::committed && !late.notice(),
        "a premature transfer is refused without ending the committed room");
    std::optional<net::LobbyResult> taken;
    for (unsigned i = 0; i < 200 && !taken; ++i) { room.round(); ++waited; taken = viewer_take(late); }
    expect(taken && waited > 5, "the delayed guest transfers only after its own tick-zero barrier agrees");
    expect(taken->setup().adapter().completed_tick() == 0 && !late.notice(), "the barrier hand-off keeps tick zero and raises no notice");
}
// #3929 review F1: a committed guest whose own barrier never completes must end with the named setup code, not wait forever.
void committed_guest_barrier_failure_is_typed() {
    Room room(3);
    room.network.fault = [](auto from, auto to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery delay;
        auto decoded = net::decode_lobby_frame(bytes);
        if (decoded) if (const auto* frame = std::get_if<net::LobbySetupFrame>(&decoded.value()))
            if (from == 1 && to == 2 && frame->frame.front() == net::desync_combined_kind) delay.ordered_delay = 10'000'000;
        return delay;
    };
    room.propose();
    for (unsigned peer = 1; peer < room.sessions.size(); ++peer) require(room.sessions[peer].accept_setup());
    auto& late = room.sessions[2];
    for (unsigned i = 0; i < 30 && late.snapshot().phase != net::LobbyPhase::committed; ++i) room.round();
    expect(late.snapshot().phase == net::LobbyPhase::committed && !late.result_ready(),
        "the guest sees the commitment while the withheld peer summary keeps its barrier open");
    // Pump only the starved guest past the setup timeout, as its viewer driver does; the other seats stay out of this.
    room.network.round += 31'000;
    const auto pumped = late.pump(room.network.round);
    expect(!pumped && pumped.error().code == "EAWR-NET-0306", "a committed guest's barrier timeout returns the named setup code to the driver");
    expect(!late.result_ready() && !late.take_result(), "the failed barrier never hands over a result");
    expect(!late.pump(room.network.round + 1), "the failure repeats on every pump, so the driver cannot miss it");
}
std::string battle(std::size_t workers) {
    Room room(2, workers); room.commit();
    auto host = require(room.host().take_result()), client = require(room.client().take_result());
    // LobbyResult owns its setup stream/providers even when the lobby handles go away.
    room.sessions.clear();
    const auto binding = tactical::SeatBinding{host.setup().offer().seats[0].seat, 1, true, false};
    require(host.setup().session().submit([&](sim::SeatCommandKey key) {
        return net::encode_tactical_input(key, binding, {{1}, tactical::AttackPayload{2}});
    }));
    for (unsigned i = 0; i < 150 && (host.setup().adapter().completed_tick() < 12 || client.setup().adapter().completed_tick() < 12); ++i) {
        ++room.network.round;
        if (host.setup().adapter().completed_tick() < 12) require(host.setup().session().pump(room.network.round));
        if (client.setup().adapter().completed_tick() < 12) require(client.setup().session().pump(room.network.round));
    }
    expect(host.setup().adapter().completed_tick() == 12 && client.setup().adapter().completed_tick() == 12, "committed wrapped stream runs battle");
    expect(host.setup().adapter().state_hash() == client.setup().adapter().state_hash(), "all peers agree after battle handoff");
    return host.setup().adapter().state_hash();
}
// #9071: the host's Start reaches guest 2 late, while guest 1 is already set up and sends it inputs and hashes over their own
// connection. Those frames are never sent again, so guest 2 has to keep them until its Start is there.
std::string start_overtaken_by_another_guest(std::size_t workers, bool roster_late) {
    Room room(3, workers); room.all_ready();
    bool late_start = true;
    std::set<std::uint8_t> early_kinds;
    room.network.fault = [&](auto from, auto to, std::span<const std::uint8_t> bytes) {
        eawr::testing::FakeDelivery delay;
        if (from == 0 && to == 2 && late_start) { delay.ordered_delay = 30; late_start = false; } // the stream's order holds the rest back too
        auto decoded = net::decode_lobby_frame(bytes);
        if (decoded) if (const auto* frame = std::get_if<net::LobbySetupFrame>(&decoded.value()))
            if (from == 1 && to == 2 && room.sessions[2].snapshot().phase == net::LobbyPhase::staging) early_kinds.insert(frame->frame.front());
        return delay;
    };
    if (roster_late) {
        // A newer room revision is on its way to guest 2 as well: the early frames are then ahead of the revision it knows.
        auto renamed = room.host().snapshot().seats.front().selection; renamed.name = "Renamed host";
        const auto known = room.sessions[2].snapshot().revision;
        require(room.host().assign(0, renamed, 1, room.revision())); room.rounds(3);
        if (!room.host().snapshot().seats.front().ready) require(room.host().request(net::LobbyAction::ready, room.revision()));
        room.rounds(3);
        expect(room.revision() > known && room.sessions[2].snapshot().revision == known, "guest 2 still knows the older room revision");
    }
    require(room.host().start(room.revision())); room.rounds(3);
    require(room.client().accept_setup()); room.rounds(10);
    expect(room.sessions[2].snapshot().phase == net::LobbyPhase::staging && early_kinds.contains(net::sealed_batch_kind)
        && early_kinds.contains(net::desync_combined_kind), "guest 1 sent inputs and hashes before guest 2 knew of the Start");
    std::vector<std::optional<net::LobbyResult>> results(3);
    bool accepted{};
    const auto done = [&] { return std::all_of(results.begin(), results.end(), [](auto& result) {
        return result && result->setup().adapter().completed_tick() == 12; }); };
    for (unsigned i = 0; i < 400 && !done(); ++i) {
        ++room.network.round;
        for (unsigned peer = 0; peer < 3; ++peer) {
            auto& result = results[peer];
            if (result) {
                if (result->setup().adapter().completed_tick() < 12) require(result->setup().session().pump(room.network.round));
                continue;
            }
            auto& session = room.sessions[peer];
            require(session.pump(room.network.round));
            if (peer == 2 && !accepted && session.setup_phase() == net::SetupPhase::reviewing_offer) { require(session.accept_setup()); accepted = true; }
            if (peer == 2 && session.notice()) throw std::runtime_error("late guest refused: " + session.notice()->message);
            if (session.result_ready()) result.emplace(require(session.take_result()));
        }
    }
    expect(accepted && done(), "the late guest joins the battle of the other two");
    const auto hash = results[0]->setup().adapter().state_hash();
    for (auto& result : results) expect(result->setup().adapter().state_hash() == hash, "all three agree after a late Start");
    return hash;
}
// #9071: what a cancelled Start left behind never reaches the next one.
void early_setup_of_a_cancelled_start_is_dropped() {
    Room room(3); room.all_ready();
    const auto cancelled = room.revision();
    bool late_start = true;
    room.network.fault = [&](auto from, auto to, std::span<const std::uint8_t>) {
        eawr::testing::FakeDelivery delay;
        if (from == 0 && to == 2 && late_start) { delay.ordered_delay = 30; late_start = false; }
        return delay;
    };
    require(room.host().start(room.revision())); room.rounds(3);
    require(room.client().accept_setup()); room.rounds(5);
    require(room.client().request(net::LobbyAction::unready, cancelled)); room.rounds(40);
    expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.revision() > cancelled
        && room.sessions[2].snapshot() == room.host().snapshot(), "the Start is cancelled for everyone");
    room.commit();
    for (unsigned i = 0; i < 50 && !room.sessions[2].result_ready(); ++i) room.round();
    expect(room.sessions[2].result_ready(), "the next Start is not disturbed by the cancelled one");
}
void retained_transport_maps_room_peers() {
    Room room(3);
    require(room.host().kick(1, room.revision()));
    room.rounds(3);
    room.sessions.erase(room.sessions.begin() + 1);
    room.commit();
    auto host = require(room.host().take_result());
    auto guest = require(room.client().take_result());
    expect(&host.transport() == room.streams[0] && &guest.transport() == room.streams[2],
        "transferred result exposes the same stream used by its setup core");
    room.sessions.clear();
    expect(host.transport().self() == 0 && guest.transport().self() == 1
        && host.transport().peer_count() == 2, "retained stream maps sparse room peers to roster indices");
    room.network.open[2] = false;
    expect(host.transport().link(1) == net::LinkState::closed, "link state maps the roster index to the room peer");
    room.network.open[2] = true;
    // #11178: the mid-match recovery transfer paces its link through this stream.
    room.network.rate_control = true;
    const auto stats = host.transport().link_stats(1);
    expect(stats && stats->sample_count == 3 && !host.transport().link_stats(2), "link statistics map the roster index to the room peer");
    expect(host.transport().set_send_rate_limits(1, 100, 200).controlled
        && !host.transport().set_send_rate_limits(2, 100, 200).controlled
        && room.network.rate_calls == std::vector<std::array<std::uint32_t, 4>>{{0, 2, 100, 200}},
        "send-rate limits reach the room peer's stream and no other");
    room.network.rate_control = false;
    const Bytes payload{0x42, 0x2a};
    require(host.transport().send(1, payload));
    ++room.network.round;
    std::optional<net::Received> received;
    for (unsigned attempt = 0; attempt < 256; ++attempt) {
        auto frame = guest.transport().poll();
        if (!frame) break;
        if (frame->frame == payload) { received = std::move(frame); break; }
    }
    expect(received && received->from == 0 && received->frame == payload,
        "the retained stream envelopes game frames and maps the receiving peer");
    require(guest.transport().send(0, payload));
    ++room.network.round;
    received.reset();
    for (unsigned attempt = 0; attempt < 256; ++attempt) {
        auto frame = host.transport().poll();
        if (!frame) break;
        if (frame->frame == payload) { received = std::move(frame); break; }
    }
    expect(received && received->from == 1 && received->frame == payload,
        "the retained stream maps the returning sender back to its roster index");
    // Hot join (#11147): the running match takes a room peer that had no seat at Start.
    expect(!host.add_peer(0) && !host.add_peer(2) && !host.add_peer(3) && host.transport().peer_count() == 2,
        "a room peer of the match, or one the room does not have, adds nothing");
    expect(host.transport().link(2) == net::LinkState::closed && !host.transport().send(2, payload), "no stream before the peer is added");
    expect(require(host.add_peer(1)) == 2U && require(guest.add_peer(1)) == 2U && host.transport().peer_count() == 3
        && host.transport().self() == 0 && guest.transport().self() == 1, "the new peer comes last and the others keep their index");
    expect(host.transport().link(2) == net::LinkState::open, "the new row reads the link of its room peer");
    room.network.inbox[1].clear();
    require(host.transport().send(2, payload));
    expect(room.network.inbox[1].size() == 1, "the new row's frames go to its room peer");
    require(host.transport().send(1, payload));
    ++room.network.round;
    received.reset();
    for (unsigned attempt = 0; attempt < 256; ++attempt) {
        auto frame = guest.transport().poll();
        if (!frame) break;
        if (frame->frame == payload) { received = std::move(frame); break; }
    }
    expect(received && received->from == 0, "the older rows go on as before");
}
}
// #7854: ready is cleared only for seats whose own match-affecting choice changed, or for everyone when the host
// changes the game. Three peers: A (host), B, C.
void ready_rules_per_change_type() {
    const auto ready = [](Room& room) { std::vector<bool> out; for (const auto& seat : room.host().snapshot().seats) out.push_back(seat.ready); return out; };
    const std::vector<bool> all{true, true, true};
    { // guest name edit and chat: nobody unreadied
        Room room(3); room.all_ready(); auto name = selection(1); name.name = "renamed";
        require(room.sessions[1].request(net::LobbyAction::select, room.revision(), name)); room.rounds(3);
        require(room.sessions[2].chat("hi")); room.rounds(3);
        expect(ready(room) == all, "name edit and chat unready nobody");
    }
    for (unsigned field = 0; field < 4; ++field) { // one guest's own slot change: only that guest
        Room room(3); room.all_ready(); auto changed = room.host().snapshot().seats[1].selection;
        if (field == 0) ++changed.colour;
        if (field == 1) ++changed.team;
        if (field == 2) changed.faction = "mod-extra-side";
        if (field == 3) ++changed.slot;
        require(room.sessions[1].request(net::LobbyAction::select, room.revision(), changed)); room.rounds(3);
        expect(ready(room) == std::vector<bool>({true, false, true}), "a guest's own slot change unreadies only that guest");
    }
    { // host reassigns one guest: only that guest
        Room room(3); room.all_ready(); auto seats = room.host().snapshot().seats; seats[2].selection.colour += 1;
        require(room.host().configure_game(room.host().snapshot().game, seats, room.revision())); room.rounds(3);
        expect(ready(room) == std::vector<bool>({true, true, false}), "host slot change unreadies only the changed seat");
    }
    { // host swaps two guests' colours in one edit: both unready, the third stays ready
        Room room(3); room.all_ready(); auto seats = room.host().snapshot().seats; std::swap(seats[1].selection.colour, seats[2].selection.colour);
        require(room.host().configure_game(room.host().snapshot().game, seats, room.revision())); room.rounds(3);
        expect(ready(room) == std::vector<bool>({true, false, false}), "a seat swap unreadies both swapped seats only");
    }
    { // host game/options change: everyone
        Room room(3); room.all_ready();
        require(room.host().set_game({"data/art/maps/test.ted", {1}}, room.revision())); room.rounds(3);
        expect(ready(room) == std::vector<bool>({false, false, false}), "host game or option change unreadies every seat");
    }
    { // ready guest leaves and a new one joins: others stay ready, the newcomer is unready
        Room room(3); room.all_ready();
        require(room.sessions[2].request(net::LobbyAction::leave, room.revision())); room.rounds(3);
        expect(ready(room) == std::vector<bool>({true, true}), "a leaving guest keeps the rest ready");
        require(room.host().admit(2, "rejoined", selection(2), 3, room.revision())); room.rounds(3);
        expect(ready(room) == std::vector<bool>({true, true, false}), "a rejoining guest arrives unready, others stay ready");
    }
}
void concurrent_guest_choices() {
    { // two guests change faction against the same revision: both land, one revision each
        Room room(3); const auto base = room.revision(); auto one = selection(1), two = selection(2);
        one.faction = "mod-extra-one"; two.faction = "mod-extra-two";
        require(room.sessions[1].request(net::LobbyAction::select, base, one));
        require(room.sessions[2].request(net::LobbyAction::select, base, two)); room.rounds(4);
        const auto seats = room.host().snapshot().seats;
        expect(seats[1].selection.faction == "mod-extra-one" && seats[2].selection.faction == "mod-extra-two", "both concurrent guest choices land");
        expect(room.revision() == base + 2, "each landed choice publishes its own revision");
        for (auto& session : room.sessions) expect(session.snapshot() == room.host().snapshot(), "every peer sees the same outcome");
    }
    { // rebased choices unready only their own seat
        Room room(3); room.all_ready(); const auto base = room.revision(); auto one = selection(1), two = selection(2);
        one.faction = "mod-extra-one"; two.faction = "mod-extra-two";
        require(room.sessions[1].request(net::LobbyAction::select, base, one));
        require(room.sessions[2].request(net::LobbyAction::select, base, two)); room.rounds(4);
        std::vector<bool> flags; for (const auto& seat : room.host().snapshot().seats) flags.push_back(seat.ready);
        expect(flags == std::vector<bool>({true, false, false}), "rebased own-seat choices unready only the changed seats, the host stays ready");
    }
    { // a choice whose follow-up moves another seat is not rebased over by a later stale request
        Room room(3); room.follow_other = true; const auto base = room.revision(); auto one = selection(1), two = selection(2);
        one.faction = "mod-extra-one"; two.faction = "mod-extra-two";
        require(room.sessions[1].request(net::LobbyAction::select, base, one));
        require(room.sessions[2].request(net::LobbyAction::select, base, two)); room.rounds(4);
        const auto notice = room.sessions[2].notice();
        expect(room.host().snapshot().seats[1].selection.faction == "mod-extra-one" && room.host().snapshot().seats[2].selection.faction != "mod-extra-two"
            && notice && notice->reason == net::LobbyReason::stale_revision, "a follow-up that moved another seat makes the older request stale");
    }
    { // a real conflict still refuses with its own reason, not a stale-revision notice
        Room room(3); const auto base = room.revision(); auto one = selection(1), bad = selection(2);
        one.faction = "mod-extra-one"; bad.faction = "unavailable";
        require(room.sessions[1].request(net::LobbyAction::select, base, one));
        require(room.sessions[2].request(net::LobbyAction::select, base, bad)); room.rounds(4);
        expect(room.host().snapshot().seats[2].selection.faction != "unavailable" && room.host().snapshot().seats[1].selection.faction == "mod-extra-one",
            "the invalid concurrent choice is refused, the valid one lands");
        const auto notice = room.sessions[2].notice();
        expect(notice && notice->reason == net::LobbyReason::invalid_choice, "the refusal names the choice, not the revision");
    }
    { // a stale choice that arrives after a leave and a join still lands on its own seat and leaves the newcomer's seat alone
        Room room(3); room.all_ready(); const auto base = room.revision(); auto one = selection(1); one.faction = "mod-extra-one";
        // The leave is sent first, so the host processes it before the older select; a leave sent after a landed choice would be stale and stays strict.
        require(room.sessions[2].request(net::LobbyAction::leave, base));
        require(room.sessions[1].request(net::LobbyAction::select, base, one)); room.rounds(1);
        require(room.host().admit(2, "rejoined", selection(2), 3, room.revision())); room.rounds(4);
        const auto seats = room.host().snapshot().seats;
        expect(seats.size() == 3 && seats[1].selection.faction == "mod-extra-one", "the stale choice lands on its own seat after a leave and a join");
        expect(seats[2].selection == selection(2) && !seats[2].ready,
            "the seat the join filled keeps its own choice and stays unready");
    }
    { // a host game change in between makes the older choice stale
        Room room(3); const auto base = room.revision(); auto one = selection(1); one.faction = "mod-extra-one";
        require(room.sessions[1].request(net::LobbyAction::select, base, one));
        require(room.host().set_game({"data/art/maps/test.ted", {1}}, base)); room.rounds(4);
        const auto notice = room.sessions[1].notice();
        expect(room.host().snapshot().seats[1].selection.faction != "mod-extra-one" && notice && notice->reason == net::LobbyReason::stale_revision,
            "a choice made before a host game change is refused as stale");
    }
    { // a host reassignment of that seat in between also makes it stale
        Room room(3); const auto base = room.revision(); auto one = selection(1); one.faction = "mod-extra-one";
        auto seats = room.host().snapshot().seats; seats[1].selection.colour += 1;
        require(room.host().configure_game(room.host().snapshot().game, seats, base));
        require(room.sessions[1].request(net::LobbyAction::select, base, one)); room.rounds(4);
        expect(room.host().snapshot().seats[1].selection.faction != "mod-extra-one", "a choice older than a host reassignment is refused");
    }
}
void atomic_game_configuration() {
    Room room(3); room.all_ready();
    const auto before = room.host().snapshot(); auto changed = before.seats;
    changed[1].selection.team = 2; changed[1].player = 2;
    require(room.host().configure_game({before.game.map, {1}}, changed, before.revision));
    expect(room.revision() == before.revision + 1, "map and repaired choices publish one revision");
    for (const auto& seat : room.host().snapshot().seats) expect(!seat.ready, "atomic game edit clears every ready");
    room.rounds(3);
    expect(room.client().snapshot() == room.host().snapshot(), "clients see only the validated whole candidate");
    const auto committed = room.host().snapshot();
    auto spoofed = committed.seats; ++spoofed[1].seat.value;
    expect(!room.host().configure_game(committed.game, spoofed, room.revision()), "atomic edit cannot replace stable seat identity");
    auto invalid = committed.seats; invalid[1].selection.faction = "unavailable";
    expect(!room.host().configure_game({committed.game.map, {2}}, invalid, room.revision()), "invalid candidate refuses before game mutation");
    expect(room.host().snapshot() == committed, "invalid edit has no partial game or roster commit");
    expect(!room.host().configure_game(committed.game, committed.seats, before.revision), "stale atomic edit is refused");
}
void credential_delivery_retry() {
    Room room(3); room.all_ready();
    const auto before = room.host().snapshot();
    room.fail_credential_offer = true;
    const auto started = room.host().start(before.revision);
    expect(!started && started.error().code == "EAWR-NET-1022", "partial credential delivery remains recoverable Start feedback");
    expect(started.error().message == "Connections are not ready. Everyone must accept the setup again before Start.",
        "the host is told that every player must accept again");
    expect(room.host().notice() && room.host().notice()->message == started.error().message,
        "the new feedback is retained as the host room notice");
    auto reset = before; ++reset.revision;
    for (auto& seat : reset.seats) seat.ready = false;
    expect(room.host().snapshot() == reset && room.removed.empty() && room.contexts == 0,
        "a failed key offer advances only revision/readiness, keeping the room and choices intact");
    room.rounds(3);
    for (const auto& session : room.sessions) expect(session.snapshot() == reset,
        "every guest receives the new staging revision that invalidates its partial key attempt");
    expect(!room.host().start(before.revision), "the failed credential revision cannot be reused");
    room.fail_credential_offer = false;
    room.commit();
    for (const auto& session : room.sessions) expect(session.snapshot().phase == net::LobbyPhase::committed,
        "the same room starts after every player accepts the fresh attempt");
}
void asynchronous_roster_lock() {
    for (const bool refuse : {false, true}) {
        Room room; room.async_lock = true; room.propose();
        require(room.client().accept_setup());
        for (unsigned i = 0; i < 50 && room.lock_polls == 0; ++i) room.round();
        expect(room.lock_polls != 0 && room.host().snapshot().phase == net::LobbyPhase::starting,
            "setup readiness alone does not commit an unconfirmed roster lock");
        room.rounds(5);
        expect(!room.host().result_ready() && !room.client().result_ready(), "pending service confirmation keeps every peer frozen");
        room.async_confirm = !refuse; room.async_refuse = refuse;
        room.rounds(30);
        if (refuse) {
            expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.client().snapshot().phase == net::LobbyPhase::staging,
                "a refused lock returns every peer to staging");
            expect(room.host().notice() && room.host().notice()->message == "Start raced a player joining.", "the refusal keeps its named race reason");
        } else expect(room.host().result_ready() && room.client().result_ready(), "only confirmed roster lock commits on all peers");
    }
}
void cancellation_during_roster_confirmation() {
    for (const bool kick : {false, true}) {
        Room room; room.async_lock = true; room.propose(); require(room.client().accept_setup());
        for (unsigned i = 0; i < 50 && room.lock_polls == 0; ++i) room.round();
        expect(room.lock_polls != 0, "the service Lock is pending before cancellation");
        if (kick) require(room.host().kick(1, room.revision()));
        else require(room.client().request(net::LobbyAction::unready, room.revision()));
        room.rounds(3);
        expect(room.host().snapshot().phase == net::LobbyPhase::closed && room.client().snapshot().phase == net::LobbyPhase::closed,
            "cancelling an uncertain remote Lock never reopens a potentially service-locked room");
        expect(room.host().notice() && room.host().notice()->message.find("create a new room") != std::string::npos,
            "late cancellation explains how to continue");
    }
}
void early_freeze_cancellation() {
    Room room(2, 1, {}, true); room.async_lock = true; room.all_ready();
    require(room.host().start(room.revision()));
    expect(room.lock_polls == 1 && room.host().snapshot().phase == net::LobbyPhase::starting,
        "Opt-in native roster freezes before publishing the Start snapshot");
    room.network.open[1] = false;
    static_cast<void>(room.host().pump(++room.network.round));
    expect(room.host().snapshot().phase == net::LobbyPhase::closed && !room.host().result_ready(),
        "A guest lost between early freeze and native mesh-open closes without half commitment");
    Room refused(2, 1, {}, true); refused.async_lock = refused.async_refuse = true; refused.all_ready();
    const auto before = refused.host().snapshot();
    const auto start = refused.host().start(refused.revision());
    expect(!start && start.error().code == "EAWR-NET-1774" && refused.host().snapshot() == before,
        "Proved admission race leaves the exact staging revision editable");
}
// #6045: the host's Start waits on an asynchronous offer hook with the room locked, and publishes when it answers.
void asynchronous_host_start() {
    {
        Room room; room.all_ready();
        room.held_offers = {0};
        const auto before = room.host().snapshot();
        require(room.host().start(room.revision()));
        expect(room.host().start_pending() && room.host().snapshot().phase == net::LobbyPhase::staging,
            "#6045 a pending Start stays in staging on the wire");
        room.rounds(30);
        expect(room.host().start_pending() && room.client().snapshot().phase == net::LobbyPhase::staging && room.client().snapshot() == room.host().snapshot(),
            "#6045 every pump keeps the room serviced and the guest is not told Start before the offer exists");
        expect(room.offer_calls > 1, "#6045 each pump asks the offer hook again");
        // Locked: the host's own edits and a guest's edit are refused with the reason.
        const auto locked = room.host().set_game({"data/art/maps/test.ted", {1}}, room.revision());
        expect(!locked && locked.error().message.find("preparing") != std::string::npos, "#6045 host edits are refused while the Start is pending");
        expect(!locked && locked.error().message.find("campaign") == std::string::npos, "#7511 a skirmish room's refusal does not speak of a campaign");
        expect(!room.host().start(room.revision()), "#6045 a second Start is refused while one is pending");
        require(room.client().request(net::LobbyAction::select, room.revision(), selection(5)));
        room.rounds(3);
        expect(room.client().notice() && room.client().notice()->message.find("preparing") != std::string::npos,
            "#6045 a guest's edit is refused and says why the room is locked");
        expect(room.client().notice()->message.find("campaign") == std::string::npos, "#7511 a guest of a skirmish room reads no campaign text");
        bool told = false;
        // This fixture room is not a campaign room, so the room is told the offer hook's own pending reason.
        for (const auto& line : room.client().chat_history()) told = told || line.text.find("derivation running") != std::string::npos;
        expect(told, "#6045 the room is told once why the host's Start is pending");
        expect(room.host().snapshot().revision == before.revision && room.host().snapshot().game == before.game, "#6045 the locked room did not change");
        // The derivation finishes: Start publishes on the next pump and the match proceeds as usual.
        room.held_offers.clear();
        room.rounds(3);
        expect(!room.host().start_pending() && room.host().snapshot().phase == net::LobbyPhase::starting
            && room.client().snapshot().phase == net::LobbyPhase::starting, "#6045 the answered offer publishes Start on both peers");
        for (unsigned peer = 1; peer < room.sessions.size(); ++peer) require(room.sessions[peer].accept_setup());
        for (unsigned i = 0; i < 50 && room.client().snapshot().phase != net::LobbyPhase::committed; ++i) room.round();
        expect(room.host().snapshot().phase == net::LobbyPhase::committed && room.client().snapshot().phase == net::LobbyPhase::committed,
            "#6045 a Start that waited commits like any other");
    }
    {
        // #7511: a campaign room keeps the campaign wording. Only the options' mode tag matters to this fixture.
        Room room; room.any_options = true;
        const std::string_view tag = "gc1 ";
        const net::LobbyGame campaign{"data/art/maps/test.ted", {tag.begin(), tag.end()}};
        require(room.host().set_game(campaign, room.revision())); room.rounds(3);
        expect(net::lobby_game_mode(room.host().snapshot().game) == net::LobbyGameMode::galactic, "#7511 the fixture is a campaign room");
        room.all_ready(); room.held_offers = {0};
        require(room.host().start(room.revision()));
        const auto locked = room.host().set_game(campaign, room.revision());
        expect(!locked && locked.error().message.find("campaign") != std::string::npos, "#7511 a campaign room's refusal names the campaign");
    }
    {
        // Cancel: the room is editable again and everyone is told.
        Room room; room.all_ready();
        room.held_offers = {0};
        require(room.host().start(room.revision()));
        room.rounds(5);
        require(room.host().cancel_start());
        room.rounds(3);
        expect(!room.host().start_pending() && room.host().snapshot().phase == net::LobbyPhase::staging, "#6045 Cancel ends the pending Start");
        expect(!room.host().cancel_start(), "#6045 Cancel with nothing pending is refused");
        bool told = false;
        for (const auto& line : room.client().chat_history()) told = told || line.text.find("Start was cancelled") != std::string::npos;
        expect(told, "#6045 the room is told the Start was cancelled");
        require(room.host().set_game({"data/art/maps/test.ted", {1}}, room.revision()));
        room.held_offers.clear();
        room.all_ready();
        require(room.host().start(room.revision()));
        room.rounds(3);
        expect(room.host().snapshot().phase == net::LobbyPhase::starting, "#6045 after Cancel a new Start publishes normally");
    }
    {
        // A guest leaving or withdrawing readiness cancels the wait; no Start is published for a room that changed.
        for (const bool leave : {true, false}) {
            Room room; room.all_ready();
            room.held_offers = {0};
            require(room.host().start(room.revision()));
            room.rounds(3);
            require(room.client().request(leave ? net::LobbyAction::leave : net::LobbyAction::unready, room.revision()));
            room.held_offers.clear();
            room.rounds(5);
            expect(!room.host().start_pending() && room.host().snapshot().phase == net::LobbyPhase::staging,
                "#6045 a guest leaving or withdrawing readiness cancels the pending Start even when the offer is ready");
            expect(room.host().notice().has_value(), "#6045 the host keeps a notice saying why the Start was cancelled");
        }
    }
    {
        // The derivation fails: the wait ends with the failure's own message, the room stays open.
        Room room; room.all_ready();
        room.held_offers = {0};
        require(room.host().start(room.revision()));
        room.rounds(3);
        room.held_offers.clear(); room.offer_fails = true;
        room.rounds(3);
        expect(!room.host().start_pending() && room.host().snapshot().phase == net::LobbyPhase::staging
            && room.host().notice() && room.host().notice()->message.find("synthetic derivation failure") != std::string::npos,
            "#6045 a failed derivation ends the wait and reports its failure");
    }
    {
        // #6117 review: a resumed Start refused by the room Lock (EAWR-NET-1774, the proved admission race) is not silent: the host
        // gets the refusal as its notice and the room is told, exactly as the synchronous Start reports it.
        Room room(2, 1, {}, true); room.async_lock = room.async_refuse = true; room.all_ready();
        room.held_offers = {0};
        require(room.host().start(room.revision()));
        expect(room.host().start_pending(), "#6045 the early-freeze room's Start waits on the offer hook");
        room.held_offers.clear();
        room.rounds(3);
        expect(!room.host().start_pending() && room.host().snapshot().phase == net::LobbyPhase::staging
            && room.host().notice() && room.host().notice()->message.find("Start raced a player joining.") != std::string::npos,
            "#6045 a resumed Start refused by the Lock reports the refusal to the host");
        bool told = false;
        for (const auto& line : room.client().chat_history()) told = told || line.text.find("Start was cancelled") != std::string::npos;
        expect(told, "#6045 and the room is told the Start was cancelled");
    }
    {
        // Closing the room while waiting.
        Room room; room.all_ready();
        room.held_offers = {0};
        require(room.host().start(room.revision()));
        require(room.host().close());
        expect(!room.host().start_pending() && room.host().snapshot().phase == net::LobbyPhase::closed, "#6045 closing the room ends the wait");
    }
}

// #6045: a guest's frozen setup waits on the offer hook without freezing the room, keeps the host's setup frames queued and
// proceeds when the hook answers.
void asynchronous_guest_setup() {
    Room room; room.all_ready();
    room.held_offers = {1};
    require(room.host().start(room.revision()));
    expect(!room.host().start_pending() && room.host().snapshot().phase == net::LobbyPhase::starting, "#6045 the host publishes Start (its offer is ready)");
    room.rounds(40);
    expect(room.client().snapshot().phase == net::LobbyPhase::starting && room.client().setup_pending() && !room.client().setup_phase(),
        "#6045 the guest is frozen for Start with its own setup pending, and its pump keeps returning");
    expect(room.offer_calls > 2, "#6045 the guest's pump asks the offer hook again");
    expect(!room.client().accept_setup(), "#6045 there is nothing to accept while the guest's setup is pending");
    room.held_offers.clear();
    room.rounds(3);
    expect(!room.client().setup_pending() && room.client().setup_phase() == net::SetupPhase::reviewing_offer,
        "#6045 the answered offer builds the guest's setup and the host's queued offer is reviewed");
    require(room.client().accept_setup());
    for (unsigned i = 0; i < 50 && room.client().snapshot().phase != net::LobbyPhase::committed; ++i) room.round();
    expect(room.host().snapshot().phase == net::LobbyPhase::committed && room.client().snapshot().phase == net::LobbyPhase::committed,
        "#6045 a guest that waited commits like any other");
    // The host cancelling the attempt while the guest waits clears the guest's pending setup.
    Room cancelled; cancelled.all_ready();
    cancelled.held_offers = {1};
    require(cancelled.host().start(cancelled.revision()));
    cancelled.rounds(5);
    require(cancelled.host().kick(1, cancelled.host().snapshot().revision));
    cancelled.rounds(3);
    expect(!cancelled.client().setup_pending(), "#6045 a pending guest setup ends when the room does");
    // #7527: the guest's setup fails after Start. An unlocked room returns to staging with the reason. A room that locked its roster at
    // Start cannot reopen and closes: today's behaviour, until Start waits for every seat's preparation.
    for (const bool locked : {false, true}) {
        Room failed(2, 1, {}, locked); failed.all_ready();
        failed.held_offers = {1};
        require(failed.host().start(failed.revision()));
        failed.rounds(5);
        expect(failed.client().setup_pending(), "#7527 the guest still prepares after Start");
        failed.offer_fails = true; failed.rounds(5);
        const auto phase = locked ? net::LobbyPhase::closed : net::LobbyPhase::staging;
        expect(failed.host().snapshot().phase == phase && failed.client().snapshot().phase == phase && !failed.host().result_ready(),
            "#7527 a guest setup failure after Start ends the Start on both peers");
        expect(failed.host().notice() && failed.host().notice()->message.find("synthetic derivation failure") != std::string::npos,
            "#7527 the host reads why the Start ended");
    }
}
void concurrent_campaign_preparation() {
    for (const auto workers : {1U, 8U}) for (const auto count : {2U, 3U, net::max_lobby_seats}) for (const bool host_first : {false, true}) {
        Room room(count, workers, {}, false, true);
        room.alias_mount_names = true;
        for (unsigned peer = 0; peer < count; ++peer) room.held_offers.insert(peer);
        room.network.fault = [](auto, auto, std::span<const std::uint8_t> bytes) {
            eawr::testing::FakeDelivery delivery;
            if (!bytes.empty() && bytes.front() == net::lobby_prepared_kind) {
                delivery.duplicate = true; delivery.ordered_delay = 2; delivery.duplicate_delay = 2;
            }
            return delivery;
        };
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(5);
        expect(room.host().start_pending() && room.contexts == 0 && room.builds == 0,
            "manifest freezes the room without starting setup or simulation");
        for (unsigned peer = 0; peer < count; ++peer) {
            expect(room.offers_by_peer[peer] > 0 && !room.sessions[peer].result_ready(), "every admitted peer prepares before any offer finishes");
            if (peer) expect(room.sessions[peer].setup_pending() && !room.sessions[peer].accept_setup(), "guest cannot accept an unprepared setup");
        }
        if (host_first) room.held_offers.erase(0);
        else for (unsigned peer = 1; peer < count; ++peer) room.held_offers.erase(peer);
        room.rounds(10);
        expect(room.host().start_pending() && room.contexts == 0, "either completion order waits for every peer's claim");
        for (unsigned peer = 1; peer < count; ++peer)
            require(room.sessions[peer].request(net::LobbyAction::snapshot, room.sessions[peer].snapshot().revision));
        room.rounds(10);
        expect(room.host().start_pending() && room.contexts == 0,
            "snapshot refreshes while either side prepares cannot release setup before unanimous claims");
        room.held_offers.clear(); room.rounds(20);
        expect(!room.host().start_pending() && room.contexts == count, "matching unanimous preparation enables ordinary setup");
        for (unsigned peer = 1; peer < count; ++peer) require(room.sessions[peer].accept_setup());
        room.rounds(80);
        for (const auto& session : room.sessions) expect(session.result_ready(), "all peers pass existing setup and tick-zero barriers after prepared agreement");
    }
    for (const auto* domain : {"build", "mod-order", "mod-bytes", "roster", "seats", "seed", "options", "rules",
             "gc-ai-controllers", "gc-prepared-owner", "gc-prepared-provider", "gc-tick-zero"}) {
        Room room(2, 1, {}, false, true);
        if (std::string_view(domain).starts_with("gc-")) room.bad_state_domain = domain;
        else room.bad_input_domain = domain;
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(12);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0,
            "manifest/state mismatch cancels before any adapter is built");
        expect(room.host().notice() && room.host().notice()->message.find(domain) != std::string::npos
            && room.host().notice()->message.find("peer 1") != std::string::npos, "mismatch diagnostic identifies peer and domain");
        expect(room.discarded[0] && room.discarded[1], "mismatch discards both candidates");
    }
    // Policy v4: the same comparison with the skirmish's own identity; a peer on the previous sandbox policy is refused.
    for (const bool old_peer : {false, true}) {
        Room room(2, 1, {}, false, true);
        room.skirmish_inputs = true; room.old_sandbox_peer = old_peer;
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(12);
        if (old_peer) {
            expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0, "a peer on another sandbox policy cancels the start");
            expect(room.host().notice() && room.host().notice()->message.find("sandbox") != std::string::npos
                && room.host().notice()->message.find("peer 1") != std::string::npos, "the lobby names the sandbox domain and the peer");
        } else {
            expect(room.host().snapshot().phase != net::LobbyPhase::staging || room.host().start_pending(),
                "peers on one sandbox policy are not cancelled");
            expect(!room.host().notice() || room.host().notice()->message.find("sandbox") == std::string::npos,
                "no sandbox mismatch between peers on one policy");
        }
    }
    for (const auto bad : {1U, 2U, 3U}) {
        Room room(2, 1, {}, false, true); room.bad_mounts = bad;
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(12);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.contexts == 0 && room.builds == 0,
            "per-layer content/order mismatch refuses before setup and play");
        expect(room.host().notice() && room.host().notice()->message.find("Fixture leaf") != std::string::npos
            && room.host().notice()->message.find("peer 1") != std::string::npos,
            "preflight and prepared tactical mismatches name the differing mod and peer");
    }
    {
        Room room(2, 1, {}, false, true); room.bad_offer = true;
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(12);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0
            && room.host().notice() && room.host().notice()->message.find("sealed offer") != std::string::npos,
            "a final offer difference refuses even if additional state claims match");
    }
}

// Review #6288: a Start that prepares first takes the early roster lock once, not again after unanimous claims.
void concurrent_preparation_locks_once() {
    unsigned calls[2]{};
    for (const bool concurrent : {false, true}) {
        Room room(2, 1, {}, true, concurrent); room.all_ready();
        require(room.host().start(room.revision())); room.rounds(20);
        if (concurrent) expect(room.lock_calls == 1, "preparation freezes the roster exactly once, before the guests' claims arrive");
        for (unsigned peer = 1; peer < 2; ++peer) require(room.sessions[peer].accept_setup());
        room.rounds(80);
        for (const auto& session : room.sessions) expect(session.result_ready(), "Start with an early roster lock completes");
        calls[concurrent] = room.lock_calls;
    }
    expect(calls[true] == calls[false], "preparing before Start asks the service to lock the same number of times as the ordinary Start");
}

// RGC-126: the manifest carries the host's resolved default player names as an additive list.
void preparation_manifest_names() {
    Room room(2, 1, {}, false, true); room.held_offers = {0, 1};
    std::optional<net::LobbyPrepare> manifest;
    room.network.before_send = [&](auto, auto, std::span<const std::uint8_t> bytes) {
        if (!bytes.empty() && bytes.front() == net::lobby_prepare_kind && !manifest)
            manifest = std::get<net::LobbyPrepare>(require(net::decode_lobby_frame(bytes)));
    };
    room.all_ready(); require(room.host().start(room.revision()));
    expect(manifest.has_value() && manifest->names.empty(), "a room without default players publishes no name list");
    const auto plain = require(net::encode_lobby_frame(*manifest));
    auto named = *manifest;
    named.names = {{3, "Default Three"}, {7, ""}, {9, "Default Nine"}};
    const auto bytes = require(net::encode_lobby_frame(named));
    expect(bytes.size() > plain.size() && std::equal(plain.begin(), plain.end(), bytes.begin()),
        "the name list only appends to the frame without names");
    expect(std::get<net::LobbyPrepare>(require(net::decode_lobby_frame(bytes))) .names == named.names, "the name list round trips");
    auto unsorted = named; unsorted.names = {{7, "B"}, {3, "A"}};
    expect(!net::encode_lobby_frame(unsorted), "names must be strictly ascending by player");
    auto duplicate = named; duplicate.names = {{3, "A"}, {3, "A"}};
    expect(!net::encode_lobby_frame(duplicate), "a player is named once");
    auto zero = named; zero.names = {{0, "A"}};
    expect(!net::encode_lobby_frame(zero), "player zero is no player");
    auto changed = named; changed.names[0].name = "Other";
    auto changed_bytes = require(net::encode_lobby_frame(changed));
    expect(changed_bytes != bytes, "a different resolved name is a different manifest");
    auto trailing = bytes; trailing.push_back(0);
    expect(!net::decode_lobby_frame(trailing), "bytes after the name list are refused");
    auto truncated = bytes; truncated.pop_back();
    expect(!net::decode_lobby_frame(truncated), "a truncated name list is refused");
    auto empty_count = plain; for (unsigned i = 0; i < 4; ++i) empty_count.push_back(0);
    expect(!net::decode_lobby_frame(empty_count), "an empty name list is never written");
}

void concurrent_preparation_cleanup() {
    {
        Room room(2, 1, {}, false, true); room.held_offers = {0, 1};
        std::optional<net::LobbyPrepare> changed;
        room.network.fault = [&](auto, auto, std::span<const std::uint8_t> bytes) {
            eawr::testing::FakeDelivery delivery;
            if (!bytes.empty() && bytes.front() == net::lobby_prepare_kind) {
                changed = std::get<net::LobbyPrepare>(require(net::decode_lobby_frame(bytes))); delivery.drop = true;
            }
            return delivery;
        };
        room.all_ready(); require(room.host().start(room.revision()));
        expect(changed.has_value(), "host published a preparation manifest before work");
        auto snapshot = std::get<net::LobbySnapshot>(require(net::decode_lobby_frame(changed->snapshot)));
        snapshot.game.options[0] = 1; changed->snapshot = require(net::encode_lobby_frame(snapshot));
        room.network.fault = {}; room.inject(0, 1, *changed); room.rounds(6);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.offers_by_peer[1] == 0
            && room.host().notice() && room.host().notice()->message.find("manifest") != std::string::npos,
            "changed frozen choices are refused before guest preparation and cancel the entire attempt");
    }
    for (const bool malformed : {false, true}) {
        Room room(2, 1, {}, false, true); room.held_offers = {0};
        std::optional<net::LobbyPrepared> captured;
        room.network.before_send = [&](auto, auto, std::span<const std::uint8_t> bytes) {
            if (!bytes.empty() && bytes.front() == net::lobby_prepared_kind)
                captured = std::get<net::LobbyPrepared>(require(net::decode_lobby_frame(bytes)));
        };
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(5);
        expect(captured.has_value(), "guest prepared claim is available before the host finishes");
        room.network.before_send = {};
        if (malformed) {
            auto bytes = require(net::encode_lobby_frame(*captured)); bytes.back() ^= 1;
            require(room.transports[1]->send(0, bytes));
        } else {
            captured->domains.front().digest[0] ^= 1; room.inject(1, 0, *captured);
        }
        room.rounds(5);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0,
            "malformed or conflicting duplicate claims cancel everyone before setup");
    }
    for (const auto action : {net::LobbyAction::unready, net::LobbyAction::leave}) {
        Room room(3, 1, {}, false, true); room.held_offers = {0, 1, 2}; room.all_ready();
        require(room.host().start(room.revision())); room.rounds(4);
        require(room.client().request(action, room.revision())); room.rounds(4);
        room.held_offers.clear(); room.rounds(4);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0 && !room.host().start_pending(),
            "withdrawal/departure wins over any later preparation result");
    }
    {
        Room room(2, 1, {}, false, true); room.held_offers = {0};
        std::optional<net::LobbyPrepare> old_manifest; std::optional<net::LobbyPrepared> old_claim;
        room.network.before_send = [&](auto, auto, std::span<const std::uint8_t> bytes) {
            if (bytes.empty() || (bytes.front() != net::lobby_prepare_kind && bytes.front() != net::lobby_prepared_kind)) return;
            const auto decoded = require(net::decode_lobby_frame(bytes));
            if (const auto* manifest = std::get_if<net::LobbyPrepare>(&decoded)) old_manifest = *manifest;
            if (const auto* claim = std::get_if<net::LobbyPrepared>(&decoded)) old_claim = *claim;
        };
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(8);
        expect(old_manifest && old_claim, "old attempt generated its own manifest and guest claim");
        const auto first_attempt = room.host().snapshot().start_attempt;
        room.network.before_send = {};
        require(room.host().cancel_start()); room.rounds(4);
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(4);
        expect(first_attempt != room.host().snapshot().start_attempt, "retry always creates a fresh attempt");
        room.inject(0, 1, *old_manifest); room.inject(1, 0, *old_claim);
        auto rebound = *old_claim; rebound.revision = room.revision(); room.inject(1, 0, rebound);
        room.inject(0, 1, net::LobbySetupFrame{"test-room", room.revision(), {net::setup_start_kind}, first_attempt});
        room.rounds(4);
        expect(room.host().start_pending() && room.builds == 0, "old manifests, claims and setup envelopes cannot complete a retry");
        room.held_offers.clear(); room.rounds(10);
        require(room.client().accept_setup()); room.rounds(50);
        expect(room.client().result_ready(), "clean retry can still complete after stale traffic is rejected");
    }
    {
        Room room(3, 1, {}, false, true); room.all_ready();
        room.network.fail_send = [](auto from, auto to, std::span<const std::uint8_t> bytes) {
            return from == 0 && to == 2 && !bytes.empty() && bytes.front() == net::lobby_prepared_kind;
        };
        require(room.host().start(room.revision()));
        unsigned failures{};
        for (unsigned round = 0; round < 12; ++round) {
            ++room.network.round;
            for (unsigned peer = 0; peer < room.sessions.size(); ++peer) {
                auto pumped = room.sessions[peer].pump(room.network.round);
                if (!pumped) { expect(peer == 0, "only the failed host release reports a send failure"); ++failures; }
            }
        }
        expect(failures == 1 && room.host().snapshot().phase == net::LobbyPhase::staging && room.contexts == 0
            && !room.host().result_ready() && !room.client().result_ready(),
            "partial unanimous-release delivery cancels the attempt without creating setup for a subset");
    }
    {
        Room room(2, 1, {}, false, true); room.held_offers = {0, 1}; room.all_ready();
        require(room.host().start(room.revision())); room.rounds(4);
        const auto attempt = room.host().snapshot().start_attempt;
        require(room.client().request(net::LobbyAction::leave, room.revision())); room.rounds(4);
        room.sessions[1] = require(net::LobbySession::join(*room.transports[1], "test-room", 0, room.hooks(1)));
        require(room.host().admit(1, "new-admission", selection(1), 2, room.revision())); room.rounds(4);
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(4);
        expect(room.host().snapshot().start_attempt != attempt, "reconnected transport index receives a new preparation attempt");
        room.held_offers.clear(); room.rounds(12); require(room.client().accept_setup()); room.rounds(50);
        expect(room.client().result_ready(), "disconnect/rejoin retries with the new admitted seat binding");
    }
    {
        net::LobbyLimits limits; limits.preparation_timeout_ms = 20;
        Room room(2, 1, limits, false, true); room.held_offers = {1}; room.all_ready();
        require(room.host().start(room.revision())); room.rounds(30);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0 && room.host().notice()
            && room.host().notice()->message.find("Preparation took longer than") != std::string::npos, "missing prepared claim times out without subset commit");
    }
    {
        // #6288 review: a hook's empty refusal text still reaches the host at once, with a fixed message.
        Room room(2, 1, {}, false, true); room.bad_mounts = 4; room.all_ready();
        require(room.host().start(room.revision())); room.rounds(12);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0 && room.host().notice()
            && room.host().notice()->message.find("peer 1: The campaign could not be prepared on this computer.") != std::string::npos,
            "an empty guest refusal message cancels the attempt immediately with the fixed text");
    }
    {
        // #6288 review round 3: a whitespace-only refusal text is replaced by the same fixed text.
        Room room(2, 1, {}, false, true); room.bad_mounts = 5; room.all_ready();
        require(room.host().start(room.revision())); room.rounds(12);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0 && room.host().notice()
            && room.host().notice()->message.find("peer 1: The campaign could not be prepared on this computer.") != std::string::npos,
            "a whitespace-only guest refusal message cancels the attempt immediately with the fixed text");
    }
    {
        // The host's own pending derivation still expires: the preparation bound (net::preparation_timeout_minutes) is the only limit once nothing is exempt.
        net::LobbyLimits limits; limits.preparation_timeout_ms = 20;
        Room room(2, 1, limits, false, true); room.held_offers = {0, 1}; room.all_ready();
        require(room.host().start(room.revision())); room.rounds(30);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0 && room.host().notice()
            && room.host().notice()->message.find("Preparation took longer than") != std::string::npos, "a held host offer times out without subset commit");
    }
    {
        Room room(3, 1, {}, false, true); room.all_ready();
        room.network.fail_send = [](auto, auto to, std::span<const std::uint8_t> bytes) {
            return to == 2 && !bytes.empty() && bytes.front() == net::lobby_prepare_kind;
        };
        expect(!room.host().start(room.revision()), "partial manifest broadcast reports its failure");
        room.rounds(6);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && !room.host().result_ready()
            && !room.client().result_ready() && room.builds == 0, "partial broadcast cannot commit the surviving subset");
    }
    {
        Room room(2, 1, {}, false, true); room.held_offers = {0, 1}; room.all_ready();
        require(room.host().start(room.revision())); room.rounds(4); room.network.open[1] = false;
        room.rounds(4);
        expect(room.host().snapshot().phase == net::LobbyPhase::staging && room.builds == 0, "disconnect cancels preparation before setup");
    }
    {
        Room room(2, 1, {}, true, true); room.all_ready(); room.held_offers = {0, 1};
        require(room.host().start(room.revision())); room.rounds(4); require(room.host().cancel_start()); room.rounds(4);
        expect(room.host().snapshot().phase == net::LobbyPhase::closed, "cancellation after irreversible roster lock requires room recreation");
    }
}

void preparation_codec() {
    Room room(2, 1, {}, false, true); room.all_ready(); room.held_offers = {0, 1};
    std::vector<Bytes> frames;
    room.network.before_send = [&](auto, auto, std::span<const std::uint8_t> bytes) {
        if (!bytes.empty() && (bytes.front() == net::lobby_prepare_kind || bytes.front() == net::lobby_prepared_kind))
            frames.emplace_back(bytes.begin(), bytes.end());
    };
    require(room.host().start(room.revision())); room.rounds(3); room.held_offers.erase(1); room.rounds(3);
    for (const auto& bytes : frames) {
        expect(require(net::encode_lobby_frame(require(net::decode_lobby_frame(bytes)))) == bytes, "preparation codec round trip is canonical");
        for (std::size_t size = 0; size < bytes.size(); ++size)
            expect(!net::decode_lobby_frame(std::span(bytes).first(size)), "truncated preparation frame is refused");
        auto old = bytes; old[1] = 7; // Last room protocol without the AB-45 selection byte.
        const auto refused = net::decode_lobby_frame(old);
        expect(!refused && refused.error().message.find("needs version " + std::to_string(net::lobby_wire_version) + " ") != std::string::npos, "mixed lobby protocol refuses explicitly");
        auto trailing = bytes; trailing.push_back(0); expect(!net::decode_lobby_frame(trailing), "trailing preparation bytes are refused");
    }
    expect(frames.size() >= 2, "both preparation frame kinds were exercised");
    const auto decoded = require(net::decode_lobby_frame(frames.back()));
    auto claim = std::get<net::LobbyPrepared>(decoded);
    const auto original = require(net::encode_lobby_frame(claim));
    expect(!claim.layers.empty(), "prepared fixture carries actual layer claims");
    claim.layers.front().name = "Same content installed manually";
    const auto renamed = require(net::encode_lobby_frame(claim));
    expect(std::equal(original.end() - 32, original.end(), renamed.end() - 32),
        "local mod labels do not enter the prepared content checksum");
    auto tampered = original; tampered[tampered.size() - 33] ^= 1;
    expect(!net::decode_lobby_frame(tampered), "changed layer digest without a matching claim checksum is refused");
    claim.layers.front().digest = {};
    expect(!net::encode_lobby_frame(claim), "unavailable consumed-content checksum is refused");
    claim = std::get<net::LobbyPrepared>(decoded);
    claim.layers.resize(257, claim.layers.front());
    expect(!net::encode_lobby_frame(claim), "oversized preparation layer list is refused");
    claim = std::get<net::LobbyPrepared>(decoded);
    claim.domains.push_back(claim.domains.front());
    expect(!net::encode_lobby_frame(claim), "duplicate or unordered claim domains are refused");
}


// The host's mod digests may finish after its room opened. The host then refreshes its description for the guests, who compare
// again once both sides are ready. Display only: no revision, no readiness change, no wait for Start.
namespace refresh_support {
using Digest32 = std::array<std::uint8_t, 32>;
Digest32 digest(std::uint8_t value) { Digest32 out{}; out[0] = value; return out; }
// The same path-and-size tree on both sides: only the content digest can tell a same-size edit apart.
eawr::mods::ModDescription describe(std::optional<std::uint8_t> content) {
    namespace mods = eawr::mods;
    mods::DescriptionEntry entry;
    entry.kind = mods::DescriptionKeyKind::workshop; entry.key = "workshop:alpha"; entry.name = "Alpha"; entry.version = "1";
    entry.portable_tree = digest(1);
    if (content) entry.checksum = digest(*content);
    return mods::ModDescription{true, {entry}};
}
std::vector<std::uint8_t> encoded(const eawr::mods::ModDescription& description) {
    auto bytes = eawr::mods::encode_description(description);
    expect(bytes.has_value(), "the test mod description encodes");
    return bytes.value_or(std::vector<std::uint8_t>{});
}
std::string message(const std::vector<std::uint8_t>& host_bytes, const eawr::mods::ModDescription& local) {
    const auto host = eawr::mods::decode_description(host_bytes);
    expect(host.has_value(), "the host description decodes");
    return host ? eawr::viewer::mod_mismatch_message(*host, local) : std::string("undecodable");
}
}
void host_mod_description_refresh() {
    using namespace refresh_support;
    const auto local = describe(9);
    const auto unready = encoded(describe(std::nullopt));
    {   // Same-size content mismatch: invisible until the host digest arrives, then reported to the guest in the lobby.
        Room room(2, 1, {}, false, false, unready);
        expect(room.client().snapshot().mounted_mods == unready && room.client().mounted_mods_refreshes() == 0, "the guest starts from the room-open description");
        expect(message(room.client().snapshot().mounted_mods, local).empty(), "a missing host digest cannot show a content mismatch yet");
        room.all_ready();
        const auto revision = room.revision();
        const auto late = encoded(describe(5));
        require(room.host().refresh_mounted_mods(late)); room.rounds(2);
        expect(room.client().mounted_mods_refreshes() == 1 && room.client().snapshot().mounted_mods == late, "the late host digest reaches the guest");
        expect(room.host().snapshot().mounted_mods == late, "later admissions see the refreshed description in the host snapshot");
        expect(room.revision() == revision && room.client().snapshot().revision == revision, "a refresh does not advance the room revision");
        expect(std::all_of(room.host().snapshot().seats.begin(), room.host().snapshot().seats.end(), [](const auto& seat) { return seat.ready; })
            && std::all_of(room.client().snapshot().seats.begin(), room.client().snapshot().seats.end(), [](const auto& seat) { return seat.ready; }),
            "a refresh keeps every seat ready");
        const auto warning = message(room.client().snapshot().mounted_mods, local);
        expect(warning.find("Alpha") != std::string::npos, "the refreshed host digest exposes the same-size content mismatch");
        require(room.host().refresh_mounted_mods(late)); room.rounds(2);
        expect(room.client().mounted_mods_refreshes() == 1, "an unchanged description is not sent again");
        // Never blocks: the room still starts and commits with the refreshed description.
        require(room.host().start(room.revision())); room.rounds(3);
        require(room.client().accept_setup());
        for (unsigned i = 0; i < 50 && room.client().snapshot().phase != net::LobbyPhase::committed; ++i) room.round();
        expect(room.host().snapshot().phase == net::LobbyPhase::committed && room.client().snapshot().phase == net::LobbyPhase::committed,
            "a mod refresh never blocks Start");
        expect(!room.host().refresh_mounted_mods(encoded(describe(6))), "a committed room takes no refresh");
    }
    {   // Matching content stays quiet.
        Room room(2, 1, {}, false, false, unready);
        require(room.host().refresh_mounted_mods(encoded(describe(9)))); room.rounds(2);
        expect(room.client().mounted_mods_refreshes() == 1, "the matching host digest still arrives");
        expect(message(room.client().snapshot().mounted_mods, local).empty(), "matching content raises no warning");
    }
    {   // Only the host sends it, only valid descriptions, and only while staging.
        Room room(3, 1, {}, false, false, unready);
        expect(!room.client().refresh_mounted_mods(encoded(describe(5))), "a guest cannot refresh the host description");
        expect(!room.host().refresh_mounted_mods({}) && !room.host().refresh_mounted_mods({9, 1, 0, 0, 0, 0}), "empty and invalid descriptions are refused");
        room.inject(1, 2, net::LobbyModsRefresh{"test-room", encoded(describe(5))}); room.rounds(2);
        expect(room.sessions[2].mounted_mods_refreshes() == 0 && room.sessions[2].snapshot().mounted_mods == unready
            && room.sessions[2].dropped_frames() > 0, "a refresh from another guest is dropped");
        room.all_ready(); require(room.host().start(room.revision())); room.rounds(3);
        expect(!room.host().refresh_mounted_mods(encoded(describe(5))), "a starting room takes no refresh");
    }
}

// #6468: the host's settled list that cannot be sent gets its own accurate reason (the host sees it in a message box), and a refused
// refresh is retried with a growing pause and a cap instead of every frame.
void host_mod_list_not_shared() {
    namespace mods = eawr::mods;
    using eawr::viewer::host_mod_list_unsendable_reason;
    expect(host_mod_list_unsendable_reason(std::nullopt).find("could not be prepared") != std::string::npos,
        "no encoding: the list could not be prepared");
    const std::vector<std::uint8_t> huge(eawr::net::max_lobby_mod_description_bytes + 1, 0);
    const auto too_big = host_mod_list_unsendable_reason(huge);
    expect(too_big.find("too large") != std::string::npos && too_big.find(std::to_string(huge.size())) != std::string::npos
        && too_big.find(std::to_string(eawr::net::max_lobby_mod_description_bytes)) != std::string::npos,
        "an over-size list names its size and the limit");
    mods::ModDescription plain;
    plain.complete = true;
    plain.entries.push_back({mods::DescriptionKeyKind::manual, "", "Plain Mod", std::nullopt, std::nullopt});
    const auto fine = mods::encode_description(plain);
    expect(fine && host_mod_list_unsendable_reason(fine).empty(), "an ordinary list is sendable");
    auto marked = plain;
    marked.entries.front().name = "Mod" "\xE2\x80\x8E";
    const auto refused = mods::encode_description(marked);
    const auto codec = refused ? host_mod_list_unsendable_reason(refused) : std::string{};
    expect(refused && !codec.empty() && codec.find("too large") == std::string::npos && codec.find("cannot carry") != std::string::npos,
        "text the room codec refuses gets its own reason, not 'too large'");

    using Clock = std::chrono::steady_clock;
    eawr::viewer::HostModRefreshRetry retry;
    const auto t0 = Clock::now();
    expect(retry.ready(t0), "a first try is never delayed");
    bool capped = false;
    auto now = t0;
    std::chrono::milliseconds previous{0}, longest{0};
    for (unsigned attempt = 1; attempt <= eawr::viewer::HostModRefreshRetry::max_attempts; ++attempt) {
        capped = retry.refused(now);
        expect(capped == (attempt == eawr::viewer::HostModRefreshRetry::max_attempts), "only the last allowed refusal reports the cap");
        const auto pause = std::chrono::duration_cast<std::chrono::milliseconds>(retry.next - now);
        expect(pause >= previous && pause.count() > 0, "the pause between tries never shrinks");
        expect(!retry.ready(now) && retry.ready(retry.next), "no retry before the pause is over, one after it");
        previous = pause; longest = std::max(longest, pause);
        now = retry.next;
    }
    expect(capped && longest <= std::chrono::milliseconds(3200), "the retry gives up after a few tries and the pause stays bounded");

    // #8914: the host's wait for its own mod digests. It says how far it is, notes a stall, and is given up only once nothing moved
    // for the bound, counted from the LAST progress.
    eawr::viewer::HostModDigestWait wait;
    const auto s0 = Clock::now();
    auto step = wait.step(s0, 0, 0, 0);
    expect(!step.give_up && step.status.find("Looking for") != std::string::npos, "before the files are known the wait says it is looking");
    step = wait.step(s0 + std::chrono::seconds(1), 13464, 13520, 900);
    expect(!step.give_up && step.status == "13464 of 13520 mod files checked.", "the banner names files checked of the total");
    step = wait.step(s0 + std::chrono::seconds(31), 13464, 13520, 900);
    expect(!step.give_up && step.status.find("No progress for 30 s") != std::string::npos, "a stall of 30 s is said plainly");
    step = wait.step(s0 + std::chrono::seconds(100), 13465, 13520, 900);
    expect(!step.give_up && step.status.find("No progress") == std::string::npos, "one more file hashed restarts the count");
    step = wait.step(s0 + std::chrono::seconds(100 + 119), 13465, 13520, 900);
    expect(!step.give_up, "119 s after the last progress it still waits, though 219 s passed since the start");
    step = wait.step(s0 + std::chrono::seconds(100 + 120), 13465, 13520, 900);
    expect(step.give_up && step.give_up_reason.find("13465 of 13520 files") != std::string::npos
            && step.give_up_reason.find("could not check the host's mods") != std::string::npos
            && step.give_up_reason.find("Start is allowed anyway") != std::string::npos,
        "after 120 s without progress the wait is given up with a plain notice that names the numbers");
    // #8961: bytes read inside one very large file are progress too, although no file finishes.
    eawr::viewer::HostModDigestWait large;
    static_cast<void>(large.step(s0, 7, 8, 1000));
    step = large.step(s0 + std::chrono::seconds(119), 7, 8, 2000);
    expect(!step.give_up && step.status == "7 of 8 mod files checked.", "a large file that is still being read is no stall");
    step = large.step(s0 + std::chrono::seconds(130), 7, 8, 2000);
    expect(!step.give_up, "the bound counts from the last bytes read");
    expect(large.step(s0 + std::chrono::seconds(119 + 120), 7, 8, 2000).give_up, "a read that stops is still given up");

    // #9009: the log says what a guest's mod review waits for, once per change and never per frame.
    using Wait = eawr::viewer::ModReviewWait;
    using State = eawr::viewer::ModReviewState;
    const State joining{.joining = true}, hashing{.to_compare = true, .hashing = true}, judging{.to_compare = true},
        prompt{.to_compare = true, .prompt_open = true, .box_open = true},
        parked{.to_compare = true, .hashing = true, .box_open = true}, idle_box{.box_open = true};
    expect(mod_review_wait(joining) == Wait::host_message && mod_review_wait(hashing) == Wait::hashing
            && mod_review_wait(judging) == Wait::none && mod_review_wait(prompt) == Wait::prompt_answer
            && mod_review_wait(parked) == Wait::other_box && mod_review_wait(idle_box) == Wait::none,
        "each state of the review names what it waits for");
    eawr::viewer::ModReviewWaitLog review_log;
    std::vector<std::string> lines;
    for (const auto& state : {State{}, joining, hashing, prompt, State{}})
        for (int frame = 0; frame < 50; ++frame)
            if (auto line = review_log.step(mod_review_wait(state))) lines.push_back(std::move(*line));
    expect(lines.size() == 4 && lines[0].find("the host's message") != std::string::npos
            && lines[1].find("still being hashed") != std::string::npos
            && lines[2].find("answer to the mod prompt") != std::string::npos
            && lines[3].find("no longer waits") != std::string::npos,
        "200 frames in four waits write four lines");
}

// #7198: the wait text and the room's preparation deadline come from one constant; neither carries its own number.
void preparation_bound_has_one_source() {
    const auto bound = std::to_string(net::preparation_timeout_minutes) + " minutes";
    expect(net::preparation_timeout_minutes >= 2 && net::preparation_timeout_minutes <= 5, "the bound is between the 2 minute floor and the owner's 5 minute ceiling");
    expect(net::LobbyLimits{}.preparation_timeout_ms == net::preparation_timeout_minutes * 60'000, "the default deadline equals the constant");
    const auto host = net::galactic_prepare_wait_text(true, 42);
    const auto guest = net::galactic_prepare_wait_text(false, 42);
    // Owner (net-3): short lines; the counter is in seconds and the locked note goes into the first chat line only.
    expect(host == "Preparing the campaign (42 s). Gives up after " + bound + ".", "the host line reads as specified, with the constant's value");
    expect(guest == "Preparing your copy (42 s).", "the client line reads as specified");
    expect(net::galactic_prepare_locked_note == "Room locked while preparing.", "the host's one-off locked note");
    expect(host.find("locked") == std::string::npos, "the repeating line does not carry the locked note");
    const auto limit = net::LobbyLimits{}.preparation_timeout_ms;
    expect(net::preparation_timeout_message(limit, limit + 250).rfind("Preparation took longer than " + bound + " (" + std::to_string(limit / 1000) + " s): ", 0) == 0
        && net::preparation_timeout_message(limit, limit).find("try again") != std::string::npos, "the timeout message names the bound, the elapsed time and a hint");
    for (const auto& line : {host, guest})
        expect(line.find("12 minutes") == std::string::npos && line.find("20 minutes") == std::string::npos, "no stale second number");
}

// #8952: a refused saved-game restore is told in plain words: the diagnostic code picks one reason and one next step (string table keys),
// the code is only the small text, an unknown code gets the generic pair, and the host's own Cancel restore is not a refusal.
void checkpoint_refusal_plain_text() {
    namespace viewer = eawr::viewer;
    const auto stub = [](const std::string_view key) { return "[" + std::string(key) + "]"; };
    const auto pair = [&](const std::string_view code) {
        const auto text = viewer::checkpoint_refusal_text(code, stub);
        return text.reason + "|" + text.next;
    };
    const std::string report = "[TEXT_EAWR_CKP_REFUSED_NEXT_REPORT]";
    const std::string same_build = "[TEXT_EAWR_CKP_REFUSED_NEXT_SAME_BUILD]";
    expect(pair("EAWR-CKP-0109") == "[TEXT_EAWR_CKP_REFUSED_MISMATCH]|" + report, "a CKP-0109 refusal gets its own plain reason and the report step");
    for (const char* damaged : {"EAWR-CKP-0101", "EAWR-CKP-0105", "EAWR-CKP-0108", "EAWR-CKP-0111"})
        expect(pair(damaged) == "[TEXT_EAWR_CKP_REFUSED_DAMAGED]|" + report, "a damaged or unreadable file");
    expect(pair("EAWR-CKP-0102") == "[TEXT_EAWR_CKP_REFUSED_VERSION]|" + same_build, "another version");
    expect(pair("EAWR-CKP-0103") == "[TEXT_EAWR_CKP_REFUSED_OTHER_BUILD]|" + same_build, "another build");
    expect(pair("EAWR-CKP-0104") == "[TEXT_EAWR_CKP_REFUSED_TOO_LARGE]|[TEXT_EAWR_CKP_REFUSED_NEXT_PICK]", "too large");
    expect(pair("EAWR-CKP-0106") == "[TEXT_EAWR_CKP_REFUSED_UNKNOWN_PART]|" + same_build && pair("EAWR-CKP-0107") == pair("EAWR-CKP-0106"), "a part this build does not read");
    expect(pair("EAWR-CKP-0112") == "[TEXT_EAWR_CKP_REFUSED_OLD_BATTLES]|[TEXT_EAWR_CKP_REFUSED_NEXT_OLD_BATTLES]", "records of another build point at Load without old battle history");
    expect(pair("EAWR-SIM-0501") == "[TEXT_EAWR_CKP_REFUSED_SETUP]|[TEXT_EAWR_CKP_REFUSED_NEXT_MODS]", "the campaign setup of the save does not fit the game data");
    for (const char* generic : {"EAWR-CKP-0110", "EAWR-XYZ-9999", ""})
        expect(pair(generic) == "[TEXT_EAWR_CKP_REFUSED_FAILED]|" + report, "an unknown or empty code gets the generic sentence");
    const auto text = viewer::checkpoint_refusal_text("EAWR-CKP-0109", stub);
    expect(text.headline == "[TEXT_EAWR_CKP_REFUSED_HEADLINE]" && text.code == "EAWR-CKP-0109", "the headline and the code travel with the sentences");
    expect(text.sentence() == text.reason + " " + text.next, "the panel and wait line carry the reason and the next step");
    expect(text.wait == "[TEXT_EAWR_CKP_REFUSED_WAIT]", "one short line for the header and the wait line");
    const auto chat = text.chat_lines("Error code:");
    expect(chat.size() == 4 && chat[0] == text.headline && chat[1] == text.reason && chat[2] == text.next && chat[3] == "Error code: EAWR-CKP-0109",
        "the chat gets one short line each: headline, reason, what to do, the code last");
    for (const auto& line : chat)
        expect(line.find("reconstructed") == std::string::npos && line.find("galactic-ai") == std::string::npos,
            "the internal message of the diagnostic never reaches the player's sentences");
    expect(viewer::checkpoint_refusal_text("", stub).chat_lines("Error code:").size() == 3, "no code, no code line");
    expect(viewer::checkpoint_refusal_is_cancel("checkpoint transfer: selection_cleared")
        && !viewer::checkpoint_refusal_is_cancel("reconstructed section differs: galactic-ai@1234"), "the host's Cancel restore is not announced as a refusal");
    // #8950: which refusal stops the host's own running restore.
    net::SaveTransferView transfer; transfer.epoch = 4;
    expect(!viewer::checkpoint_refusal_ends_host_restore(true, 4, transfer), "no refusal, the host's restore runs on");
    transfer.refusal.emplace(); transfer.refusal->message = "checkpoint transfer: EAWR-CKP-0109: reconstructed section differs";
    expect(viewer::checkpoint_refusal_ends_host_restore(true, 4, transfer), "a guest's refusal of the running selection ends the host's restore");
    expect(!viewer::checkpoint_refusal_ends_host_restore(false, 4, transfer), "nothing to end when no restore runs");
    expect(!viewer::checkpoint_refusal_ends_host_restore(true, 5, transfer), "a refusal of an earlier attempt never aborts a new restore");
    for (const char* kept : {"selection_cleared", "peer_disconnected", "room_changed_during_restore"}) {
        transfer.refusal->message = std::string("checkpoint transfer: ") + kept;
        expect(!viewer::checkpoint_refusal_ends_host_restore(true, 4, transfer), "a cancel or a changed room keeps its own path");
    }
}

int main() {
    try {
        checkpoint_refusal_plain_text();
        preparation_bound_has_one_source();
        skirmish_content_admission();
        missing_map_admission();
        host_mod_description_refresh();
        host_mod_list_not_shared();
        concurrent_campaign_preparation(); concurrent_preparation_locks_once(); concurrent_preparation_cleanup(); preparation_codec(); preparation_manifest_names();
        asynchronous_host_start(); asynchronous_guest_setup();
        revised_layer_join(); early_freeze_cancellation(); cancellation_during_roster_confirmation(); asynchronous_roster_lock(); credential_delivery_retry(); atomic_game_configuration(); ready_rules_per_change_type(); concurrent_guest_choices(); codec(); authority_and_revisions(); chat_contracts(); recovery_and_budgets(); send_failures_and_envelopes();
        admission_kick_close(); failed_malformed_frame_refusal(); damaged_frames_during_departures(); second_departure_during_loss_scan();
        concurrent_staging_departures(); cancel_send_failure(); editable_team_rules(); start_races(); guest_waits_for_own_barrier(); committed_guest_barrier_failure_is_typed(); mesh_refusal_and_start_gate(); retained_transport_maps_room_peers(); early_setup_of_a_cancelled_start_is_dropped();
        std::string baseline, nine_baseline, close_three_baseline, close_nine_baseline, late_baseline;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            for (const bool roster_late : {false, true}) {
                const auto late = start_overtaken_by_another_guest(workers, roster_late);
                if (late_baseline.empty()) late_baseline = late;
                expect(late == late_baseline, "late Start battles equal at 1/2/4/8 workers");
            }
            const auto close_three = close_inside_start_drain(3, workers);
            const auto close_nine = close_inside_start_drain(9, workers);
            if (close_three_baseline.empty()) close_three_baseline = close_three;
            if (close_nine_baseline.empty()) close_nine_baseline = close_nine;
            expect(close_three == close_three_baseline && close_nine == close_nine_baseline,
                "Start drain close/refill battles equal at 1/2/4/8 workers");
            const auto nine_hash = nine_seats_three_sides(workers);
            if (nine_baseline.empty()) nine_baseline = nine_hash;
            expect(nine_hash == nine_baseline, "nine-seat battles equal at 1/2/4/8 workers");
            const auto hash = battle(workers);
            if (baseline.empty()) baseline = hash;
            expect(hash == baseline, "staging-to-setup battle identical at 1/2/4/8 workers");
        }
        std::cout << "lobby contracts passed: authority/revisions, nine seats/three sides, bounded chat, Start races, setup/content/tick-zero and 1/2/4/8 battle\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
