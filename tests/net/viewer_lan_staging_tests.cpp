#include "viewer_lan_fixtures.hpp"
#include "eawr/vfs/vfs.hpp"
#include "lan_match.hpp"
#include "skirmish_prepare.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/net/lan_credentials.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/net/tcp_transport.hpp"
#include "eawr/net/match_chat_hub.hpp"
#include "eawr/platform/cheat_announcement.hpp"
#include "eawr/net/setup.hpp"
#include "eawr/net/tactical_adapter.hpp"
#include "../skirmish/setup_map_golden.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <span>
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
namespace {
// Start reaches a peer's room before that peer can hand over: its own setup is still prepared on a worker and compared with the
// offer. So a handover is waited for; it does not follow from the `starting` phase (#10416).
template<class Matches, class Wait>
std::vector<eawr::skirmish::FixtureOptions> take_starts(const Matches& matches, const Wait& wait) {
    std::vector<std::optional<eawr::skirmish::FixtureOptions>> taken(matches.size());
    wait([&] {
        bool all = true;
        for (std::size_t peer = 0; peer < matches.size(); ++peer) {
            if (!taken[peer]) taken[peer] = matches[peer]->take_start();
            all = all && taken[peer].has_value();
        }
        return all;
    });
    std::vector<eawr::skirmish::FixtureOptions> result;
    for (auto& start : taken) result.push_back(std::move(*start));
    return result;
}

void playable_station_candidates() {
    stage = "loaded playable station candidates in authoritative LAN staging";
    const auto directory = std::filesystem::temp_directory_path()
        / ("eawr-lan-candidates-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    setup_map_golden::write_playable_candidate_corpus(directory);
    const eawr::vfs::MountSpec mount{.layer_id = "lan-candidates", .data_root = directory,
        .loose_logical_prefix = "data", .active_archives = {}};
    auto filesystem = require(eawr::vfs::Vfs::mount(std::span(&mount, 1)));
    auto loaded = require(eawr::data::load_catalog(filesystem, eawr::data::Profile::foc));
    auto maps = require(eawr::skirmish::setup_maps(filesystem, loaded.catalog));
    expect(maps.size() == 1 && maps.front().unavailable.empty(), "LAN loads the authored station candidate map");
    for (auto& team : maps.front().teams) {
        expect(team.factions == std::vector<std::string>{"Rebel", "Empire", "Additional_Fleet"},
            "LAN receives only canonical playable station candidates");
        // Exercise the LAN guard independently of the loader's canonical spelling.
        team.factions.front() = "rEbEl";
    }
    auto initial = human_setup(2);
    eawr::skirmish::FixtureOptions selected;
    selected.map = maps.front().path; selected.match = initial.skirmish->match;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 0, true, {}, 0}, {2, "Empire", 1, true, {}, 1}};
    const viewer::LanLobbyBuilder builder = [initial](const auto& options) mutable {
        auto built = initial;
        built.skirmish->map = *options.map;
        built.skirmish->slots.clear();
        for (const auto& slot : *options.slots) {
            built.skirmish->slots.push_back({slot.slot, slot.human, slot.colour_index, slot.fleet, slot.difficulty});
            built.players[slot.slot - 1].faction_id = eawr::skirmish::faction_id(slot.faction);
            built.players[slot.slot - 1].team_id = slot.team;
        }
        return eawr::core::Result<tactical::TacticalSetup>::success(std::move(built));
    };
    auto host = make_match(), guest = make_match();
    for (const auto& match : {host, guest}) {
        match->configure_factions({"Rebel", "Empire", "Additional_Fleet", "Pirates"});
        match->configure_lobby(match == host ? "Candidate host" : "Candidate guest", match == host ? 0U : 1U, maps, builder);
    }
    host->host(0); host->pump_setup(selected);
    expect(host->lobby_state().has_value(), "LAN host accepts mixed-case station support");
    guest->join("127.0.0.1:" + std::to_string(host->view().port));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (!guest->lobby_state() || !host->lobby_state() || host->lobby_state()->snapshot.seats.size() != 2
        || guest->lobby_state()->snapshot != host->lobby_state()->snapshot) {
        expect(std::chrono::steady_clock::now() < deadline, "playable station candidate LAN admission deadline");
        host->pump_setup(selected); guest->pump_setup({});
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    auto guest_seat = host->lobby_state()->snapshot.seats.back();
    guest_seat.selection.faction = "Rebel";
    expect(host->lobby_assign(guest_seat.peer, guest_seat.selection),
        "authoritative LAN validation accepts canonical faction against mixed-case station support");
    for (const auto* invalid : {"Pirates", "Not_A_Faction"}) {
        const auto before = host->lobby_state()->snapshot;
        guest_seat.selection.faction = invalid;
        expect(!host->lobby_assign(guest_seat.peer, guest_seat.selection),
            "a peer faction string cannot admit non-playable or non-faction station affiliations");
        const auto rejected = host->lobby_state();
        expect(rejected && rejected->snapshot == before && rejected->notice
            && rejected->notice->message.find("Project limit:") != std::string::npos
            && rejected->notice->message.find(invalid) != std::string::npos,
            "LAN retains the roster and names the project-limit refusal");
    }
    guest->cancel(); host->cancel();
    std::filesystem::remove_all(directory);
}
}

void capacity_does_not_create_players() {
    playable_station_candidates();
    stage = "three owners on a two-row loaded map";
    auto initial = setup();
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map; selected.match = initial.skirmish->match;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 1, true, {}, 0}, {2, "Empire", 2, true, {}, 1}};
    eawr::skirmish::SetupMap map; map.path = *selected.map;
    map.metadata.capacity = 2; map.metadata.new_markers = true; map.metadata.start_positions.emplace(3);
    map.teams = {{1, {"Rebel"}, 1}, {2, {"Empire"}, 1}};
    auto host = make_match(); host->configure_seats({1, 2, 3});
    host->configure_lobby("H_host", 0, {map}, [initial](const auto&) {
        return eawr::core::Result<tactical::TacticalSetup>::success(initial);
    });
    host->host(0); host->pump_setup(selected);
    expect(host->lobby_state().has_value(), "transport capacity need not be filled by the map's players");
    const auto decoded = require(viewer::decode_lan_lobby_game(host->lobby_state()->snapshot));
    expect(decoded.slots->size() == 1 && decoded.open_slots == std::vector<std::uint32_t>{2},
        "the vacant human row stays Open and transport capacity creates no extra AI player");
    host->cancel();
}

void nine_seat_staging(const std::vector<tactical::PlayerId>& owners) {
    stage = "nine-seat loaded-map production staging";
    const auto rows = std::max(3U, *std::max_element(owners.begin(), owners.end()));
    auto initial = human_setup(rows);
    const std::vector<std::string> factions{"H_mod_A", "H_mod_B", "H_mod_C"};
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map; selected.match = initial.skirmish->match; selected.seed = initial.seed;
    selected.slots.emplace();
    eawr::skirmish::SetupMap map; map.path = *selected.map;
    map.metadata.capacity = rows; map.metadata.new_markers = true; map.metadata.start_positions.emplace(rows + 1);
    initial.departure_policy.emplace(); initial.queue_identities = true;
    for (unsigned row = 0; row < rows; ++row) {
        const bool human = std::find(owners.begin(), owners.end(), row + 1) != owners.end();
        const auto& faction = factions[row % factions.size()];
        selected.slots->push_back({row + 1, faction, row + 1, human, {}, row});
        map.teams.push_back({row + 1, {faction}, 1});
        initial.players[row].faction_id = eawr::skirmish::faction_id(faction);
        initial.players[row].team_id = row + 1;
        initial.skirmish->slots[row].human = human;
        if (human) initial.departure_policy->humans.push_back(row + 1);
    }
    const viewer::LanLobbyBuilder builder = [initial](const auto&) {
        return eawr::core::Result<tactical::TacticalSetup>::success(initial);
    };
    std::vector<std::shared_ptr<viewer::LanMatch>> matches;
    for (unsigned peer = 0; peer < owners.size(); ++peer) {
        auto match = make_match(); match->configure_factions(factions); match->configure_seats(owners);
        match->configure_lobby("H_guest_" + std::to_string(peer), peer % 3, {map}, builder);
        matches.push_back(std::move(match));
    }
    auto& host = *matches.front(); host.host(0); host.pump_setup(selected);
    for (unsigned peer = 1; peer < matches.size(); ++peer)
        matches[peer]->join("127.0.0.1:" + std::to_string(host.view().port));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto pump = [&] { for (auto& match : matches) match->pump_setup(selected); };
    std::string milestone = "admission and identity";
    const auto wait = [&](const auto& predicate) {
        stage = "production staging (" + std::to_string(owners.size()) + " seats): " + milestone;
        while (!predicate()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                for (std::size_t peer = 0; peer < matches.size(); ++peer) {
                    const auto view = matches[peer]->view(); const auto state = matches[peer]->lobby_state();
                    std::cerr << "peer " << peer << " phase=" << static_cast<int>(view.phase) << " code=" << view.diagnostic_code;
                    if (state) {
                        std::cerr << " revision=" << state->snapshot.revision << " seats=" << state->snapshot.seats.size()
                            << " identity_pending=" << state->identity_pending << " preparing=" << state->preparing << " ready=" << state->local_ready;
                        for (const auto& seat : state->snapshot.seats) std::cerr << " [" << seat.peer << ':' << seat.selection.name << ':' << seat.selection.slot << ':' << seat.selection.colour << ']';
                        if (state->notice) std::cerr << " notice=" << static_cast<int>(state->notice->reason) << ':' << state->notice->message;
                    }
                    std::cerr << '\n';
                }
                expect(false, "nine-seat staging deadline");
            }
            pump(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    wait([&] { return host.lobby_state() && host.lobby_state()->snapshot.seats.size() == owners.size()
        && std::all_of(matches.begin(), matches.end(), [&](const auto& match) {
            return match->lobby_state() && match->lobby_state()->snapshot == host.lobby_state()->snapshot
                && !match->lobby_state()->identity_pending;
        }); });
    expect(host.lobby_state()->snapshot.capacity == owners.size(), "production staging preserves requested command capacity");
    const auto admitted_state = host.lobby_state();
    std::multiset<tactical::PlayerId> admitted;
    for (const auto& seat : admitted_state->snapshot.seats) admitted.insert(seat.player);
    expect(admitted == std::multiset<tactical::PlayerId>(owners.begin(), owners.end()), "loaded owner assignments survive admission");
    if (std::find(owners.begin(), owners.end(), 3U) == owners.end()) {
        const auto before = host.lobby_state()->snapshot;
        auto& guest = *matches.back();
        auto choice = std::find_if(before.seats.begin(), before.seats.end(), [&](const auto& seat) { return seat.peer == guest.view().seat; })->selection;
        choice.slot = 3;
        expect(!guest.lobby_select(choice), "a guest cannot take an AI row until the host opens it");
        expect(host.lobby_state()->snapshot == before, "host refuses guest takeover of an unplanned AI row without a revision change");
    }
    for (auto& match : matches) expect(match->lobby_ready(true), "all command seats explicitly ready");
    milestone = "all controllers ready";
    wait([&] { return host.view().start_enabled; });
    auto invalid = selected; invalid.slots->push_back({rows + 1, "H_mod_A", 1, true, {}, 0});
    expect(!host.lobby_game(invalid), "loaded map capacity refuses an extra owner row");
    expect(host.view().start_enabled, "refused map edit preserves readiness");
    host.start(selected);
    milestone = "Start announcement";
    wait([&] { return std::all_of(matches.begin(), matches.end(), [](const auto& match) {
        return match->lobby_state()->snapshot.phase == net::LobbyPhase::starting;
    }); });
    expect(host.lobby_kick(matches.back()->view().seat), "host can kick a seat during nine-seat Start");
    milestone = "Start cancellation";
    wait([&] { return host.lobby_state()->snapshot.phase == net::LobbyPhase::staging && !host.view().start_enabled; });
    expect(host.lobby_state()->snapshot.seats.size() == owners.size() - 1 && !host.view().start_enabled,
        "Start cancellation removes one controller and clears readiness");
    for (auto& match : matches) match->cancel();
}

// SHF-04: a refusal over the game data names the launcher's choice for mixed editions; a build refusal does not.
// #8944: a player leaves in the moment another one arrives. The host hears both in one pass: the arrival must be seated, the
// departure is an ordinary vacancy and nobody gets an error. `held` host passes run between the arrival's dial and the departure.
void arrival_during_a_departure() {
    stage = "one guest arrives while another leaves";
    constexpr unsigned rows = 4;
    auto initial = human_setup(rows);
    const std::vector<std::string> factions{"H_mod_A", "H_mod_B", "H_mod_C"};
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map; selected.match = initial.skirmish->match; selected.seed = initial.seed;
    selected.slots.emplace();
    eawr::skirmish::SetupMap map; map.path = *selected.map;
    map.metadata.capacity = rows; map.metadata.new_markers = true; map.metadata.start_positions.emplace(rows + 1);
    for (unsigned row = 0; row < rows; ++row) {
        const auto& faction = factions[row % factions.size()];
        selected.slots->push_back({row + 1, faction, row + 1, true, {}, row});
        map.teams.push_back({row + 1, {faction}, 1});
    }
    const viewer::LanLobbyBuilder builder = [initial](const auto&) {
        return eawr::core::Result<tactical::TacticalSetup>::success(initial);
    };
    const auto make = [&](const std::string& name, const unsigned colour) {
        auto match = make_match(); match->configure_factions(factions); match->configure_seats({1, 2, 3, 4}); match->configure_staging_capacity(true);
        match->configure_lobby(name, colour, {map}, builder);
        return match;
    };
    auto host = make("Host", 0); host->host(0); host->pump_setup(selected);
    const auto address = "127.0.0.1:" + std::to_string(host->view().port);
    std::vector<std::shared_ptr<viewer::LanMatch>> guests{make("Guest", 1), make("Guest", 2)};
    for (auto& guest : guests) guest->join(address);
    const auto pump_guests = [&] { for (auto& guest : guests) guest->pump_setup(selected); };
    const auto settled = [&](const std::string& what) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!(host->lobby_state() && host->lobby_state()->snapshot.seats.size() == guests.size() + 1
            && std::all_of(guests.begin(), guests.end(), [&](const auto& guest) {
                return guest->lobby_state() && guest->lobby_state()->snapshot == host->lobby_state()->snapshot; }))) {
            const auto state = host->lobby_state();
            const std::string notice = state && state->notice ? state->notice->message : std::string("none");
            expect(host->view().phase != viewer::LanPhase::ended, what + ": the host keeps its room, notice: " + notice);
            for (const auto& guest : guests) expect(guest->view().phase != viewer::LanPhase::ended,
                what + ": no guest who stays or arrives is sent away (" + guest->view().diagnostic_code + "), notice: " + notice);
            expect(std::chrono::steady_clock::now() < deadline, what + ": every player is seated, notice: " + notice);
            host->pump_setup(selected); pump_guests(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto state = host->lobby_state();
        expect(!state->notice, what + ": the host sees no error (" + (state->notice ? state->notice->message : std::string{}) + ")");
    };
    settled("two guests join");
    for (unsigned held = 0; held < 24; ++held) {
        const auto label = "departure " + std::to_string(held) + " passes after the arrival's dial";
        guests.push_back(make("Guest", 3)); guests.back()->join(address);
        for (unsigned pass = 0; pass < held; ++pass) {
            host->pump_setup(selected); pump_guests(); std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        guests.front()->cancel(); guests.erase(guests.begin());
        for (unsigned pass = 0; pass < 20; ++pass) { pump_guests(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        settled(label);
    }
    for (auto& guest : guests) guest->cancel();
    host->cancel();
}

void edition_hint_contract() {
    expect(viewer::lan_identity_names_game_data("match identity mismatch: ai-data"), "an ai-data refusal is over the game data");
    expect(viewer::lan_identity_names_game_data("match identity mismatch: content"), "a content refusal is over the game data");
    expect(!viewer::lan_identity_names_game_data("match identity mismatch: build"), "a build refusal is not over the game data");
    expect(!viewer::lan_identity_names_game_data("connection closed"), "other failures are not identity refusals");
    viewer::LanView view;
    view.phase = viewer::LanPhase::ended;
    view.reason = viewer::LanReason::identity;
    expect(viewer::lan_message(view) == "The map, game files or match settings do not match.", "without the hint the sentence stays");
    view.edition_hint = true;
    const auto hinted = viewer::lan_message(view);
    expect(hinted.starts_with("The map, game files or match settings do not match. ")
        && hinted.find("\"Play with disc and GOG players\" in Revised Launcher") != std::string::npos,
        "with the hint the message names the launcher's choice");
}

void editable_staging_team_rules() {
    stage = "editable team and faction staging";
    const auto initial = setup();
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map; selected.match = initial.skirmish->match;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 0, true, {}, 0}, {2, "Empire", 1, true, {}, 1}};
    eawr::skirmish::SetupMap map; map.path = *selected.map; map.metadata.capacity = 2;
    map.metadata.new_markers = true; map.metadata.start_positions.emplace(2);
    map.teams = {{0, {"Rebel", "Empire"}, 1}, {1, {"Rebel", "Empire"}, 1}};
    auto structural = *selected.slots;
    structural[1].slot = structural[0].slot;
    expect(!eawr::skirmish::validate_setup_slots(structural, map.metadata, false, false), "editable staging still refuses duplicate rows");
    structural = *selected.slots; structural[1].team = 2;
    expect(!eawr::skirmish::validate_setup_slots(structural, map.metadata, false, false), "editable staging still requires an authored team");
    const viewer::LanLobbyBuilder builder = [initial](const auto&) { return eawr::core::Result<tactical::TacticalSetup>::success(initial); };
    auto host = make_match(), join = make_match();
    std::vector<std::string> host_log, join_log;
    host->set_diagnostic_logger([&](std::string_view line) { host_log.emplace_back(line); });
    join->set_diagnostic_logger([&](std::string_view line) { join_log.emplace_back(line); });
    const auto logged = [](const std::vector<std::string>& log, net::LobbyReason reason, std::string_view text) {
        return std::count_if(log.begin(), log.end(), [&](const auto& line) {
            return line.find("event=lobby-refused") != std::string::npos && line.find("reason=" + net::lobby_diagnostic(reason, "").code) != std::string::npos
                && line.find(text) != std::string::npos;
        });
    };
    host->configure_lobby("Host", 0, {map}, builder); join->configure_lobby("Guest", 3, {map}, builder);
    join->set_lobby_autofire(false);
    host->host(0); host->pump_setup(selected);
    join->join("127.0.0.1:" + std::to_string(host->view().port));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    const auto wait = [&](const auto& predicate) {
        while (true) {
            host->pump_setup(selected); join->pump_setup({});
            if (predicate()) return;
            expect(std::chrono::steady_clock::now() < deadline, "editable staging deadline");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    // AB-45: pump the guest twice before the host can acknowledge its name and colour.
    wait([&] { return join->lobby_state() && join->lobby_state()->snapshot.seats.size() == 2; });
    expect(join->lobby_state()->identity_pending && !join->lobby_state()->ready_enabled, "admission choices are still pending");
    join->pump_setup({});
    // The ordered chat line marks receipt of all preceding selections, before any identity retry.
    expect(join->lobby_chat("choices sent"), "guest marks the end of its first choices");
    wait([&] { return !host->lobby_state()->chat.empty() && host->lobby_state()->chat.back().text == "choices sent"; });
    const auto accepted = host->lobby_state()->snapshot.seats.back().selection;
    expect(accepted.name == "Guest" && accepted.colour == 3 && !accepted.autofire,
        "the guest's name, available colour and manual preference arrive together");
    wait([&] { return join->lobby_state()->snapshot == host->lobby_state()->snapshot && !join->lobby_state()->identity_pending; });
    join->set_lobby_autofire(true);
    expect(join->lobby_state()->identity_pending && !join->lobby_state()->ready_enabled,
        "a pending preference alone keeps Ready disabled");
    join->set_lobby_autofire(false);
    auto edited = require(viewer::decode_lan_lobby_game(host->lobby_state()->snapshot));
    // An Open row takes the loaded team's default on admission. Author the
    // mixed-faction case explicitly rather than relying on a vacant row's old choice.
    edited.slots->at(1).faction = "Empire";
    edited.slots->at(1).team = 0;
    expect(host->lobby_game(edited), "host can publish mixed-faction teammates");
    wait([&] { return join->lobby_state()->snapshot == host->lobby_state()->snapshot; });
    expect(!host->lobby_state()->notice && !join->lobby_state()->notice, "team edit emits no lobby error");
    {   // #4041: a row holding a human cannot be retyped (dropped to AI/Closed/Open); the refusal names its reason.
        const auto guest_slot = join->lobby_state()->snapshot.seats.back().selection.slot;
        auto retyped = edited;
        retyped.slots->erase(std::remove_if(retyped.slots->begin(), retyped.slots->end(), [&](const auto& row) { return row.slot == guest_slot; }), retyped.slots->end());
        const auto before = host->lobby_state()->snapshot;
        expect(!host->lobby_game(retyped), "host cannot retype a row holding a human");
        expect(host->lobby_state()->notice && host->lobby_state()->notice->reason == net::LobbyReason::invalid_choice
            && host->lobby_state()->notice->message.find("held by a human") != std::string::npos, "retype refusal names its reason");
        expect(host->lobby_state()->snapshot == before, "refused retype leaves the lobby unchanged");
        expect(!host->lobby_game(retyped) && logged(host_log, net::LobbyReason::invalid_choice, "held by a human") == 1,
            "#7533 a refusal shown in the lobby is in the log with its code and text, once per room revision");
        // The host's own row is held by a human too.
        auto host_retyped = edited;
        host_retyped.slots->erase(std::remove_if(host_retyped.slots->begin(), host_retyped.slots->end(), [&](const auto& row) { return row.slot == host->lobby_state()->snapshot.seats.front().selection.slot; }), host_retyped.slots->end());
        expect(!host->lobby_game(host_retyped), "host cannot retype its own row");
        expect(host->lobby_state()->snapshot == before, "refused host-row retype leaves the lobby unchanged");
        // Joiner side stays identical after the refusals, and a publish keeping every human row is still accepted.
        wait([&] { return join->lobby_state()->snapshot == before; });
        expect(host->lobby_game(edited), "a publish keeping every human row is accepted after a refusal");
        wait([&] { return join->lobby_state()->snapshot == host->lobby_state()->snapshot; });
    }
    for (const auto& match : {host, join}) {
        const auto state = match->lobby_state();
        expect(!state->ready_enabled && !state->start_enabled
            && state->ready_reason == "Players sharing a team must choose the same faction.", "invalid teams disable Ready and Start with a stable reason");
        expect(!match->lobby_ready(true) && !match->lobby_state()->local_ready, "illegal staging cannot Ready");
    }
    auto choice = join->lobby_state()->snapshot.seats.back().selection; choice.faction = "Rebel";
    expect(join->lobby_select(choice), "remote faction correction is allowed while setup remains one team");
    wait([&] { return host->lobby_state()->snapshot.seats.back().selection.faction == "Rebel"
        && join->lobby_state()->snapshot == host->lobby_state()->snapshot; });
    expect(host->lobby_state()->ready_reason == "Choose at least two different teams."
        && !host->lobby_state()->ready_enabled, "one-team intermediate edit stays visible with its own Ready reason");
    choice.team = 1;
    expect(join->lobby_select(choice), "remote team correction is accepted");
    wait([&] { return host->lobby_state()->snapshot.seats.back().selection.team == 1
        && join->lobby_state()->snapshot == host->lobby_state()->snapshot; });
    expect(host->lobby_state()->ready_reason.empty() && join->lobby_state()->ready_reason.empty()
        && host->lobby_state()->ready_enabled && join->lobby_state()->ready_enabled, "corrected setup clears reason and enables Ready");
    expect(host->lobby_ready(true) && join->lobby_ready(true), "both players Ready after correcting teams");
    wait([&] { return host->lobby_state()->start_enabled; });
    expect(host->lobby_kick(1), "the host removes the guest");
    wait([&] { return join->view().phase == viewer::LanPhase::ended; });
    expect(logged(join_log, net::LobbyReason::kicked, "message=") == 1, "#7533 a notice sent by the room is in the guest's log too");
    host->cancel(); join->cancel();
    host->set_diagnostic_logger({}); join->set_diagnostic_logger({});

    eawr::core::Diagnostic refusal; refusal.code = "EAWR-GC-TEST"; refusal.message = "provider absent in C:\\Users\\someone\\ai.xml: selected players";
    expect(viewer::lobby_refusal_log_detail(refusal) == "message=\"provider absent in <path> selected players\"", "#7533 a campaign refusal is logged without paths");
    refusal.code = "EAWR-NET-0206"; refusal.message = "cannot listen on 192.0.2.7:4000";
    expect(viewer::lobby_refusal_log_detail(refusal).empty(), "#7533 a socket error may name an address: its code is enough");
}

// A skirmish Ready once prepared the whole match setup before it was sent, so the host saw it seconds late. Ready now
// goes out at once; the prepare runs on a worker and gates Start; a failed prepare withdraws the Ready with its reason.
void ready_reaches_host_before_prepare() {
    stage = "ready latency with a slow prepare";
    const auto initial = setup();
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map; selected.match = initial.skirmish->match;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 0, true, {}, 0}, {2, "Empire", 1, true, {}, 1}};
    eawr::skirmish::SetupMap map; map.path = *selected.map; map.metadata.capacity = 2;
    map.metadata.new_markers = true; map.metadata.start_positions.emplace(2);
    map.teams = {{0, {"Rebel", "Empire"}, 1}, {1, {"Rebel", "Empire"}, 1}};
    static constexpr auto ready_bound = std::chrono::milliseconds(300); // loopback: one request, one snapshot, plus pump slack
    struct Prepare { std::chrono::milliseconds time{}; std::atomic<int> finished{}; std::atomic<bool> fail{}; };
    const auto host_prepare = std::make_shared<Prepare>(), guest_prepare = std::make_shared<Prepare>();
    // The guest's prepare outlasts the host's, so the host publishes Start while the guest still prepares.
    host_prepare->time = std::chrono::milliseconds(1000); guest_prepare->time = std::chrono::milliseconds(2500);
    const auto slow = [&initial](std::shared_ptr<Prepare> prepare) -> viewer::LanLobbyBuilder {
        return [initial, prepare](const auto&) {
            std::this_thread::sleep_for(prepare->time);
            const bool fail = prepare->fail.load();
            ++prepare->finished;
            if (!fail) return eawr::core::Result<tactical::TacticalSetup>::success(initial);
            eawr::core::Diagnostic failure; failure.code = "EAWR-TEST-0003"; failure.message = "test unit table is missing";
            return eawr::core::Result<tactical::TacticalSetup>::failure(std::move(failure));
        };
    };
    auto host = make_match(), join = make_match();
    host->configure_lobby("Host", 0, {map}, slow(host_prepare)); join->configure_lobby("Guest", 1, {map}, slow(guest_prepare));
    host->host(0); host->pump_setup(selected);
    join->join("127.0.0.1:" + std::to_string(host->view().port));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    std::string_view step = "admission";
    const auto wait = [&](const auto& predicate) {
        while (true) {
            host->pump_setup(selected); join->pump_setup({});
            if (predicate()) return;
            expect(std::chrono::steady_clock::now() < deadline, "ready latency deadline: " + std::string(step));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto guest_ready_at_host = [&] {
        const auto state = host->lobby_state();
        return state && state->snapshot.seats.size() == 2 && state->snapshot.seats.back().ready;
    };
    wait([&] { return host->lobby_state() && host->lobby_state()->snapshot.seats.size() == 2
        && join->lobby_state() && join->lobby_state()->snapshot == host->lobby_state()->snapshot
        && !join->lobby_state()->identity_pending && join->lobby_state()->ready_enabled; });

    // 1. A prepare that fails: the host still sees Ready within the bound, then sees it withdrawn with a named reason.
    guest_prepare->fail = true;
    auto clicked = std::chrono::steady_clock::now();
    expect(join->lobby_ready(true), "guest Ready is accepted while its setup prepares");
    step = "ready before a failing prepare";
    wait(guest_ready_at_host);
    auto latency = std::chrono::steady_clock::now() - clicked;
    expect(latency < ready_bound && guest_prepare->finished == 0, "the host sees the guest's Ready before its prepare ends ("
        + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(latency).count()) + " ms)");
    step = "failed prepare withdraws Ready";
    wait([&] { return guest_prepare->finished == 1 && !guest_ready_at_host() && !join->lobby_state()->local_ready; });
    expect(join->lobby_state()->notice && join->lobby_state()->notice->reason == net::LobbyReason::setup_failed
        && join->lobby_state()->notice->message.find("Could not prepare the match setup: test unit table is missing") != std::string::npos,
        "a failed prepare names its reason to the player whose Ready it withdrew");

    // 2. Ready again (it retries the prepare); Start waits until the guest's prepare is done.
    guest_prepare->fail = false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2001)); // a fresh room request window
    step = "ready enabled again";
    wait([&] { return join->lobby_state()->ready_enabled; });
    clicked = std::chrono::steady_clock::now();
    expect(join->lobby_ready(true) && host->lobby_ready(true), "both players Ready");
    step = "ready with a passing prepare";
    wait(guest_ready_at_host);
    latency = std::chrono::steady_clock::now() - clicked;
    expect(latency < ready_bound && guest_prepare->finished == 1, "a retried Ready also reaches the host at once ("
        + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(latency).count()) + " ms)");
    step = "start enabled";
    wait([&] { return host->lobby_state()->start_enabled; });
    expect(host_prepare->finished == 0, "Start is enabled while the host's own setup still prepares");
    host->start(selected);
    step = "host publishes Start";
    wait([&] { return host->lobby_state()->snapshot.phase == net::LobbyPhase::starting; });
    expect(host_prepare->finished == 1 && guest_prepare->finished == 1, "the host's Start waited for its own prepare, not for the guest's");
    step = "guest handover";
    std::optional<eawr::skirmish::FixtureOptions> handover;
    wait([&] { handover = join->take_start(); return handover.has_value(); });
    expect(guest_prepare->finished == 2 && host_prepare->finished == 1, "Start hands over only after every seat finished its prepare");
    host->cancel(); join->cancel();
}

// #7527: a guest leaves while its setup still prepares and joins again. The old prepare then fails: the new room shows no error
// and keeps the guest's Ready, whose own prepare runs next.
void left_room_prepare_failure_is_silent() {
    stage = "failed prepare of a left room";
    const auto initial = setup();
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map; selected.match = initial.skirmish->match;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 0, true, {}, 0}, {2, "Empire", 1, true, {}, 1}};
    eawr::skirmish::SetupMap map; map.path = *selected.map; map.metadata.capacity = 2;
    map.metadata.new_markers = true; map.metadata.start_positions.emplace(2);
    map.teams = {{0, {"Rebel", "Empire"}, 1}, {1, {"Rebel", "Empire"}, 1}};
    const viewer::LanLobbyBuilder builder = [initial](const auto&) { return eawr::core::Result<tactical::TacticalSetup>::success(initial); };
    // Only the first prepare waits and fails.
    std::promise<void> release;
    const auto calls = std::make_shared<std::atomic<int>>(0), finished = std::make_shared<std::atomic<int>>(0);
    const viewer::LanLobbyBuilder held = [initial, calls, finished, gate = release.get_future().share()](const auto&) {
        const bool first = calls->fetch_add(1) == 0;
        if (first) gate.wait();
        ++*finished;
        if (!first) return eawr::core::Result<tactical::TacticalSetup>::success(initial);
        eawr::core::Diagnostic failure; failure.code = "EAWR-TEST-0004"; failure.message = "the left room's table is missing";
        return eawr::core::Result<tactical::TacticalSetup>::failure(std::move(failure));
    };
    auto host = make_match(), join = make_match();
    host->configure_lobby("Host", 0, {map}, builder); join->configure_lobby("Guest", 1, {map}, held);
    // Released before the matches and their workers go, also when an expectation throws.
    struct Release { std::promise<void>& gate; bool done{}; void now() { if (!std::exchange(done, true)) gate.set_value(); } ~Release() { now(); } } let_go{release};
    host->host(0); host->pump_setup(selected);
    const auto endpoint = "127.0.0.1:" + std::to_string(host->view().port);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    std::string_view step = "first room";
    const auto wait = [&](const auto& predicate) {
        while (true) {
            host->pump_setup(selected); join->pump_setup({});
            if (predicate()) return;
            expect(std::chrono::steady_clock::now() < deadline, "left room prepare deadline: " + std::string(step));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto joined = [&] {
        return host->lobby_state() && host->lobby_state()->snapshot.seats.size() == 2 && join->lobby_state()
            && join->lobby_state()->snapshot == host->lobby_state()->snapshot && !join->lobby_state()->identity_pending && join->lobby_state()->ready_enabled;
    };
    join->join(endpoint); wait(joined);
    expect(join->lobby_ready(true), "the guest accepts and its setup starts to prepare");
    step = "first prepare runs"; wait([&] { return calls->load() == 1; });
    join->lobby_leave(); join->cancel();
    step = "seat freed"; wait([&] { return host->lobby_state()->snapshot.seats.size() == 1; });
    step = "second room"; join->join(endpoint); wait(joined);
    expect(join->lobby_ready(true), "the guest accepts in the second room while the old prepare still runs");
    step = "ready in the second room"; wait([&] { return host->lobby_state()->snapshot.seats.back().ready; });
    expect(calls->load() == 1, "the builder is not run twice at once");
    let_go.now();
    step = "second prepare"; wait([&] { return finished->load() == 2 && !join->lobby_state()->preparing; });
    for (unsigned i = 0; i < 20; ++i) wait([] { return true; });
    expect(!join->lobby_state()->notice, "the left room's failure is not shown in the next room");
    expect(join->lobby_state()->local_ready && host->lobby_state()->snapshot.seats.back().ready, "the left room's failure does not withdraw the new Ready");
    join->cancel(); host->cancel();
}

// #4041: three peers stage through the real lobby, the host picks the advanced options, and every peer's
// Start hands over the same match, which the production builder turns into the same applied match policy.
void advanced_options_three_peers() {
    stage = "advanced options on three peers";
    const std::vector<std::string> factions{"Parity_A", "Parity_B", "Parity_C"};
    const std::vector<tactical::PlayerId> owners{1, 2, 3};
    auto initial = human_setup(3);
    eawr::skirmish::FixtureOptions plain;
    plain.map = initial.skirmish->map; plain.match = initial.skirmish->match; plain.seed = initial.seed;
    // The synthetic map has no station markers and no unit tables, so starting units and the base stay off.
    plain.match->allow_heroes = plain.match->allow_superweapons = true;
    plain.match->pre_built_base = plain.match->free_starting_units = false;
    plain.slots.emplace();
    eawr::skirmish::SetupMap map; map.path = *plain.map;
    map.metadata.capacity = 3; map.metadata.new_markers = true; map.metadata.start_positions.emplace(4);
    for (unsigned row = 0; row < 3; ++row) {
        plain.slots->push_back({row + 1, factions[row], row, true, {}, row});
        map.teams.push_back({row, {factions[row]}, 1});
    }
    auto chosen = plain;
    chosen.match->allow_heroes = false; chosen.match->allow_superweapons = false;
    // The production chain: lobby options -> Fixture -> skirmish::build_start -> lan_recording_setup.
    const viewer::LanLobbyBuilder builder = [factions](const eawr::skirmish::FixtureOptions& options) {
        eawr::units::UnitTables tables;
        eawr::skirmish::Fixture fixture;
        fixture.map = *options.map; fixture.map_sha256 = std::string(64, 'a'); fixture.seed = options.seed.value_or(0);
        fixture.match = options.match; fixture.slots = *options.slots;
        eawr::skirmish::StartInputs inputs; inputs.map = fixture.map; inputs.map_sha256 = fixture.map_sha256;
        inputs.tables = &tables; inputs.lobby_colours.resize(9);
        for (unsigned team = 0; team < factions.size(); ++team) {
            eawr::skirmish::StartFaction faction; faction.name = factions[team]; faction.playable = true;
            inputs.factions.push_back(std::move(faction));
            eawr::skirmish::MapPlacement marker; marker.record = team;
            marker.type = "Team_0" + std::to_string(team) + "_Spawn_Point_Marker";
            marker.marker = true; marker.position = sim::math::Vec3{}; marker.orientation_degrees = sim::math::Vec3{};
            inputs.placements.push_back(std::move(marker));
        }
        auto start = eawr::skirmish::build_start(fixture, inputs);
        if (!start) return eawr::core::Result<tactical::TacticalSetup>::failure(start.error());
        return eawr::core::Result<tactical::TacticalSetup>::success(viewer::lan_recording_setup(fixture, start.value()));
    };
    const auto plain_policy = require(builder(plain)).match_policy;
    expect(plain_policy && plain_policy->allow_heroes && plain_policy->allow_superweapons, "the production builder keeps the enabled options");
    const auto chosen_setup = require(builder(chosen));
    expect(chosen_setup.match_policy && !chosen_setup.match_policy->allow_heroes && !chosen_setup.match_policy->allow_superweapons,
        "the production builder applies the disabled heroes and super weapons");
    expect(require(net::encode_skirmish_setup(chosen_setup)) != require(net::encode_skirmish_setup(require(builder(plain)))),
        "the setup bytes cover the advanced options");
    std::vector<std::shared_ptr<viewer::LanMatch>> matches;
    for (unsigned peer = 0; peer < 3; ++peer) {
        auto match = make_match(); match->configure_factions(factions); match->configure_seats(owners);
        match->configure_lobby("Adv_" + std::to_string(peer), peer, {map}, builder);
        matches.push_back(std::move(match));
    }
    auto& host = *matches.front(); host.host(0);
    const eawr::skirmish::FixtureOptions* current = &plain;
    host.pump_setup(*current);
    for (unsigned peer = 1; peer < 3; ++peer) matches[peer]->join("127.0.0.1:" + std::to_string(host.view().port));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto wait = [&](const auto& predicate) {
        while (true) {
            for (auto& match : matches) match->pump_setup(*current);
            if (predicate()) return;
            expect(std::chrono::steady_clock::now() < deadline, "advanced options staging deadline");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto synced = [&] {
        return std::all_of(matches.begin(), matches.end(), [&](const auto& match) {
            return match->lobby_state() && match->lobby_state()->snapshot == host.lobby_state()->snapshot && !match->lobby_state()->identity_pending;
        });
    };
    wait([&] { return host.lobby_state() && host.lobby_state()->snapshot.seats.size() == 3 && synced(); });
    const auto game_before = host.lobby_state()->snapshot.game;
    expect(!matches[1]->lobby_game(chosen) && !matches[2]->lobby_game(chosen), "a guest cannot publish advanced options");
    wait([&] { return synced(); });
    expect(host.lobby_state()->snapshot.game == game_before, "a refused guest edit leaves the room's game blob unchanged");
    current = &chosen;
    expect(host.lobby_game(chosen), "the host publishes the advanced options");
    wait([&] { return synced() && host.lobby_state()->snapshot.game != game_before; });
    for (const auto& match : matches) {
        const auto offered = match->offered_setup();
        expect(offered && offered->match && !offered->match->allow_heroes && !offered->match->allow_superweapons,
            "every peer sees the host's options before Ready");
    }
    for (auto& match : matches) expect(match->lobby_ready(true), "each peer readies the revision that carries the options");
    wait([&] { return host.view().start_enabled; });
    host.start(chosen);
    wait([&] { return std::all_of(matches.begin(), matches.end(), [](const auto& match) {
        return match->lobby_state()->snapshot.phase == net::LobbyPhase::starting;
    }); });
    std::vector<std::vector<std::uint8_t>> bytes;
    for (const auto& start : take_starts(matches, wait)) {
        expect(start.match && !start.match->allow_heroes && !start.match->allow_superweapons,
            "each peer's Start hands over the host's advanced options");
        const auto setup = require(builder(start));
        expect(setup.match_policy && !setup.match_policy->allow_heroes && !setup.match_policy->allow_superweapons,
            "each peer's started match applies the options");
        bytes.push_back(require(net::encode_skirmish_setup(setup)));
    }
    expect(bytes[0] == bytes[1] && bytes[1] == bytes[2], "all three peers start from identical setup bytes");
    for (auto& match : matches) match->cancel();
}

// DC-7 #8374: the host's ONE "cheats permitted" flag in the agreed skirmish setup. Off by default; only the host sets it;
// every peer sees it before Ready; it becomes the battle's debug permission (replay header tag 21) on every peer; a
// change after Start is refused. Off: a debug command is refused on every peer with no state change. On: it applies
// identically on every peer.
void cheats_flag_two_peers() {
    stage = "cheats permitted flag on two peers";
    const std::vector<std::string> factions{"Parity_A", "Parity_B"};
    const std::vector<tactical::PlayerId> owners{1, 2};
    auto initial = human_setup(2);
    eawr::skirmish::FixtureOptions plain;
    plain.map = initial.skirmish->map; plain.match = initial.skirmish->match; plain.seed = initial.seed;
    plain.match->allow_heroes = plain.match->allow_superweapons = true;
    plain.match->pre_built_base = plain.match->free_starting_units = false;
    plain.slots.emplace();
    eawr::skirmish::SetupMap map; map.path = *plain.map;
    map.metadata.capacity = 2; map.metadata.new_markers = true; map.metadata.start_positions.emplace(4);
    for (unsigned row = 0; row < 2; ++row) {
        plain.slots->push_back({row + 1, factions[row], row, true, {}, row});
        map.teams.push_back({row, {factions[row]}, 1});
    }
    expect(!plain.cheats_permitted, "a new skirmish room starts with cheats off");
    auto cheats = plain; cheats.cheats_permitted = true;
    // The production chain: lobby options -> Fixture (fixture_from_options copies the flag) -> build_start -> lan_recording_setup.
    const viewer::LanLobbyBuilder builder = [factions](const eawr::skirmish::FixtureOptions& options) {
        eawr::units::UnitTables tables;
        eawr::skirmish::Fixture fixture;
        fixture.map = *options.map; fixture.map_sha256 = std::string(64, 'a'); fixture.seed = options.seed.value_or(0);
        fixture.match = options.match; fixture.slots = *options.slots; fixture.cheats_permitted = options.cheats_permitted;
        eawr::skirmish::StartInputs inputs; inputs.map = fixture.map; inputs.map_sha256 = fixture.map_sha256;
        inputs.tables = &tables; inputs.lobby_colours.resize(9);
        for (unsigned team = 0; team < factions.size(); ++team) {
            eawr::skirmish::StartFaction faction; faction.name = factions[team]; faction.playable = true;
            inputs.factions.push_back(std::move(faction));
            eawr::skirmish::MapPlacement marker; marker.record = team;
            marker.type = "Team_0" + std::to_string(team) + "_Spawn_Point_Marker";
            marker.marker = true; marker.position = sim::math::Vec3{}; marker.orientation_degrees = sim::math::Vec3{};
            inputs.placements.push_back(std::move(marker));
        }
        auto start = eawr::skirmish::build_start(fixture, inputs);
        if (!start) return eawr::core::Result<tactical::TacticalSetup>::failure(start.error());
        return eawr::core::Result<tactical::TacticalSetup>::success(viewer::lan_recording_setup(fixture, start.value()));
    };
    // The flag alone moves the agreed setup bytes: tag 21 is present only when it is on.
    const auto plain_bytes = require(net::encode_skirmish_setup(require(builder(plain))));
    const auto cheat_bytes = require(net::encode_skirmish_setup(require(builder(cheats))));
    expect(!require(net::decode_skirmish_setup(plain_bytes)).debug_permitted && require(net::decode_skirmish_setup(cheat_bytes)).debug_permitted,
        "the agreed setup bytes carry the flag as the battle's debug permission");
    expect(plain_bytes != cheat_bytes, "the cheats flag is part of the agreed setup bytes");
    std::vector<std::shared_ptr<viewer::LanMatch>> matches;
    for (unsigned peer = 0; peer < 2; ++peer) {
        auto match = make_match(); match->configure_factions(factions); match->configure_seats(owners);
        match->configure_lobby("Cheat_" + std::to_string(peer), peer, {map}, builder);
        matches.push_back(std::move(match));
    }
    auto& host = *matches.front(); host.host(0);
    const eawr::skirmish::FixtureOptions* current = &plain;
    host.pump_setup(*current);
    matches[1]->join("127.0.0.1:" + std::to_string(host.view().port));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto wait = [&](const auto& predicate) {
        while (true) {
            for (auto& match : matches) match->pump_setup(*current);
            if (predicate()) return;
            expect(std::chrono::steady_clock::now() < deadline, "cheats flag staging deadline");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto synced = [&] {
        return std::all_of(matches.begin(), matches.end(), [&](const auto& match) {
            return match->lobby_state() && match->lobby_state()->snapshot == host.lobby_state()->snapshot && !match->lobby_state()->identity_pending;
        });
    };
    wait([&] { return host.lobby_state() && host.lobby_state()->snapshot.seats.size() == 2 && synced(); });
    // Seats bind to the agreed setup's players in order (the lobby seats carry no player before Start); the same on every peer.
    std::vector<tactical::SeatBinding> bindings;
    for (const auto& player : require(builder(plain)).players) if (player.commandable())
        bindings.push_back({sim::SeatId{static_cast<std::uint32_t>(bindings.size() + 1)}, player.player_id});
    const bool bound = bindings.size() == 2 && std::all_of(bindings.begin(), bindings.end(), [](const auto& b) { return b.player != 0; });
    expect(bound, "both seats are bound to a player");
    if (!bound) { for (auto& match : matches) match->cancel(); return; }
    // Each peer reads the flag from its own copy of the room (the agreed staging options).
    std::vector<eawr::skirmish::FixtureOptions> staged;
    for (const auto& match : matches) {
        const auto decoded = viewer::decode_lan_lobby_game(match->lobby_state()->snapshot);
        expect(decoded && !decoded.value().cheats_permitted, "every peer sees cheats off in a new room");
        if (decoded) staged.push_back(decoded.value());
    }
    if (staged.size() != matches.size()) { for (auto& match : matches) match->cancel(); return; }
    // One debug command on every peer's own agreed setup. Off: refused everywhere, and the tick leaves each peer exactly
    // where a peer that never saw the command is. On: applied everywhere, identically.
    const auto debug_round = [&](const std::vector<std::vector<std::uint8_t>>& per_peer, const bool permitted) {
        static const sim::InlineExecutor executor;
        const sim::SeatCommandKey key{0, bindings.front().seat, 0};
        const net::LocalIntent reveal{{}, tactical::RevealAllPayload{bindings.front().player}, true};
        const net::SeatInput input{key, require(net::encode_tactical_input(key, bindings.front(), reveal))};
        std::vector<std::string> hashes;
        std::size_t peer_index = 0;
        for (const auto& bytes : per_peer) {
            const auto setup = require(net::decode_skirmish_setup(bytes));
            expect(setup.debug_permitted == permitted, "each peer's battle permission is the agreed flag");
            net::TacticalSessionAdapter peer(require(tactical::TacticalSession::create(setup, content())), executor, bindings);
            net::TacticalSessionAdapter untouched(require(tactical::TacticalSession::create(setup, content())), executor, bindings);
            const auto valid = peer.validate(input);
            expect(static_cast<bool>(valid) == permitted, permitted ? "a permitted debug command validates on every peer"
                : "a debug command is refused on every peer while the host keeps cheats off");
            require(peer.install(static_cast<bool>(valid) ? std::vector<net::SeatInput>{input} : std::vector<net::SeatInput>{}));
            require(peer.step());
            require(untouched.install(std::vector<net::SeatInput>{}));
            require(untouched.step());
            expect(peer.simulation().debug_use().count == (permitted ? 1U : 0U), "only a permitted battle records the debug command");
            // DC-7 #8374: the announcement source: the executed debug command, once, the same on every peer.
            const auto uses = peer.simulation().debug_use_records(0);
            expect(uses.size() == (permitted ? 1U : 0U) && (!permitted || (uses[0].ordinal == 0 && uses[0].verb == "reveal"
                && uses[0].player == bindings.front().player)),
                "a permitted battle's executed cheat is one announcement record, none when refused");
            expect(peer.simulation().debug_use_records(1).empty(), "a record already announced is not offered again");
            // DC-7 #8374: this peer's own chat hub announces from the executed record and its result.
            net::MatchChatHub::Options chat_options;
            chat_options.self = static_cast<net::PeerIndex>(peer_index); chat_options.host = 0;
            chat_options.roles.assign(bindings.size(), net::ChatRole::player);
            for (std::size_t seat = 0; seat < bindings.size(); ++seat) chat_options.seats.push_back({"P" + std::to_string(seat), static_cast<std::uint32_t>(seat)});
            net::MatchChatHub hub(chat_options);
            const auto seat_of = [&](const tactical::PlayerId player) -> std::optional<net::PeerIndex> {
                for (std::size_t seat = 0; seat < bindings.size(); ++seat)
                    if (bindings[seat].player == player) return static_cast<net::PeerIndex>(seat);
                return std::nullopt;
            };
            expect(!permitted || uses[0].accepted, "the executed cheat's record carries the tick's own result: applied");
            std::uint64_t cursor = 0;
            cursor = eawr::platform::announce_executed_cheats(hub, uses, seat_of, cursor);
            // The same records offered again (a recovered session) add nothing.
            (void)eawr::platform::announce_executed_cheats(hub, uses, seat_of, 0);
            const auto chat = hub.snapshot();
            expect(chat->lines.size() == (permitted ? 1U : 0U), permitted ? "a permitted battle shows exactly one announcement on every peer"
                : "a refused debug command shows no announcement");
            if (permitted && chat->lines.size() == 1)
                expect(chat->lines[0].cheat && chat->lines[0].system && chat->lines[0].text == "reveal" && chat->lines[0].sender == 0
                    && chat->lines[0].announcement == 1, "the announcement names the issuing seat and the cheat, from the recorded command");
            expect(cursor == (permitted ? 1U : 0U), "the announcement cursor moves past the executed record only");
            ++peer_index;
            if (!permitted) expect(peer.state_hash() == untouched.state_hash(), "a refused debug command changes no state");
            hashes.push_back(peer.state_hash());
        }
        for (const auto& hash : hashes) expect(hash == hashes.front(), "every peer agrees on the state hash");
    };
    std::vector<std::vector<std::uint8_t>> off_bytes;
    for (const auto& options : staged) off_bytes.push_back(require(net::encode_skirmish_setup(require(builder(options)))));
    expect(off_bytes[0] == off_bytes[1], "both peers build identical setup bytes with cheats off");
    debug_round(off_bytes, false);
    const auto game_before = host.lobby_state()->snapshot.game;
    expect(!matches[1]->lobby_game(cheats), "a guest cannot turn cheats on");
    wait([&] { return synced(); });
    expect(host.lobby_state()->snapshot.game == game_before, "a refused guest change leaves the room's flag off");
    current = &cheats;
    expect(host.lobby_game(cheats), "the host turns cheats on in the host settings");
    wait([&] { return synced() && host.lobby_state()->snapshot.game != game_before; });
    for (const auto& match : matches) {
        const auto decoded = viewer::decode_lan_lobby_game(match->lobby_state()->snapshot);
        expect(decoded && decoded.value().cheats_permitted, "every peer sees the host's cheats flag before Ready");
    }
    for (auto& match : matches) expect(match->lobby_ready(true), "each peer readies the revision that carries the flag");
    wait([&] { return host.view().start_enabled; });
    host.start(cheats);
    wait([&] { return std::all_of(matches.begin(), matches.end(), [](const auto& match) {
        return match->lobby_state()->snapshot.phase == net::LobbyPhase::starting;
    }); });
    const auto started_game = host.lobby_state()->snapshot.game;
    expect(!host.lobby_game(plain), "the host cannot change the cheats flag after Start");
    expect(!matches[1]->lobby_game(plain), "a guest cannot change the cheats flag after Start");
    std::vector<std::vector<std::uint8_t>> on_bytes;
    for (const auto& start : take_starts(matches, wait)) {
        expect(start.cheats_permitted, "each peer's Start hands over the host's cheats flag");
        on_bytes.push_back(require(net::encode_skirmish_setup(require(builder(start)))));
    }
    expect(host.lobby_state()->snapshot.game == started_game, "the agreed flag is unchanged after Start");
    expect(on_bytes.size() == 2 && on_bytes[0] == on_bytes[1], "both peers start from identical setup bytes with cheats on");
    if (on_bytes.size() == 2) debug_round(on_bytes, true);
    for (auto& match : matches) match->cancel();
}

void ai_difficulty_two_peers() {
    for (const int item : {2, 4, 3}) {
        stage = "two-peer AI difficulty Start: " + std::to_string(item);
        const auto level = item == 2 ? tactical::AiLevel::easy : item == 4 ? tactical::AiLevel::hard : tactical::AiLevel::normal;
        eawr::skirmish::SetupMap map; map.path = setup().skirmish->map;
        map.metadata.capacity = 3; map.metadata.new_markers = true; map.metadata.start_positions.emplace(3);
        map.teams = {{0, {"Rebel"}, 1}, {1, {"Empire"}, 2}};
        eawr::skirmish::SetupSelection selection; selection.map = map.path;
        selection.match = setup().skirmish->match;
        selection.match->pre_built_base = selection.match->free_starting_units = false;
        selection.slots = {{1, "Rebel", 0, true, {}, 0}, {2, "Empire", 1, true, {}, 1}};
        require(viewer::select_lan_ai_level(selection, map, 3, 8, 3));
        auto current = require(viewer::validated_lan_options(selection, std::span<const eawr::skirmish::SetupMap>(&map, 1)));
        current.seed = 84;
        const viewer::LanLobbyBuilder builder = [](const eawr::skirmish::FixtureOptions& options) {
            eawr::units::UnitTables tables;
            eawr::skirmish::Fixture fixture;
            fixture.map = *options.map; fixture.map_sha256 = std::string(64, 'a'); fixture.seed = options.seed.value_or(0);
            fixture.match = options.match; fixture.slots = *options.slots;
            eawr::skirmish::StartInputs inputs; inputs.map = fixture.map; inputs.map_sha256 = fixture.map_sha256;
            inputs.tables = &tables; inputs.lobby_colours.resize(8);
            for (unsigned team = 0; team < 2; ++team) {
                eawr::skirmish::StartFaction faction; faction.name = team == 0 ? "Rebel" : "Empire"; faction.playable = true;
                inputs.factions.push_back(std::move(faction));
                eawr::skirmish::MapPlacement marker; marker.record = team;
                marker.type = "Team_0" + std::to_string(team) + "_Spawn_Point_Marker";
                marker.marker = true; marker.position = sim::math::Vec3{}; marker.orientation_degrees = sim::math::Vec3{};
                inputs.placements.push_back(std::move(marker));
            }
            auto prepared = viewer::prepare_skirmish(fixture, std::move(tables), std::move(inputs));
            if (!prepared) return eawr::core::Result<tactical::TacticalSetup>::failure(prepared.error());
            return eawr::core::Result<tactical::TacticalSetup>::success(viewer::lan_recording_setup(fixture, prepared.value().start));
        };
        const auto normal = require(net::encode_skirmish_setup(require(builder(current))));
        auto host = make_match(), guest = make_match();
        host->configure_lobby("Level host", 0, {map}, builder); guest->configure_lobby("Level guest", 1, {map}, builder);
        host->host(0); host->pump_setup(current);
        guest->join("127.0.0.1:" + std::to_string(host->view().port));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        const auto synced = [&] {
            return host->lobby_state() && guest->lobby_state() && host->lobby_state()->snapshot.seats.size() == 2
                && host->lobby_state()->snapshot == guest->lobby_state()->snapshot && !guest->lobby_state()->identity_pending;
        };
        const auto wait = [&](const auto& predicate) {
            do {
                host->pump_setup(current); guest->pump_setup({});
                if (predicate()) return;
                expect(std::chrono::steady_clock::now() < deadline, "AI level staging deadline");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (true);
        };
        wait(synced);
        require(viewer::select_lan_ai_level(selection, map, 3, 8, item));
        const auto chosen_credits = item == 3 ? selection.match->credits : units(item == 2 ? 2750 : 11750);
        selection.match->credits = chosen_credits;
        auto edited = require(viewer::validated_lan_options(selection, std::span<const eawr::skirmish::SetupMap>(&map, 1)));
        edited.seed = current.seed;
        const auto before = host->lobby_state()->snapshot;
        expect(!guest->lobby_game(edited) && host->lobby_state()->snapshot == before, "guest cannot publish an AI level");
        current = edited;
        expect(host->lobby_game(current), "host publishes the AI level");
        wait([&] { return synced() && guest->offered_setup() && guest->offered_setup()->slots->back().difficulty == level; });
        expect(require(viewer::decode_lan_lobby_game(guest->lobby_state()->snapshot)).slots->back().difficulty == level,
            "guest reads the authoritative AI level from the snapshot");
        expect(require(viewer::decode_lan_lobby_game(guest->lobby_state()->snapshot)).match->credits == chosen_credits,
            "WSS-52: guest sees the host's selected credits before Ready");
        expect(host->lobby_ready(true) && guest->lobby_ready(true), "both humans ready the selected AI level");
        wait([&] { return host->view().start_enabled; });
        host->start(current);
        wait([&] { return host->lobby_state()->snapshot.phase == net::LobbyPhase::starting
            && guest->lobby_state()->snapshot.phase == net::LobbyPhase::starting; });
        std::vector<Bytes> encoded;
        std::vector<sim::MatchIdentity> digests;
        for (const auto& start : take_starts(std::array{host, guest}, wait)) {
            expect(start.slots->back().difficulty == level && start.match->credits == chosen_credits,
                "each peer starts with the chosen level and credits");
            const auto built = require(builder(start));
            expect(built.skirmish->slots.back().difficulty == level, "production preparation preserves the level in the agreed setup");
            const auto replay = require(tactical::parse_replay(require(tactical::write_replay({built, 30, {}}))));
            expect(replay.setup.skirmish->match.credits == chosen_credits,
                "WSS-52: both peers' authenticated setup and replay header retain selected cash");
            encoded.push_back(require(net::encode_skirmish_setup(built)));
            digests.push_back(*built.match_identity);
        }
        expect(encoded.front() == encoded.back(), "both peers have byte-identical setup and difficulty identity");
        expect(digests.front() == digests.back(), "the staging-to-SKSU content digests match on both peers");
        expect((encoded.front() == normal) == (level == tactical::AiLevel::normal), "only Normal preserves the default setup bytes");
        host->cancel(); guest->cancel();
    }
}

static void check_load_cancellation(std::span<const std::shared_ptr<viewer::LanMatch>> matches,
    std::span<eawr::platform::LiveStepDriver> drivers, std::span<eawr::platform::LiveStepContext> contexts, LoadCase load) {
    const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    const auto slow = load == LoadCase::slow_guest ? matches.size() - 1 : 0U;
    const auto roster = matches.front()->lobby_state()->snapshot.seats;
    const auto seat = std::find_if(roster.begin(), roster.end(), [&](const auto& row) { return row.peer == matches[slow]->view().seat; });
    expect(seat != roster.end() && !seat->selection.name.empty(), "the slow peer has a frozen name");
    // In the three-seat room guest 1 loads first, the host ten seconds later,
    // and guest 2 stays in its loader. Give real TCP time to deliver the accepts.
    for (unsigned round = 0; round < 120; ++round) {
        const auto delay = round < 20 ? 0U : 10'000U;
        for (std::size_t peer = 0; peer < matches.size(); ++peer) {
            contexts[peer].advance_allowed = peer != slow && (peer != 0 || delay != 0);
            require(drivers[peer](contexts[peer], {}, now + delay));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // Pump guests first at the deadline. None may independently drop the room.
    for (std::size_t peer = 1; peer < matches.size(); ++peer)
        require(drivers[peer](contexts[peer], {}, now + 180'001));
    if (load == LoadCase::silent_host) {
        auto expired = drivers[1](contexts[1], {}, now + 195'001);
        expect(!expired && expired.error().code == "EAWR-NET-0306" && matches[1]->view().load_cancelled
            && viewer::lan_message(matches[1]->view()).find("did not confirm") != std::string::npos,
            "a guest only falls back after the host notice grace expires");
    } else {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (std::size_t peer = 0; peer < matches.size(); ++peer) {
            for (;;) {
                auto result = drivers[peer](contexts[peer], {}, now + 180'002);
                if (!result) {
                    expect(result.error().code == "EAWR-NET-0306" && result.error().message.find(seat->selection.name) != std::string::npos,
                        "every driver receives the same named load timeout");
                    break;
                }
                expect(peer != 0 && std::chrono::steady_clock::now() < deadline, "host cancels immediately and every guest receives the notice");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const auto view = matches[peer]->view();
            const auto text = viewer::lan_message(view);
            expect(view.load_cancelled && view.reason == viewer::LanReason::timeout && view.peer_name == seat->selection.name
                && viewer::lan_connection_loss(view.diagnostic_code) && text.find(view.peer_name) != std::string::npos
                && text.find(peer == slow ? "Your game did not finish loading" : "Timed out waiting for") != std::string::npos
                && text.find("TEXT_") == std::string::npos && text.find("disconnect") == std::string::npos,
                "each player returns to the lobby with the slow player's name and the right local explanation");
        }
    }
    for (const auto& context : contexts) expect(context.completed_tick() == 0, "expired room never advances");
    for (const auto& match : matches) match->cancel();
}

void seat_controls_three_peers(bool drop_during_formation, LoadCase load) {
    stage = "Open Closed AI Human three-peer staging and launch";
    {
        eawr::skirmish::SetupMap small; small.metadata.capacity = 4; small.metadata.new_markers = true;
        small.metadata.start_positions.emplace(4);
        auto large = small; large.metadata.capacity = 8; large.metadata.start_positions.emplace(8);
        const std::vector<eawr::skirmish::LobbySlot> sparse{{1, "Rebel", 0, true, {}}, {7, "Empire", 1, true, {}}};
        expect(!viewer::lan_map_supports_rows(small, sparse) && viewer::lan_map_supports_rows(large, sparse),
            "Rows one and seven cannot be renumbered onto a four-row map");
        expect(sparse.front().slot == 1 && sparse.back().slot == 7 && sparse.front().human && sparse.back().human,
            "Map eligibility does not mutate the authoritative rows");
        auto ai = sparse; ai.back().human = false;
        expect(!viewer::lan_map_supports_rows(small, ai), "High occupied AI rows also constrain map capacity");
    }
    eawr::skirmish::SetupMap map; map.path = setup().skirmish->map;
    map.metadata.capacity = 6; map.metadata.new_markers = true; map.metadata.start_positions.emplace(6);
    map.teams = {{0, {"Rebel", "Empire"}, 3}, {1, {"Empire", "Rebel"}, 3}};
    eawr::skirmish::SetupSelection selection; selection.map = map.path;
    selection.match = setup().skirmish->match;
    selection.match->pre_built_base = selection.match->free_starting_units = false;
    selection.slots = {{1, "Rebel", 0, true, {}, 0}};
    selection.open_slots = {2, 3, 4, 5, 6};
    const auto options = [&] {
        eawr::skirmish::FixtureOptions result; result.map = selection.map; result.slots = selection.slots;
        result.open_slots = selection.open_slots; result.match = selection.match; result.seed = 84;
        return result;
    };
    const viewer::LanLobbyBuilder builder = [](const eawr::skirmish::FixtureOptions& chosen) {
        eawr::units::UnitTables tables;
        eawr::skirmish::Fixture fixture; fixture.map = *chosen.map; fixture.map_sha256 = std::string(64, 'a');
        fixture.seed = chosen.seed.value_or(0); fixture.match = chosen.match; fixture.slots = *chosen.slots;
        eawr::skirmish::StartInputs inputs; inputs.map = fixture.map; inputs.map_sha256 = fixture.map_sha256;
        inputs.tables = &tables; inputs.lobby_colours.resize(9);
        for (unsigned team = 0; team < 2; ++team) {
            eawr::skirmish::StartFaction faction; faction.name = team == 0 ? "Rebel" : "Empire"; faction.playable = true;
            inputs.factions.push_back(std::move(faction));
            eawr::skirmish::MapPlacement marker; marker.record = team;
            marker.type = "Team_0" + std::to_string(team) + "_Spawn_Point_Marker";
            marker.marker = true; marker.position = sim::math::Vec3{}; marker.orientation_degrees = sim::math::Vec3{};
            inputs.placements.push_back(std::move(marker));
        }
        auto prepared = viewer::prepare_skirmish(fixture, std::move(tables), std::move(inputs));
        if (!prepared) return eawr::core::Result<tactical::TacticalSetup>::failure(prepared.error());
        return eawr::core::Result<tactical::TacticalSetup>::success(viewer::lan_recording_setup(fixture, prepared.value().start));
    };
    std::vector<std::shared_ptr<viewer::LanMatch>> matches;
    for (unsigned peer = 0; peer < 3; ++peer) {
        auto match = make_match(); match->configure_seats({1, 2, 3, 4, 5, 6});
        match->configure_staging_capacity(true);
        match->configure_lobby("Seat test " + std::to_string(peer), peer, {map}, builder);
        matches.push_back(std::move(match));
    }
    auto& host = *matches.front(); host.host(0); host.pump_setup(options());
    for (const auto kind : {viewer::LanSeatKind::ai, viewer::LanSeatKind::closed, viewer::LanSeatKind::open, viewer::LanSeatKind::ai}) {
        require(viewer::select_lan_seat_kind(selection, map, 2, 9, kind, tactical::AiLevel::hard));
        expect(host.lobby_game(options()), "host switches vacant row 2 through every control");
        expect(viewer::lan_seat_kind(require(viewer::decode_lan_lobby_game(host.lobby_state()->snapshot)), 2) == kind,
            "row 2 control survives publication");
    }
    require(viewer::select_lan_seat_kind(selection, map, 5, 9, viewer::LanSeatKind::closed));
    expect(host.lobby_game(options()), "host closes a row inside staging");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto wait = [&](const auto& predicate, std::string_view step) {
        do {
            for (auto& match : matches) match->pump_setup(options());
            if (predicate()) return;
            if (std::chrono::steady_clock::now() >= deadline) {
                std::cerr << "three-peer deadline step=" << step << " host_revision=" << host.lobby_state()->snapshot.revision;
                for (std::size_t index = 0; index < matches.size(); ++index) {
                    const auto& state = matches[index]->lobby_state();
                    std::cerr << " peer" << index << "{";
                    if (state) {
                        std::cerr << "revision=" << state->snapshot.revision << " identity_pending=" << state->identity_pending << " slots=";
                        for (const auto& seat : state->snapshot.seats) std::cerr << seat.selection.slot << ',';
                    }
                    std::cerr << "}";
                }
                std::cerr << '\n';
            }
            expect(std::chrono::steady_clock::now() < deadline, std::string("seat controls three-peer deadline: ")
                + (drop_during_formation ? "drop/" : "normal/") + std::string(step));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (true);
    };
    const auto synced = [&] {
        return std::all_of(matches.begin(), matches.end(), [&](const auto& match) {
            return match->lobby_state() && match->lobby_state()->snapshot == host.lobby_state()->snapshot
                && !match->lobby_state()->identity_pending;
        });
    };
    // The host numbers its guests in the order their connections arrive, not in the order they dial (#10416). The two runs
    // of this test admit them in both orders.
    for (const auto guest : drop_during_formation ? std::array{2U, 1U} : std::array{1U, 2U}) {
        const auto seats = host.lobby_state()->snapshot.seats.size();
        matches[guest]->join("127.0.0.1:" + std::to_string(host.view().port));
        wait([&] { return host.lobby_state()->snapshot.seats.size() == seats + 1; }, "admission");
    }
    wait([&] { return host.lobby_state()->snapshot.seats.size() == 3 && synced(); }, "initial sync");
    auto chosen_host = host.lobby_state()->snapshot.seats.front().selection;
    chosen_host.faction = "Empire"; // Explicitly choose something other than team 0's loaded default.
    expect(host.lobby_select(chosen_host), "human chooses a non-default faction");
    wait([&] { return host.lobby_state()->snapshot.seats.front().selection == chosen_host && synced(); }, "host choice");
    auto current = require(viewer::decode_lan_lobby_game(host.lobby_state()->snapshot));
    expect(current.slots->size() == 4 && current.open_slots == std::vector<std::uint32_t>{6},
        "two arrivals take distinct Open rows and neither AI nor Closed rows");
    for (const auto& match : matches) {
        const auto decoded = require(viewer::decode_lan_lobby_game(match->lobby_state()->snapshot));
        expect(require(viewer::encode_lan_lobby_game(decoded)) == require(viewer::encode_lan_lobby_game(current)),
            "all peers derive the same final seat list and player count");
    }
    const auto human_choices = host.lobby_state()->snapshot.seats;
    selection.slots = *current.slots; selection.open_slots = current.open_slots;
    for (const auto kind : {viewer::LanSeatKind::ai, viewer::LanSeatKind::closed, viewer::LanSeatKind::open}) {
        require(viewer::select_lan_seat_kind(selection, map, 6, 9, kind));
        expect(host.lobby_game(options()), "host changes another vacant row after humans choose factions");
        wait(synced, "row edit sync");
        for (const auto& match : matches) expect(match->lobby_state()->snapshot.seats == human_choices,
            "other row Open AI Closed edits preserve every human's chosen faction team and colour on all peers");
    }
    current = require(viewer::decode_lan_lobby_game(host.lobby_state()->snapshot));
    const auto before = host.lobby_state()->snapshot;
    auto retyped = current; retyped.slots->front().human = false;
    expect(!host.lobby_game(retyped) && host.lobby_state()->snapshot == before, "occupied host cannot become AI");
    const auto moving = [&](const net::LobbySnapshot& snapshot) {
        return std::find_if(snapshot.seats.begin(), snapshot.seats.end(),
            [seat = matches[1]->view().seat](const auto& value) { return value.peer == seat; })->selection;
    };
    auto choice = moving(matches[1]->lobby_state()->snapshot); choice.slot = 2;
    expect(!matches[1]->lobby_select(choice), "guest cannot replace an AI directly");
    choice.slot = 5;
    expect(!matches[1]->lobby_select(choice), "guest cannot take Closed");
    // Host explicitly opens the AI, then a guest moves there; the old human row becomes Open.
    selection.slots = *current.slots; selection.open_slots = current.open_slots;
    require(viewer::select_lan_seat_kind(selection, map, 2, 9, viewer::LanSeatKind::open));
    expect(host.lobby_game(options()), "host makes an AI seat available to a player");
    wait(synced, "row edit sync");
    const auto old_slot = moving(matches[1]->lobby_state()->snapshot).slot;
    choice = moving(matches[1]->lobby_state()->snapshot); choice.slot = 2;
    expect(matches[1]->lobby_select(choice), "guest takes the newly Open former AI row");
    wait([&] { return moving(host.lobby_state()->snapshot).slot == 2 && synced(); }, "guest move");
    current = require(viewer::decode_lan_lobby_game(host.lobby_state()->snapshot));
    expect(viewer::lan_seat_kind(current, old_slot) == viewer::LanSeatKind::open && current.slots->size() == 3,
        "moving a human leaves Open and removes the replaced AI from match player count");
    for (auto& match : matches) expect(match->lobby_ready(true), "three humans accept the final rows");
    wait([&] { return host.view().start_enabled; }, "ready");
    host.start(current);
    // Start freezes the roster once the host's own setup is prepared. A guest that leaves before that only leaves the staging room.
    wait([&] { return host.lobby_state()->snapshot.phase == net::LobbyPhase::starting; }, "roster freeze");
    expect(!host.take_start(), "Host keeps polling native formation before synchronous scene handover");
    if (drop_during_formation) {
        matches[2]->cancel();
        wait([&] { return host.view().phase == viewer::LanPhase::ended; }, "formation loss");
        expect(host.view().diagnostic_code == "EAWR-NET-1301", "A guest lost before mesh-open has a named formation failure");
        for (const auto& match : matches) expect(!match->take_start(), "Formation failure cannot hand stale choices to any scene loader");
        for (auto& match : matches) match->cancel();
        return;
    }
    wait([&] { return std::all_of(matches.begin(), matches.end(), [](const auto& match) {
        return match->lobby_state()->snapshot.phase == net::LobbyPhase::starting;
    }); }, "formation starting");
    std::vector<Bytes> bytes;
    for (const auto& start : take_starts(matches, [&](const auto& taken) { wait(taken, "handover"); })) {
        expect(start.slots->size() == 3, "launch uses occupied rows only");
        const auto built = require(builder(start));
        expect(built.players.size() == 3 && built.skirmish->slots.size() == 3,
            "closed and vacant Open rows create no match players");
        bytes.push_back(require(net::encode_skirmish_setup(built)));
    }
    expect(bytes[0] == bytes[1] && bytes[1] == bytes[2], "three peers launch byte-identical three-player matches from six-row staging");
    const auto canonical = require(builder(current));
    sim::InlineExecutor executor;
    std::array<tactical::TacticalSession, 3> worlds{
        require(tactical::TacticalSession::create(canonical, content())),
        require(tactical::TacticalSession::create(canonical, content())),
        require(tactical::TacticalSession::create(canonical, content()))};
    std::array<eawr::platform::LiveStepContext, 3> contexts;
    std::array<eawr::platform::LiveStepDriver, 3> drivers{
        matches[0]->driver(canonical), matches[1]->driver(canonical), matches[2]->driver(canonical)};
    for (std::size_t peer = 0; peer < 3; ++peer) {
        auto& context = contexts[peer]; context.advance_allowed = false;
        context.completed_tick = [&, peer] { return worlds[peer].completed_tick(); };
        context.state_hash = [&, peer] { return worlds[peer].state_sha256(); };
        context.canonical_state = [&, peer] { return worlds[peer].canonical_state_bytes(); };
        context.install = [&, peer](std::span<const tactical::PlayerCommand> commands) {
            for (const auto& command : commands) require(worlds[peer].submit(command));
            return eawr::core::Result<void>::success();
        };
        context.step = [&, peer] { require(worlds[peer].step(executor)); return eawr::core::Result<void>::success(); };
        context.snapshot = [&, peer] { return worlds[peer].snapshot(); };
    }
    const auto clock = [] { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count()); };
    for (unsigned round = 0; round < 20; ++round)
        for (std::size_t peer = 0; peer < 3; ++peer) require(drivers[peer](contexts[peer], {}, clock()));
    for (const auto& world : worlds) expect(world.completed_tick() == 0, "Three-peer live load holds tick zero until every native pair is open");
    if (load != LoadCase::play) return check_load_cancellation(matches, drivers, contexts, load);
    for (auto& context : contexts) context.advance_allowed = true;
    wait([&] {
        for (std::size_t peer = 0; peer < 3; ++peer)
            if (worlds[peer].completed_tick() < 10) require(drivers[peer](contexts[peer], {}, clock()));
        return std::all_of(worlds.begin(), worlds.end(), [](const auto& world) { return world.completed_tick() == 10; });
    }, "live ticks");
    expect(worlds[0].state_sha256() == worlds[1].state_sha256() && worlds[1].state_sha256() == worlds[2].state_sha256(),
        "Three actual humans commit and advance identical state below six-seat native capacity with Closed rows");
    for (auto& match : matches) match->cancel();
}

// #3900: the lowest vacant row on the LAN path, as the relay harness checks it online: at a join, after a guest moved away from
// that row, and for the players who replace two guests that left.
void lowest_vacant_row_admission_and_refill() {
    stage = "lowest vacant row admission and refill";
    const auto initial = setup();
    eawr::skirmish::SetupMap map; map.path = initial.skirmish->map;
    map.metadata.capacity = 6; map.metadata.new_markers = true; map.metadata.start_positions.emplace(6);
    map.teams = {{0, {"Rebel", "Empire"}, 3}, {1, {"Empire", "Rebel"}, 3}};
    eawr::skirmish::FixtureOptions selected; selected.map = map.path; selected.match = initial.skirmish->match; selected.seed = 84;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 0, true, {}, 0}};
    selected.open_slots = {2, 3, 4, 5, 6};
    const viewer::LanLobbyBuilder builder = [initial](const auto&) { return eawr::core::Result<tactical::TacticalSetup>::success(initial); };
    std::vector<std::shared_ptr<viewer::LanMatch>> matches;
    const auto add = [&](const std::string& name) {
        auto match = make_match(); match->configure_seats({1, 2, 3, 4, 5, 6}); match->configure_staging_capacity(true);
        match->configure_lobby(name, static_cast<std::uint32_t>(matches.size()), {map}, builder);
        matches.push_back(std::move(match));
    };
    add("Host"); const auto host = matches.front(); host->host(0); host->pump_setup(selected);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto wait = [&](const auto& predicate, const std::string& step) {
        while (true) {
            for (auto& match : matches) match->pump_setup(selected);
            if (predicate()) return;
            expect(std::chrono::steady_clock::now() < deadline, "row admission deadline: " + step);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto synced = [&](std::size_t seats) {
        return host->lobby_state() && host->lobby_state()->snapshot.seats.size() == seats
            && std::all_of(matches.begin(), matches.end(), [&](const auto& match) {
                return match->lobby_state() && match->lobby_state()->snapshot == host->lobby_state()->snapshot && !match->lobby_state()->identity_pending; });
    };
    const auto row = [&](const std::string& name) {
        const auto room = host->lobby_state();
        for (const auto& seat : room->snapshot.seats) if (seat.selection.name == name) {
            expect(seat.player == seat.selection.slot, name + ": the seat's owner and its row agree");
            return seat.selection.slot;
        }
        return 0U;
    };
    const auto join = [&](const std::string& name) {
        add(name); matches.back()->join("127.0.0.1:" + std::to_string(host->view().port));
        wait([&] { return synced(matches.size()); }, name + " joins");
    };
    join("First");
    expect(row("First") == 2, "the first guest takes the lowest vacant row");
    auto choice = matches.back()->lobby_state()->snapshot.seats.back().selection; choice.slot = 3;
    expect(matches.back()->lobby_select(choice), "the first guest asks for the row of the next guest");
    wait([&] { return row("First") == 3 && synced(2); }, "First moves up");
    join("Late");
    expect(row("Late") == 2 && row("First") == 3, "a late guest fills the row left vacant below its predecessor, who stays put");
    while (matches.size() > 1) {
        matches.back()->lobby_leave(); matches.back()->cancel(); matches.pop_back();
        wait([&] { return synced(matches.size()); }, "a guest leaves");
    }
    const auto vacated = require(viewer::decode_lan_lobby_game(host->lobby_state()->snapshot));
    expect(host->lobby_state()->snapshot.phase == net::LobbyPhase::staging && vacated.open_slots == std::vector<std::uint32_t>{2, 3, 4, 5, 6},
        "both rows are open again");
    join("Third"); join("Fourth");
    expect(row("Host") == 1 && row("Third") == 2 && row("Fourth") == 3, "the replacements take the vacated rows from the lowest up, in the order of joining");
    for (auto& match : matches) match->cancel();
}

// #4534: a LAN guest that the transport refuses before the host's first snapshot ends by name, once, and can try again.
void refusal_before_the_first_snapshot() {
    stage = "LAN refusal before the first snapshot";
    const auto initial = setup();
    eawr::skirmish::SetupMap map; map.path = initial.skirmish->map;
    map.metadata.capacity = 3; map.metadata.new_markers = true; map.metadata.start_positions.emplace(3);
    map.teams = {{0, {"Rebel"}, 2}, {1, {"Empire"}, 2}};
    eawr::skirmish::FixtureOptions selected; selected.map = map.path; selected.match = initial.skirmish->match; selected.seed = 84;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 0, true, {}, 0}, {2, "Empire", 1, true, {}, 1}};
    selected.open_slots = {3};
    const viewer::LanLobbyBuilder builder = [initial](const auto&) { return eawr::core::Result<tactical::TacticalSetup>::success(initial); };
    const auto make = [&](const std::string& name, unsigned index) {
        auto match = make_match(); match->configure_seats({1, 2, 3}); match->configure_staging_capacity(true);
        match->configure_lobby(name, index, {map}, builder); return match;
    };
    auto host = make("Host", 0), guest = make("Guest", 1), late = make("Late", 0);
    std::vector<std::shared_ptr<viewer::LanMatch>> pumped{host, guest};
    const auto wait = [&](const auto& predicate, const std::string& step) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (true) {
            for (auto& match : pumped) match->pump_setup(selected);
            if (predicate()) return;
            expect(std::chrono::steady_clock::now() < deadline, "refusal deadline: " + step);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto ended = [&](const std::shared_ptr<viewer::LanMatch>& match) { return match->view().phase == viewer::LanPhase::ended; };
    const auto synced = [&] {
        return host->lobby_state() && host->lobby_state()->snapshot.seats.size() == 2 && guest->lobby_state()
            && guest->lobby_state()->snapshot == host->lobby_state()->snapshot && !guest->lobby_state()->identity_pending;
    };
    host->host(0); host->pump_setup(selected);
    const auto endpoint = "127.0.0.1:" + std::to_string(host->view().port);
    {   // A peer that speaks another lobby bootstrap: refused at the hello, long before any snapshot.
        net::TcpOptions legacy; legacy.build_identity = std::string(eawr::core::build_identity());
        legacy.max_frame_size = static_cast<std::uint32_t>(net::max_lobby_frame_bytes);
        auto other = require(net::TcpTransport::host("127.0.0.1", 0, legacy));
        late->join("127.0.0.1:" + std::to_string(other->port())); pumped.push_back(late);
        wait([&] { (void)other->poll(); return ended(late); }, "incompatible bootstrap");
        expect(late->view().diagnostic_code == "EAWR-NET-1306" && !late->lobby_state(), "an incompatible room is refused by name");
        // Nobody listens on the port any more: the connection itself is refused.
        const auto closed = other->port(); other.reset();
        late->join("127.0.0.1:" + std::to_string(closed));
        expect(!ended(late), "a new attempt starts after a refusal");
        wait([&] { return ended(late); }, "refused connection");
        expect(!late->lobby_state(), "a refused connection leaves no room behind");
    }
    guest->join(endpoint);
    wait([&] { return synced(); }, "guest joins");
    expect(host->lobby_ready(true) && guest->lobby_ready(true), "both players are ready");
    wait([&] { return host->view().start_enabled; }, "ready");
    auto started = require(viewer::decode_lan_lobby_game(host->lobby_state()->snapshot));
    host->start(started);
    wait([&] { return host->lobby_state()->snapshot.phase == net::LobbyPhase::starting
        && guest->lobby_state()->snapshot.phase == net::LobbyPhase::starting; }, "Start");
    late->join(endpoint);
    wait([&] { return ended(late); }, "late join");
    expect(late->view().diagnostic_code == "EAWR-NET-1305" && late->view().reason == viewer::LanReason::refused,
        "a late guest hears that the room has started: " + late->view().diagnostic_code);
    const auto shown = late->view().message;
    for (unsigned i = 0; i < 50; ++i) for (auto& match : pumped) match->pump_setup(selected);
    expect(ended(late) && late->view().message == shown && !late->lobby_state(), "the refusal is reported once and stays");
    expect(!ended(host) && !ended(guest) && host->view().diagnostic_code.empty() && host->lobby_state()->snapshot.seats.size() == 2,
        "the running room does not notice the late guest");
    host->cancel(); guest->cancel(); late->cancel();
    // The same player can join another room afterwards.
    pumped = {late, guest}; std::swap(host, late); late.reset();
    host->host(0); host->pump_setup(selected);
    guest->join("127.0.0.1:" + std::to_string(host->view().port));
    wait([&] { return synced(); }, "a new room after the refusal");
    host->cancel(); guest->cancel();
}

void authoritative_staging(bool play, std::optional<net::LobbyReason> end_during_start, LoadCase load) {
    stage = "authoritative viewer staging";
    auto initial = setup();
    for (auto& row : initial.skirmish->slots) row.fleet.clear();
    initial.queue_identities = true;
    initial.departure_policy.emplace(); initial.departure_policy->humans = {1, 2};
    initial.players[0].faction_id = eawr::skirmish::faction_id("Rebel");
    initial.players[1].faction_id = eawr::skirmish::faction_id("Empire");
    initial.players[2].faction_id = eawr::skirmish::faction_id("Underworld");
    eawr::skirmish::FixtureOptions selected;
    selected.map = initial.skirmish->map; selected.match = initial.skirmish->match; selected.seed = initial.seed;
    selected.victory_condition = tactical::VictoryCondition::enemy_starbase_destroyed;
    selected.slots = std::vector<eawr::skirmish::LobbySlot>{{1, "Rebel", 1, true, {}, 2}, {2, "Empire", 2, true, {}, 4}, {3, "Underworld", 3, false, {}, 1}};
    eawr::skirmish::SetupMap map; map.path = *selected.map; map.metadata.capacity = 3; map.metadata.new_markers = true; map.metadata.start_positions.emplace(4);
    map.teams = {{1, {"Rebel"}, 1}, {2, {"Empire"}, 1}, {3, {"Underworld"}, 1}};
    const viewer::LanLobbyBuilder builder = [initial](const auto& options) mutable {
        auto built = initial; built.seed = options.seed.value_or(initial.seed); built.skirmish->match = *options.match;
        built.match_policy = tactical::SkirmishMatchPolicy{options.match->allow_heroes, options.match->allow_superweapons,
            options.match->free_starting_units, options.match->pre_built_base};
        for (const auto& slot : *options.slots) {
            built.players[slot.slot - 1].faction_id = eawr::skirmish::faction_id(slot.faction);
            built.players[slot.slot - 1].team_id = slot.team;
            built.skirmish->slots[slot.slot - 1].colour_index = slot.colour_index;
            built.skirmish->slots[slot.slot - 1].human = slot.human;
        }
        return eawr::core::Result<tactical::TacticalSetup>::success(std::move(built));
    };
    auto host = make_match(), join = make_match();
    if (play && !end_during_start) {
        // Exercise native roster freeze and the live tick-zero gate below
        // transport capacity; the other variants retain legacy timing.
        host->configure_seats({1, 2, 3, 4, 5, 6});
        host->configure_staging_capacity(true);
    }
    map.name = "Staging test map";
    const std::vector loaded_maps{map};
    host->configure_lobby("Alice", 4, loaded_maps, builder); join->configure_lobby("Bob", 5, loaded_maps, builder);
    expect(host->lobby_enabled() && join->lobby_enabled(), "authoritative chat capability exists before admission");
    expect(!join->lobby_chat("early line"), "room chat is refused until the first admitted snapshot");
    expect(!viewer::make_fake_lan_match("joined")->lobby_enabled(), "legacy presentation fixture retains source-specific chat");
    host->host(0); host->pump_setup(selected);
    const auto initial_room = require(viewer::decode_lan_lobby_game(host->lobby_state()->snapshot));
    expect(initial_room.slots->front().colour_index == 4U && initial_room.slots->at(1).colour_index != 4U,
        "host preferred colour is kept and a colliding vacant owner row gets a distinct colour");
    if (play && !end_during_start && load == LoadCase::play) {
        // #12492: another guest takes the free seat, sends credential messages it has no authority for, and leaves. The match
        // the two players start below must not notice.
        net::TcpOptions options; options.build_identity = eawr::core::build_identity(); options.staging_capacity = true;
        options.max_frame_size = static_cast<std::uint32_t>(net::max_lobby_frame_bytes);
        auto stranger = require(net::TcpTransport::connect("127.0.0.1", host->view().port, options));
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        const auto until = [&](const std::string& step, const auto& reached) {
            while (!reached()) {
                expect(std::chrono::steady_clock::now() < limit, "stray credential guest: " + step);
                host->pump_setup(selected); (void)stranger->poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        const auto seats = [&] { return host->lobby_state()->snapshot.seats.size(); };
        until("admission", [&] { return seats() == 2 && stranger->link(0) == net::LinkState::open; });
        for (const auto kind : {net::lan_credentials_ack_kind, net::lan_credentials_kind}) require(stranger->send(0, Bytes{kind}));
        unsigned rounds{};
        until("delivery", [&] { return ++rounds == 100; });
        expect(seats() == 2 && stranger->link(0) == net::LinkState::open, "the room took the stray messages from a seated guest");
        stranger->cancel();
        until("departure", [&] { return seats() == 1; });
    }
    join->join("127.0.0.1:" + std::to_string(host->view().port));
    expect(!host->view().credential_provider_available && !host->view().reconnect_enabled,
        "authoritative staging disables the legacy default credential/recovery provider");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    std::string_view wait_step = "initial admission";
    const auto wait = [&](const auto& predicate) {
        while (!predicate()) {
            expect(std::chrono::steady_clock::now() < deadline, std::string("staging bridge deadline: ")
                + (!play ? "no-play/" : !end_during_start ? "play/" : *end_during_start == net::LobbyReason::kicked ? "kick/" : "host-left/")
                + std::string(wait_step));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto pump = [&] { host->pump_setup(selected); join->pump_setup({}); };
    wait([&] { pump(); const auto state = host->lobby_state(); return state && state->snapshot.seats.size() == 2 && state->snapshot.seats[1].selection.name == "Bob" && join->lobby_state() && join->lobby_state()->snapshot == state->snapshot; });
    expect(!host->view().start_enabled, "open links never imply readiness");
    expect(join->offered_setup() && join->offered_setup()->map == selected.map, "joiner sees live map before Start");
    const auto offered = join->offered_setup();
    expect(!join->lobby_state()->local_ready && offered->match == selected.match,
        "joiner receives the host map and all selected options before Accept");
    const auto loaded_map = std::find_if(loaded_maps.begin(), loaded_maps.end(),
        [&](const auto& candidate) { return candidate.path == *offered->map; });
    expect(loaded_map != loaded_maps.end() && loaded_map->name == map.name,
        "received map id resolves to the loaded display name before Accept");
    const auto distinct_revision = host->lobby_state()->snapshot.revision;
    auto duplicate_colour = host->lobby_state()->snapshot.seats.front().selection;
    duplicate_colour.colour = host->lobby_state()->snapshot.seats.back().selection.colour;
    expect(!host->lobby_select(duplicate_colour) && host->lobby_state()->snapshot.revision == distinct_revision,
        "duplicate owner colours are refused before publishing a revision");
    expect(host->lobby_ready(true) && join->lobby_ready(true), "each human explicitly readies the current revision");
    wait_step = "ready";
    wait([&] { pump(); return host->view().start_enabled; });
    const auto old_revision = host->lobby_state()->snapshot.revision;
    auto choice = join->lobby_state()->snapshot.seats[1].selection; choice.name = "Bobby";
    expect(join->lobby_select(choice), "own name request");
    wait_step = "name revision";
    wait([&] { pump(); return host->lobby_state()->snapshot.revision > old_revision; });
    expect(host->view().start_enabled, "name-only edit preserves all readiness");
    expect(join->lobby_chat("room message"), "admitted room chat");
    wait_step = "chat";
    wait([&] { pump(); return host->lobby_state()->chat.size() == 1 && join->lobby_state()->chat.size() == 1; });
    expect(host->lobby_state()->chat.front().name == "Bobby", "host stamps the authoritative sender label");
    auto edited = selected; edited.match->allow_heroes = !edited.match->allow_heroes;
    // #4041: every Advanced Options field the lobby dialog edits travels in the one host-owned game blob.
    edited.match->free_starting_units = !edited.match->free_starting_units;
    edited.match->allow_superweapons = !edited.match->allow_superweapons;
    auto all_enabled = require(builder(selected)); all_enabled.match_policy.reset(); // all-enabled uses the legacy encoding
    const auto selected_bytes = require(net::encode_skirmish_setup(all_enabled));
    auto forged = edited; forged.match->allow_heroes = selected.match->allow_heroes;
    const auto host_game_before = host->lobby_state()->snapshot.game;
    expect(!join->lobby_game(forged), "a guest cannot publish advanced options");
    pump();
    expect(host->lobby_state()->snapshot.game == host_game_before && join->lobby_state()->snapshot.game == host_game_before,
        "a refused guest options edit leaves every peer's game blob unchanged");
    expect(host->lobby_game(edited), "host changes loaded application options");
    wait_step = "options sync";
    wait([&] { pump(); return !join->lobby_state()->local_ready; });
    expect(!host->view().start_enabled, "consequential options clear both ready icons and Start");
    expect(join->offered_setup()->match == edited.match,
        "options-only host edit reaches the joiner without a map or roster edit");
    expect(join->lobby_state()->snapshot.game == host->lobby_state()->snapshot.game,
        "advanced options round-trip host to guest byte for byte");
    expect(require(net::encode_skirmish_setup(require(builder(*join->offered_setup())))) != selected_bytes,
        "the setup bytes every peer agrees on cover the advanced options");
    {
        const auto policy = require(builder(*join->offered_setup())).match_policy;
        expect(policy && policy->allow_heroes == edited.match->allow_heroes && policy->allow_superweapons == edited.match->allow_superweapons
            && policy->free_starting_units == edited.match->free_starting_units, "the joiner's built match applies the host's options");
    }
    if (!play) {
        expect(!join->lobby_kick(0), "joiner cannot kick host");
        expect(host->lobby_kick(1), "host kicks admitted joiner");
        wait_step = "kick";
        wait([&] { pump(); return join->view().phase == viewer::LanPhase::ended; });
        expect(join->lobby_state()->notice && join->lobby_state()->notice->reason == net::LobbyReason::kicked, "typed kick reaches the removed player");
        expect(host->lobby_state()->snapshot.seats.size() == 1 && !host->view().start_enabled, "kick removes exactly one seat (a lone host cannot Start)");
        expect(host->lobby_game(edited), "after the kick the freed row no longer blocks a publish");
        host->pump_setup(edited); host->pump_setup(edited);
        auto fresh = make_match(); fresh->configure_lobby("Carol", 4, {map}, builder);
        fresh->join("127.0.0.1:" + std::to_string(host->view().port));
        wait_step = "fresh admission";
        wait([&] { host->pump_setup(edited); fresh->pump_setup({});
            return host->lobby_state()->snapshot.seats.size() == 2 && host->lobby_state()->snapshot.seats.back().selection.name == "Carol"; });
        expect(fresh->view().seat == 1 && host->lobby_state()->snapshot.seats.back().seat.value > 2, "a fresh edge refills the same transport index with a new stable seat identity");
        expect(!host->view().start_enabled, "fresh admission arrives unready, so Start stays disabled");
        host->cancel(); join->cancel(); fresh->cancel(); return;
    }
    // Human pacing opens a fresh bounded request window.
    std::this_thread::sleep_for(std::chrono::milliseconds(2001)); pump();
    expect(host->lobby_ready(true) && join->lobby_ready(true), "reaccept edited revision");
    wait_step = "ready";
    wait([&] { pump(); return host->view().start_enabled; });
    auto canonical = require(builder(*host->offered_setup()));
    const auto staging_bytes = require(net::encode_skirmish_setup(canonical));
    expect(staging_bytes == require(net::encode_skirmish_setup(require(builder(*join->offered_setup())))), "staging builders agree on exact live offer bytes");
    net::SetupRecoveryPolicy unsupported; unsupported.resync = true;
    host->set_recovery_policy(unsupported);
    host->start(edited);
    expect(!host->take_start() && host->lobby_state()->notice && host->lobby_state()->notice->reason == net::LobbyReason::recovery_unavailable
        && host->lobby_state()->snapshot.phase == net::LobbyPhase::staging, "unsupported recovery is a distinct refusal before Start mutates the room");
    host->set_recovery_policy({});
    host->start(edited);
    if (!end_during_start) {
        std::optional<eawr::skirmish::FixtureOptions> handover;
        wait_step = "host handover";
        wait([&] { pump(); handover = host->take_start(); return handover.has_value(); });
        expect(handover.has_value(), "host hands frozen choices to the live loader after native formation");
    }
    // Pump the outer stream without core/tick-zero publication until the live bind.
    wait_step = "join starting";
    wait([&] { host->pump_setup(edited); join->pump_setup({}); return join->lobby_state()->snapshot.phase == net::LobbyPhase::starting; });
    wait_step = "join handover";
    wait([&] { host->pump_setup(edited); join->pump_setup({}); return join->take_start().has_value(); });
    if (end_during_start) {
        if (*end_during_start == net::LobbyReason::kicked) expect(host->lobby_kick(1), "host kick before its own handover cancels Start");
        else host->lobby_leave();
        host->pump_setup(edited);
        // Give the loading owner time to receive the ordered notice and close.
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        expect(!host->take_start(), "aborted Start cannot hand stale choices or a deleted setup stream to the live loader");
    }
    sim::InlineExecutor executor;
    std::array<tactical::TacticalSession, 2> worlds{require(tactical::TacticalSession::create(canonical, content())), require(tactical::TacticalSession::create(canonical, content()))};
    std::array<eawr::platform::LiveStepContext, 2> contexts;
    ChatHubs hubs(2);
    std::array<eawr::platform::LiveStepDriver, 2> drivers{keep_chat_hub(host->driver(canonical), hubs[0]),
        keep_chat_hub(join->driver(canonical), hubs[1])};
    for (std::size_t peer = 0; peer < 2; ++peer) {
        auto& context = contexts[peer]; context.advance_allowed = false;
        context.completed_tick = [&, peer] { return worlds[peer].completed_tick(); };
        context.state_hash = [&, peer] { return worlds[peer].state_sha256(); };
        context.canonical_state = [&, peer] { return worlds[peer].canonical_state_bytes(); };
        context.install = [&, peer](std::span<const tactical::PlayerCommand> commands) { for (const auto& command : commands) require(worlds[peer].submit(command)); return eawr::core::Result<void>::success(); };
        context.step = [&, peer] { require(worlds[peer].step(executor)); return eawr::core::Result<void>::success(); };
        context.snapshot = [&, peer] { return worlds[peer].snapshot(); };
    }
    std::uint64_t load_delay{};
    const auto clock = [&] { return load_delay + static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); };
    if (end_during_start) {
        wait_step = "terminal notice";
        wait([&] { host->pump_setup(edited); auto driven = drivers[1](contexts[1], {}, clock());
            return !driven && join->view().phase == viewer::LanPhase::ended; });
        expect(join->view().message == (*end_during_start == net::LobbyReason::kicked ? "TEXT_INTERNET_PLAYER_KICKED" : "The host left while the battle was loading."), "Start-phase host loss has a readable message");
        expect(join->view().diagnostic_code == net::lobby_diagnostic(*end_during_start, "").code, "Start-phase notice retains its exact lobby diagnostic");
        join->lobby_leave(); join->cancel(); host->cancel(); return;
    }
    for (unsigned round = 0; round < 20; ++round) for (std::size_t peer = 0; peer < 2; ++peer) require(drivers[peer](contexts[peer], {}, clock()));
    expect(worlds[0].completed_tick() == 0 && worlds[1].completed_tick() == 0, "live load holds tick zero until both peers may advance");
    if (load != LoadCase::play) return check_load_cancellation(std::array{host, join}, drivers, contexts, load);
    // Both live workers keep pumping, but only one has finished its local scene. Advance
    // the driver clock beyond the gameplay input timeout without sleeping for 40 seconds.
    contexts[0].advance_allowed = true;
    for (unsigned round = 0; round < 80; ++round) {
        for (std::size_t peer = 0; peer < 2; ++peer) require(drivers[peer](contexts[peer], {}, clock()));
        load_delay += 500;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    expect(worlds[0].completed_tick() == 0 && worlds[1].completed_tick() == 0
        && host->view().phase == viewer::LanPhase::barrier && join->view().phase == viewer::LanPhase::barrier,
        "a slow loader cannot spend the other player's initial input window");
    for (auto& context : contexts) context.advance_allowed = true;
    wait_step = "live ticks";
    wait([&] { for (std::size_t peer = 0; peer < 2; ++peer) if (worlds[peer].completed_tick() < 10) require(drivers[peer](contexts[peer], {}, clock())); return worlds[0].completed_tick() == 10 && worlds[1].completed_tick() == 10; });
    expect(worlds[0].state_sha256() == worlds[1].state_sha256(), "LobbySession commits through SetupSession into identical battle state");
    const auto chat_round = [&] { for (std::size_t peer = 0; peer < 2; ++peer) require(drivers[peer](contexts[peer], {}, clock())); };
    wait_step = "chat";
    exchange_chat(hubs, "lobby start, running", chat_round);
    for (const auto& pauser : {host, join}) {
        expect(pauser->request_pause(true), "either player may pause");
        wait([&] { chat_round(); return host->view().clock_paused && join->view().clock_paused; });
        const auto held_hash = worlds[0].state_sha256();
        const auto held_tick = worlds[0].completed_tick();
        exchange_chat(hubs, pauser == host ? "lobby start, host paused" : "lobby start, guest paused", chat_round);
        expect(worlds[0].completed_tick() == held_tick && worlds[0].state_sha256() == held_hash,
            "chat during a pause neither moves the game nor changes the agreed state");
        expect(host->request_pause(false), "resume");
        wait([&] { chat_round(); return !host->view().clock_paused && !join->view().clock_paused; });
        // The service allows four lines per sender in two seconds.
        std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    }
    host->cancel(); join->cancel();
}
}
