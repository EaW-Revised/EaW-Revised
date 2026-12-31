// #7869: humans joining a loaded multiplayer save (SeatAdmit, the load prologue), and leaving / rejoining afterwards.
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "ability_fixture.hpp"
#include "eawr/campaign/galactic_ai_services.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/sim/galactic/offer_pool.hpp"
#include "../../src/checkpoint/game_session_internal.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/vfs/vfs.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_economic_replay.hpp"
#include "galactic_ai_intent_commit.hpp"
#include "galactic_ai_outbox.hpp"
#include "galactic_ai_outbox_state.hpp"
#include "../../src/campaign/galactic_ai_lane_inbox.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace galactic_test;
namespace campaign = eawr::campaign;
namespace tactical = eawr::sim::tactical;
namespace cp = eawr::checkpoint;
using eawr::testing::result_code_colon::take;
void check(eawr::core::Result<void> result) { eawr::testing::must(std::move(result)); }

constexpr std::uint32_t ai_seat_of(std::uint32_t player) { return 8 + player; }

// Four factions. Seats 1 and 2 are humans sharing faction 1 (side 1); every faction has an AI issuer seat 8 + player,
// active only for the AI factions. With `second_side`, faction 2 is a human side too (seat 3).
galactic::GalacticSetup saved_setup(const bool second_side = false) {
    galactic::SyntheticGalaxyOptions options; options.planets = 8; options.players = 4;
    options.fleets_per_player = 1; options.members_per_fleet = 1; options.debug_commands = true;
    auto result = galactic::synthetic_galaxy(options); result.seats.clear();
    result.seats.push_back({{1}, 1, galactic::SeatKind::human, 0, true, 1});
    result.seats.push_back({{2}, 1, galactic::SeatKind::human, 0, true, 1});
    if (second_side) result.seats.push_back({{3}, 2, galactic::SeatKind::human, 1, true, 2});
    for (std::uint32_t player = 1; player <= 4; ++player)
        result.seats.push_back({{ai_seat_of(player)}, player, galactic::SeatKind::ai, 0,
            player > (second_side ? 2U : 1U), 0});
    result.seat_control.emplace();
    result.seat_control->teams.push_back({1, {1}, false});
    if (second_side) result.seat_control->teams.push_back({2, {3}, false});
    for (std::uint32_t player = 1; player <= 4; ++player)
        result.seat_control->controllers.push_back({player,
            player <= (second_side ? 2U : 1U) ? galactic::FactionControl::human : galactic::FactionControl::ai,
            galactic::FactionControl::ai, {1, 2}, {3, 4, 5}});
    result.networked_transport = true;
    return result;
}

cp::GameLoadOptions load_options() {
    cp::GameLoadOptions options; options.script_requirement = campaign::ScriptRequirement::none;
    options.content = [](const campaign::ConflictRecord&) { return eawr::core::Result<tactical::TacticalContent>::success({}); };
    return options;
}

// What a peer does at a resume: restore the saved bytes, then admit the extras.
struct Peer {
    campaign::GameSession session;
};
Peer resume(const std::vector<std::uint8_t>& bytes, const galactic::GalacticSetup& config,
    const std::vector<galactic::PlayerId>& extras, const eawr::sim::PartitionExecutor& executor) {
    auto restored = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), load_options(), executor));
    check(restored.session.admit_human_seats(extras));
    return {std::move(restored.session)};
}
std::vector<std::uint8_t> saved_bytes(const galactic::GalacticSetup& config, const eawr::sim::PartitionExecutor& executor) {
    auto game = take(campaign::GameSession::create(config));
    for (int tick = 0; tick < 3; ++tick) (void)take(game.step(executor));
    return take(cp::save_game_checkpoint(game, cp::game_identities(config)));
}
const galactic::Seat* seat_of(const campaign::GameSession& game, const std::uint32_t id) {
    const auto seats = game.galaxy().seats();
    const auto found = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat_id.value == id; });
    return found == seats.end() ? nullptr : &*found;
}
std::size_t humans(const campaign::GameSession& game) {
    const auto seats = game.galaxy().seats();
    return static_cast<std::size_t>(std::count_if(seats.begin(), seats.end(), [](const auto& row) { return row.kind == galactic::SeatKind::human; }));
}
const galactic::FactionController& controller(const campaign::GameSession& game, const std::uint32_t player) {
    const auto& rows = game.galaxy().seat_control()->control.controllers;
    return *std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.player == player; });
}

void shared_seat_and_takeover() {
    const eawr::sim::InlineExecutor executor;
    const auto config = saved_setup();
    const auto bytes = saved_bytes(config, executor);

    auto shared = resume(bytes, config, {1}, executor).session;
    const auto* extra = seat_of(shared, 13);
    expect(extra && extra->kind == galactic::SeatKind::human && extra->active && extra->player == 1 && extra->human_side_id == 1,
        "an extra human on a faction that had humans shares its side, with the next free seat id");
    expect(humans(shared) == 3 && controller(shared, 1).kind == galactic::FactionControl::human, "the shared faction stays human-controlled");
    expect(shared.galaxy().seat_control()->control.teams.size() == 1 && shared.galaxy().seat_control()->control.teams.front().lead.value == 1,
        "the lead stays the lowest active seat");

    auto taken = resume(bytes, config, {2, 2}, executor).session;
    expect(humans(taken) == 4 && seat_of(taken, 13) && seat_of(taken, 14), "two humans take over an AI faction");
    expect(seat_of(taken, 13)->human_side_id == 2 && seat_of(taken, 14)->human_side_id == 2, "they share the one new side");
    expect(taken.galaxy().seat_control()->control.teams.size() == 2 && taken.galaxy().seat_control()->control.teams.back().side == 2
        && taken.galaxy().seat_control()->control.teams.back().lead.value == 13, "the new side is led by its lowest seat");
    expect(controller(taken, 2).kind == galactic::FactionControl::human && !seat_of(taken, ai_seat_of(2))->active,
        "the AI stops controlling the taken-over faction");
    expect(seat_of(taken, ai_seat_of(3))->active && controller(taken, 3).kind == galactic::FactionControl::ai, "other AI factions are untouched");
    expect(controller(taken, 2).configuration == std::vector<std::uint8_t>({1, 2}) && controller(taken, 2).state == std::vector<std::uint8_t>({3, 4, 5}),
        "the frozen AI keeps its configuration and state");

    auto fresh = take(campaign::GameSession::create(config));
    expect(!fresh.submit({{3, {13}, 1}, galactic::SeatAdmit{1, 0, 1}}) && !shared.submit({{shared.completed_tick(), {1}, 1}, galactic::SeatAdmit{1, 0, 1}}),
        "a peer can never submit a seat admission");
    const auto planned = galactic::plan_seat_admissions(shared.galaxy().seats(), std::vector<galactic::PlayerId>{3, 3}, 5);
    expect(planned == galactic::plan_seat_admissions(shared.galaxy().seats(), std::vector<galactic::PlayerId>{3, 3}, 5)
        && planned.size() == 2 && planned[0].key.seat.value == 14 && planned[1].key.seat.value == 15, "the plan is a pure function of the table and the list");
}

void refusals() {
    const eawr::sim::InlineExecutor executor;
    {
        auto game = take(campaign::GameSession::create(saved_setup(true)));
        galactic::SetAutoResolve change;
        change.selection.difficulty_modifiers = false;
        check(game.submit({{0, {1}, 1}, change}));
        const auto tick = take(game.step(executor));
        expect(std::any_of(tick.diagnostics.begin(), tick.diagnostics.end(), [](const auto& diagnostic) {
            return diagnostic.message == "only a solo player may change auto-resolve";
        }), "a network player cannot change the room rule");
    }
    {
        const auto config = saved_setup(true);
        const auto bytes = saved_bytes(config, executor);
        auto restored = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), load_options(), executor));
        check(restored.session.admit_human_seats(std::vector<galactic::PlayerId>{1, 2}));
        expect(humans(restored.session) == 5 && restored.session.galaxy().seat_control()->control.teams.size() == 2,
            "extras may join either existing side");
    }
    {
        const auto config = saved_setup();
        const auto bytes = saved_bytes(config, executor);
        auto restored = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), load_options(), executor));
        expect(!restored.session.admit_human_seats(std::vector<galactic::PlayerId>{9}), "an unlisted faction is refused");
        auto many = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), load_options(), executor));
        expect(!many.session.admit_human_seats(std::vector<galactic::PlayerId>(7, 1)), "more than eight humans are refused");
        auto eight = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), load_options(), executor));
        check(eight.session.admit_human_seats(std::vector<galactic::PlayerId>(6, 1)));
        expect(humans(eight.session) == 8, "eight humans in all are accepted");
    }
}

// The same bytes and the same extras give the same game on every peer and every worker count, through leave,
// the AI taking over from the last human, a rejoin by seat, and a save and load of the amended game.
void leave_rejoin_and_determinism() {
    const auto config = saved_setup();
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto bytes = saved_bytes(config, executor);
        auto game = resume(bytes, config, {1, 2}, executor).session; // seat 13 shares faction 1, seat 14 takes faction 2
        std::vector<std::string> hashes;
        const auto step = [&] { (void)take(game.step(executor)); hashes.push_back(game.state_sha256()); };
        const auto command = [&](const std::uint32_t seat, const std::uint64_t sequence, galactic::CommandPayload payload) {
            check(game.submit({{game.completed_tick(), {seat}, sequence}, std::move(payload)}));
        };
        step();
        // One of three humans on faction 1 leaves: the faction continues under the others.
        command(1, 1, galactic::SeatLeave{}); step();
        expect(controller(game, 1).kind == galactic::FactionControl::human && !seat_of(game, ai_seat_of(1))->active
            && game.galaxy().seat_control()->control.teams.front().lead.value == 2, "a shared faction continues when one human leaves");
        // #9101: the async AI lane shell reads the seat table for native admission (admit_native_fleet checks the active seat), so a
        // refreshed shell must hold the live seats, not the tick-0 setup's: seat 1 left after the game started.
        {
            auto shell = take(galactic::GalacticSession::create_lane_shell(game.galaxy()));
            take(shell.refresh_lane(game.galaxy()));
            const auto live_seats = game.galaxy().seats();
            const auto shell_seats = shell.seats();
            expect(std::equal(live_seats.begin(), live_seats.end(), shell_seats.begin(), shell_seats.end()),
                "a refreshed lane shell holds the live seat table (a seat that left after the start is inactive there too)");
            const auto left = std::find_if(shell_seats.begin(), shell_seats.end(), [](const auto& row) { return row.seat_id.value == 1; });
            expect(left != shell_seats.end() && !left->active, "the shell sees the seat that left");
        }
        command(2, 1, galactic::SeatLeave{}); command(13, 1, galactic::SeatLeave{}); step();
        expect(controller(game, 1).kind == galactic::FactionControl::ai && seat_of(game, ai_seat_of(1))->active
            && game.galaxy().seat_control()->control.teams.front().lead.value == 0, "the AI takes the faction over when its last human leaves");
        // The admitted humans of faction 2 are one human side: the lone seat 14 leaves and the same AI wakes up.
        command(14, 1, galactic::SeatLeave{}); step();
        expect(controller(game, 2).kind == galactic::FactionControl::ai && seat_of(game, ai_seat_of(2))->active
            && controller(game, 2).configuration == std::vector<std::uint8_t>({1, 2}), "the frozen AI of a taken-over faction wakes up unchanged");
        command(14, 2, galactic::SeatRejoin{}); command(13, 2, galactic::SeatRejoin{}); step();
        expect(controller(game, 2).kind == galactic::FactionControl::human && !seat_of(game, ai_seat_of(2))->active
            && controller(game, 1).kind == galactic::FactionControl::human && !seat_of(game, ai_seat_of(1))->active,
            "a rejoin by seat ends the AI control again");
        step();
        const auto amended = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
        auto loaded = take(cp::load_game_checkpoint(amended, cp::game_identities(config), load_options(), executor));
        expect(loaded.session.state_sha256() == game.state_sha256() && humans(loaded.session) == 4, "a save made after the admission loads with all its seats");
        expect(take(cp::save_game_checkpoint(loaded.session, cp::game_identities(config))) == amended, "its checkpoint bytes are canonical");
        auto reconstructed = take(cp::replay_game_checkpoint_for_testing(amended, cp::game_identities(config), load_options(), executor, bytes));
        expect(reconstructed.session.state_sha256() == game.state_sha256(),
            "replaying the amended game from its recording reproduces the admission");
        for (int tick = 0; tick < 3; ++tick) {
            step();
            (void)take(loaded.session.step(executor));
            expect(loaded.session.state_sha256() == hashes.back(), "the loaded amended game continues identically");
        }
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "every worker count gives the same hashes");
        auto twin = resume(bytes, config, {1, 2}, executor).session;
        (void)take(twin.step(executor));
        expect(twin.state_sha256() == reference.front(), "a second peer with the same bytes and extras reaches the same hash");
    }
}
// #11147 (DEV-54): a save with two human sides takes a third and a fourth one before it starts. Each new side has its own lead, the
// AI of each faction taken over stops and wakes again when its last human leaves, and the amended game hashes the same on
// 1/2/4/8 workers, loads from a save made after it and replays from its recording.
void third_and_fourth_side() {
    const auto config = saved_setup(true);
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto bytes = saved_bytes(config, executor);
        auto game = resume(bytes, config, {3, 4, 3}, executor).session; // seats 13 and 15 take faction 3, seat 14 faction 4
        const auto& teams = game.galaxy().seat_control()->control.teams;
        expect(teams.size() == 4 && teams[2].side == 3 && teams[2].lead.value == 13 && teams[3].side == 4 && teams[3].lead.value == 14,
            "each taken-over faction opens its own side, led by its lowest seat");
        expect(seat_of(game, 13)->human_side_id == 3 && seat_of(game, 14)->human_side_id == 4 && seat_of(game, 15)->human_side_id == 3,
            "two humans on one new faction share its side");
        for (const std::uint32_t player : {3U, 4U})
            expect(controller(game, player).kind == galactic::FactionControl::human && !seat_of(game, ai_seat_of(player))->active,
                "the AI of a faction taken over stops acting");
        std::vector<std::string> hashes;
        const auto step = [&] { (void)take(game.step(executor)); hashes.push_back(game.state_sha256()); };
        step();
        check(game.submit({{game.completed_tick(), {14}, 1}, galactic::SeatLeave{}})); step();
        expect(controller(game, 4).kind == galactic::FactionControl::ai && seat_of(game, ai_seat_of(4))->active
            && controller(game, 3).kind == galactic::FactionControl::human, "the fourth side's AI wakes when its only human leaves; the third side plays on");
        check(game.submit({{game.completed_tick(), {14}, 2}, galactic::SeatRejoin{}})); step();
        expect(controller(game, 4).kind == galactic::FactionControl::human && !seat_of(game, ai_seat_of(4))->active, "and stops again on the return");
        const auto amended = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
        auto loaded = take(cp::load_game_checkpoint(amended, cp::game_identities(config), load_options(), executor));
        expect(loaded.session.state_sha256() == game.state_sha256() && humans(loaded.session) == 6
            && take(cp::save_game_checkpoint(loaded.session, cp::game_identities(config))) == amended,
            "a save of the four-sided game loads with all its seats and is canonical");
        const auto replayed = take(cp::replay_game_checkpoint_for_testing(amended, cp::game_identities(config), load_options(), executor, bytes));
        expect(replayed.session.state_sha256() == game.state_sha256(), "replaying the recording reproduces the four-sided game");
        step();
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "every worker count gives the same hashes");
    }
}
// #7876: a player drops and the game is saved right after; the save keeps that human's seat (inactive), a returning or new player
// takes it back as the game loads, the seat is active again on every peer and worker count, a save made after that loads
// with it, and nothing but a departed human seat can be taken back.
void departed_seat_taken_back() {
    const auto config = saved_setup();
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(campaign::GameSession::create(config));
        for (int tick = 0; tick < 2; ++tick) (void)take(game.step(executor));
        check(game.submit({{game.completed_tick(), {2}, 1}, galactic::SeatLeave{}}));
        (void)take(game.step(executor));
        const auto bytes = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
        auto restored = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), load_options(), executor));
        expect(seat_of(restored.session, 2) && !seat_of(restored.session, 2)->active && seat_of(restored.session, 2)->kind == galactic::SeatKind::human,
            "the save keeps the departed human seat as a human seat");
        expect(!restored.session.reseat_human_seats(std::vector<galactic::SeatId>{galactic::SeatId{1}}), "an active seat cannot be taken back");
        expect(!restored.session.reseat_human_seats(std::vector<galactic::SeatId>{galactic::SeatId{ai_seat_of(1)}}), "an AI seat cannot be taken back");
        check(restored.session.reseat_human_seats(std::vector<galactic::SeatId>{galactic::SeatId{2}}));
        check(restored.session.admit_human_seats(std::vector<galactic::PlayerId>{1}));
        expect(seat_of(restored.session, 2)->active && seat_of(restored.session, 13) && humans(restored.session) == 3,
            "a joining player takes the departed seat back and another joins");
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 3; ++tick) { (void)take(restored.session.step(executor)); hashes.push_back(restored.session.state_sha256()); }
        const auto amended = take(cp::save_game_checkpoint(restored.session, cp::game_identities(config)));
        auto again = take(cp::load_game_checkpoint(amended, cp::game_identities(config), load_options(), executor));
        expect(again.session.state_sha256() == restored.session.state_sha256() && seat_of(again.session, 2)->active,
            "a save made after the seat was taken back loads with it");
        expect(take(cp::save_game_checkpoint(again.session, cp::game_identities(config))) == amended, "and is canonical");
        auto replayed = take(cp::replay_game_checkpoint_for_testing(amended, cp::game_identities(config), load_options(), executor, bytes));
        expect(replayed.session.state_sha256() == restored.session.state_sha256(), "replaying the recording reproduces the taken-back seat");
        {   // The smallest tail: only the take-back row, no joiner (a save row of 30 bytes must pass the decode bound).
            auto alone = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), load_options(), executor));
            check(alone.session.reseat_human_seats(std::vector<galactic::SeatId>{galactic::SeatId{2}}));
            (void)take(alone.session.step(executor));
            const auto lone = take(cp::save_game_checkpoint(alone.session, cp::game_identities(config)));
            auto lone_loaded = take(cp::load_game_checkpoint(lone, cp::game_identities(config), load_options(), executor));
            expect(lone_loaded.session.state_sha256() == alone.session.state_sha256() && seat_of(lone_loaded.session, 2)->active
                && take(cp::save_game_checkpoint(lone_loaded.session, cp::game_identities(config))) == lone,
                "a save holding only a taken-back seat loads with it and is canonical");
        }
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "every worker count gives the same hashes");
    }
}

// A plain loaded save with no joiner: the faction continues when one of its two humans leaves, the AI takes it when the last
// leaves, and a rejoin by seat gives it back (the shared-faction and load-then-leave cases of the departure policy).
void load_then_leave() {
    const eawr::sim::InlineExecutor executor;
    const auto config = saved_setup();
    const auto bytes = saved_bytes(config, executor);
    auto game = resume(bytes, config, {}, executor).session;
    const auto submit = [&](const std::uint32_t seat, const std::uint64_t sequence, galactic::CommandPayload payload) {
        check(game.submit({{game.completed_tick(), {seat}, sequence}, std::move(payload)})); (void)take(game.step(executor));
    };
    submit(2, 1, galactic::SeatLeave{});
    expect(controller(game, 1).kind == galactic::FactionControl::human && game.galaxy().seat_control()->control.teams.front().lead.value == 1,
        "a loaded shared faction continues when one human leaves");
    submit(1, 1, galactic::SeatLeave{});
    expect(controller(game, 1).kind == galactic::FactionControl::ai && seat_of(game, ai_seat_of(1))->active,
        "a loaded faction goes to its AI when the last human leaves");
    submit(2, 2, galactic::SeatRejoin{});
    expect(controller(game, 1).kind == galactic::FactionControl::human && !seat_of(game, ai_seat_of(1))->active, "a rejoin by seat ends the AI control");
}

// The recorded window of an amended game: a command of an admitted seat is valid only with that seat's SeatAdmit at or before its
// tick. The replay validator sees commands and setup only; the session, which has the seat table, refuses the rest.
void command_before_admission() {
    const eawr::sim::InlineExecutor executor;
    const auto config = saved_setup();
    const auto bytes = saved_bytes(config, executor);
    auto game = resume(bytes, config, {1}, executor).session; // seat 13 shares faction 1
    check(game.submit({{game.completed_tick(), {13}, 1}, galactic::SeatLeave{}}));
    (void)take(game.step(executor)); (void)take(game.step(executor));
    const auto recording = take(game.checkpoint_recording());
    const auto fresh = [&] { return take(cp::load_game_checkpoint(bytes, cp::game_identities(config), load_options(), executor)).session; };
    const auto is_admission = [](const galactic::GameCommand& command) { return std::holds_alternative<galactic::SeatAdmit>(command.payload); };
    expect(std::any_of(recording.load_fixups.begin(), recording.load_fixups.end(), is_admission)
        && !recording.commands.commands.empty() && recording.commands.commands.front().key.seat.value == 13, "the window holds the admission and the command");
    auto honest = fresh();
    expect(static_cast<bool>(honest.append_recording_window(recording)), "the honest window appends onto the same save");
    auto stripped = recording;
    std::erase_if(stripped.load_fixups, is_admission);
    auto without = fresh();
    const auto refused = without.append_recording_window(stripped);
    expect(!refused && refused.error().code == galactic::diagnostic_codes::replay_command, "a command of a seat that no SeatAdmit creates is refused");
    auto late = recording;
    for (auto& fixup : late.load_fixups) if (is_admission(fixup)) fixup.key.tick = recording.commands.commands.front().key.tick + 1;
    auto after = fresh();
    expect(!after.append_recording_window(late), "a command before its seat's admission is refused");
}

// WGS-P12 (#11147): a new human joins the RUNNING game. Three peers on different worker counts run the campaign from its start; at
// tick 5 a human joins the played faction 1, at tick 7 another takes AI faction 2 over while that AI has orders for the same and the
// next tick. Checked: the refusals, that staging changes nothing before the tick, equal hashes after every tick (also against a game
// restored from a save made right before the first join, which is what a returning player replays), and that later saves load, are
// canonical and replay from the start and from that earlier save.
void running_admission() {
    const auto config = saved_setup();
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers), other(workers == 8U ? 1U : 8U);
        std::vector<campaign::GameSession> peers;
        for (int index = 0; index < 2; ++index) peers.push_back(take(campaign::GameSession::create(config)));
        std::vector<std::string> hashes;
        std::vector<std::uint8_t> before;
        const auto planet = config.planets.front().id, second = config.planets[1].id, third = config.planets[2].id;
        const auto owner_of = [](const campaign::GameSession& game, const eawr::sim::EntityId id) {
            const auto planets = game.galaxy().snapshot()->planets();
            return std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == id; })->owner;
        };
        const auto step_all = [&] {
            for (std::size_t index = 0; index < peers.size(); ++index) (void)take(peers[index].step(index == 1 ? other : executor));
            for (const auto& peer : peers) expect(peer.state_sha256() == peers.front().state_sha256(), "every peer hashes the same after every tick");
            hashes.push_back(peers.front().state_sha256());
        };
        const auto submit_all = [&](const galactic::GameCommand& command) { for (auto& peer : peers) check(peer.submit(command)); };
        while (peers.front().completed_tick() < 5) step_all();
        before = take(cp::save_game_checkpoint(peers.front(), cp::game_identities(config)));
        {   // A third peer joins the run from the save made at the tick the admission belongs to.
            auto restored = take(cp::load_game_checkpoint(before, cp::game_identities(config), load_options(), executor));
            peers.push_back(std::move(restored.session));
        }
        // Tick 5: a human joins a faction that humans play (co-op).
        const auto join = take(peers.front().plan_seat_admission(1));
        expect(join.key == galactic::CommandOrderKey{5, {13}, 0} && std::get<galactic::SeatAdmit>(join.payload).human_side == 1,
            "the admission is one above the highest seat, on the side of its faction");
        for (const auto& peer : peers) expect(take(peer.plan_seat_admission(1)) == join, "every peer builds the same admission");
        const auto untouched = peers.front().state_sha256();
        const auto refused = [&](galactic::GameCommand wrong, const char* why) {
            expect(!peers.front().validate_seat_admission(wrong) && !peers.front().stage_seat_admission(wrong), why);
        };
        auto wrong = join; wrong.key.seat = {14};
        expect(static_cast<bool>(peers.front().validate_seat_admission(wrong)) && take(peers.front().plan_seat_admission(1, {14})) == wrong, "a row whose person never came in can be passed over");
        wrong.key.seat = {21}; refused(wrong, "but not further than a replay accepts a seat");
        wrong = join; wrong.key.seat = {2}; refused(wrong, "an existing seat is refused");
        wrong = join; wrong.key.tick = 6; refused(wrong, "another tick is refused");
        wrong = join; wrong.key.sequence = 1; refused(wrong, "another sequence is refused");
        wrong = join; std::get<galactic::SeatAdmit>(wrong.payload).human_side = 2; refused(wrong, "another side is refused");
        wrong = join; ++std::get<galactic::SeatAdmit>(wrong.payload).lobby_slot; refused(wrong, "another lobby slot is refused");
        wrong = join; wrong.payload = galactic::SeatRejoin{}; refused(wrong, "another command is refused");
        expect(!peers.front().plan_seat_admission(9), "an unlisted faction is refused");
        expect(!peers.front().submit(join), "a peer still cannot submit an admission as a command");
        for (auto& peer : peers) check(peer.stage_seat_admission(join));
        expect(!peers.front().stage_seat_admission(join) && !peers.front().plan_seat_admission(2), "one admission per tick");
        expect(peers.front().state_sha256() == untouched && humans(peers.front()) == 2, "staging changes nothing before the tick runs");
        step_all();
        expect(humans(peers.front()) == 3 && seat_of(peers.front(), 13)->active && seat_of(peers.front(), 13)->human_side_id == 1
            && peers.front().galaxy().seat_control()->control.teams.size() == 1 && seat_of(peers.front(), ai_seat_of(2))->active,
            "the newcomer shares the faction and nothing else changes");
        // Tick 6: the newcomer plays, and the AI of faction 2 acts for the last time. Its orders for ticks 7 and 8 already wait.
        // (The galaxy is never paused here, so nothing but the inactive seat can refuse them.)
        const auto speed = [](const std::int64_t factor) { return galactic::SetSpeed{false, eawr::sim::math::Fixed::from_integer(factor).value()}; };
        const auto first_owner = owner_of(peers.front(), planet), second_owner = owner_of(peers.front(), second), third_owner = owner_of(peers.front(), third);
        const auto another = [](const galactic::PlayerId owner) { return owner == 4 ? galactic::PlayerId{3} : galactic::PlayerId{4}; };
        submit_all({{6, {13}, 1}, speed(2)});
        submit_all({{6, {ai_seat_of(2)}, 1}, galactic::DebugSetPlanetOwner{planet, another(first_owner)}});
        submit_all({{7, {ai_seat_of(2)}, 2}, galactic::DebugSetPlanetOwner{second, another(second_owner)}});
        submit_all({{8, {ai_seat_of(2)}, 3}, galactic::DebugSetPlanetOwner{third, another(third_owner)}});
        step_all();
        expect(peers.front().galaxy().clock().strategic_speed == speed(2).factor && owner_of(peers.front(), planet) == another(first_owner),
            "the newcomer's order and the AI's last order run");
        // Tick 7: a human takes the AI faction over, a second human side.
        const auto takeover = take(peers.front().plan_seat_admission(2));
        expect(takeover.key == galactic::CommandOrderKey{7, {14}, 0} && std::get<galactic::SeatAdmit>(takeover.payload).human_side == 2,
            "taking an AI faction opens the next side");
        for (auto& peer : peers) check(peer.stage_seat_admission(takeover));
        step_all();
        expect(controller(peers.front(), 2).kind == galactic::FactionControl::human && !seat_of(peers.front(), ai_seat_of(2))->active
            && controller(peers.front(), 2).state == std::vector<std::uint8_t>({3, 4, 5}), "the AI seat stops and keeps its state");
        const auto at_join = take(cp::save_game_checkpoint(peers.front(), cp::game_identities(config)));
        submit_all({{8, {14}, 1}, speed(1)});
        step_all();
        expect(owner_of(peers.front(), second) == second_owner && owner_of(peers.front(), third) == third_owner
            && owner_of(peers.front(), planet) == another(first_owner) && peers.front().galaxy().clock().strategic_speed == speed(1).factor,
            "the AI seat's waiting orders are refused, what it did before stays");
        // The seats behave like any other: the only human of faction 2 leaves, its AI wakes, and the seat can come back.
        submit_all({{9, {14}, 2}, galactic::SeatLeave{}}); step_all();
        expect(controller(peers.front(), 2).kind == galactic::FactionControl::ai && seat_of(peers.front(), ai_seat_of(2))->active, "the AI wakes again");
        submit_all({{10, {14}, 3}, galactic::SeatRejoin{}}); step_all();
        const auto late = take(cp::save_game_checkpoint(peers.front(), cp::game_identities(config)));
        for (const auto& [bytes, tick] : {std::pair{&at_join, std::size_t{8}}, std::pair{&late, std::size_t{11}}}) {
            auto loaded = take(cp::load_game_checkpoint(*bytes, cp::game_identities(config), load_options(), executor));
            expect(loaded.session.state_sha256() == hashes[tick - 1] && humans(loaded.session) == 4, "a save made after the joins loads with their seats");
            expect(take(cp::save_game_checkpoint(loaded.session, cp::game_identities(config))) == *bytes, "and is canonical");
            const auto replayed = take(cp::replay_game_checkpoint_for_testing(*bytes, cp::game_identities(config), load_options(), executor));
            expect(replayed.session.state_sha256() == hashes[tick - 1], "replaying the recording from the start reproduces both joins");
            while (loaded.session.completed_tick() < 11) {
                const auto now = loaded.session.completed_tick();
                if (now == 8) check(loaded.session.submit({{8, {14}, 1}, speed(1)}));
                if (now == 9) check(loaded.session.submit({{9, {14}, 2}, galactic::SeatLeave{}}));
                if (now == 10) check(loaded.session.submit({{10, {14}, 3}, galactic::SeatRejoin{}}));
                (void)take(loaded.session.step(executor));
                expect(loaded.session.state_sha256() == hashes[now], "a loaded game goes on like the running one");
            }
        }
        // The peer that came from the save at tick 5 dropped the history before it; its own save replays from that save.
        const auto window = take(cp::save_game_checkpoint(peers.back(), cp::game_identities(config)));
        const auto from_save = take(cp::replay_game_checkpoint_for_testing(window, cp::game_identities(config), load_options(), executor, before));
        expect(from_save.session.state_sha256() == hashes.back(), "replaying from the save before the join reproduces it");
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "every worker count gives the same hashes");
    }
    // The human cap counts departed seats, and a single-player game never admits anybody.
    const eawr::sim::InlineExecutor executor;
    auto full = take(campaign::GameSession::create(config));
    check(full.submit({{0, {2}, 1}, galactic::SeatLeave{}}));
    (void)take(full.step(executor));
    for (int join = 0; join < 6; ++join) {
        check(full.stage_seat_admission(take(full.plan_seat_admission(join % 2 == 0 ? 3 : 4))));
        (void)take(full.step(executor));
    }
    expect(humans(full) == 8 && full.galaxy().seat_control()->control.teams.size() == 3, "eight human seats on three sides, the departed one included");
    const auto ninth = full.plan_seat_admission(1);
    expect(!ninth && ninth.error().message.find("too_many_human_seats") != std::string::npos, "a ninth human seat is refused by name");
    // A row of the match's table that was passed over: it is never admitted afterwards, and a save made later loads and replays.
    auto passed = take(campaign::GameSession::create(config));
    check(passed.stage_seat_admission(take(passed.plan_seat_admission(1, {14}))));
    (void)take(passed.step(executor));
    expect(seat_of(passed, 14)->active && !passed.plan_seat_admission(1, {13}) && take(passed.plan_seat_admission(1)).key.seat == eawr::sim::SeatId{15}, "the next one comes after it");
    check(passed.submit({{1, {14}, 1}, galactic::SetSpeed{false, eawr::sim::math::Fixed::from_integer(2).value()}}));
    (void)take(passed.step(executor));
    const auto kept = take(cp::save_game_checkpoint(passed, cp::game_identities(config)));
    expect(take(cp::load_game_checkpoint(kept, cp::game_identities(config), load_options(), executor)).session.state_sha256() == passed.state_sha256()
        && take(cp::replay_game_checkpoint_for_testing(kept, cp::game_identities(config), load_options(), executor)).session.state_sha256() == passed.state_sha256(),
        "a save with a gap in the seats loads and replays");
    // Passed-over rows use up seat ids: past the last one a replay takes (eight above the setup's seats), nobody is seated.
    auto spent = take(campaign::GameSession::create(config));
    check(spent.stage_seat_admission(take(spent.plan_seat_admission(1, {20}))));
    (void)take(spent.step(executor));
    const auto beyond = spent.plan_seat_admission(1);
    expect(seat_of(spent, 20)->active && !beyond && beyond.error().message.find("no seat id is left") != std::string::npos
        && !spent.admit_human_seats(std::vector<galactic::PlayerId>{1}) && humans(spent) == 3, "a seat that a replay would refuse is refused by name");
    // The new person is lost again before the tick of its admission ran: admitted and left in one tick, and the AI plays on.
    auto lost = take(campaign::GameSession::create(config));
    for (int tick = 0; tick < 3; ++tick) (void)take(lost.step(executor));
    const auto brief = take(lost.plan_seat_admission(2));
    const galactic::GameCommand gone{{brief.key.tick, brief.key.seat, 1}, galactic::SeatLeave{}};
    expect(!lost.submit(gone), "a seat nobody is admitted to cannot leave");
    check(lost.stage_seat_admission(brief));
    expect(!lost.submit({gone.key, galactic::SetSpeed{false, eawr::sim::math::Fixed::from_integer(2).value()}})
        && !lost.submit({{brief.key.tick + 1, brief.key.seat, 1}, galactic::SeatLeave{}}), "before it is there a seat can only leave, in that tick");
    check(lost.submit(gone));
    (void)take(lost.step(executor));
    expect(seat_of(lost, brief.key.seat.value) && !seat_of(lost, brief.key.seat.value)->active && seat_of(lost, ai_seat_of(2))->active
        && controller(lost, 2).kind == galactic::FactionControl::ai, "the seat is there and empty, and the AI has its faction");
    (void)take(lost.step(executor));
    const auto after = take(cp::save_game_checkpoint(lost, cp::game_identities(config)));
    expect(take(cp::load_game_checkpoint(after, cp::game_identities(config), load_options(), executor)).session.state_sha256() == lost.state_sha256()
        && take(cp::replay_game_checkpoint_for_testing(after, cp::game_identities(config), load_options(), executor)).session.state_sha256() == lost.state_sha256(),
        "a save made afterwards loads and replays");
    auto named = take(campaign::GameSession::create(config));
    check(named.admit_human_seats(std::vector<galactic::PlayerId>{1, 1}, std::vector<eawr::sim::SeatId>{{14}, {16}}));
    expect(humans(named) == 4 && seat_of(named, 14) && seat_of(named, 16), "a base gets the seats by their number");
    auto alone = config; alone.networked_transport = false; alone.seats.erase(alone.seats.begin() + 1);
    const auto solo = take(campaign::GameSession::create(alone));
    expect(!solo.plan_seat_admission(1), "a single-player game admits nobody");
}

// Three peers play the amended game in lockstep: two saved humans share faction 1, a joiner shares it too (seat 13) and one
// takes over faction 2 (seat 14). Same-tick commands from the shared seats, a leave that leaves the faction to the others,
// the last human leaving so the AI takes over, and a rejoin by seat: every peer hashes the same on 1/2/4/8 workers.
void amended_lockstep() {
    const auto config = saved_setup();
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto bytes = saved_bytes(config, executor);
        const auto tick = 3ULL;
        const auto fixed = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
        const std::vector<galactic::GameCommand> commands{
            {{tick + 1, {1}, 1}, galactic::SetSpeed{false, fixed(1)}}, {{tick + 1, {13}, 1}, galactic::SetSpeed{false, fixed(2)}},
            {{tick + 2, {2}, 1}, galactic::SeatLeave{}},
            {{tick + 3, {1}, 2}, galactic::SeatLeave{}}, {{tick + 3, {13}, 2}, galactic::SeatLeave{}},
            {{tick + 4, {14}, 1}, galactic::SeatLeave{}},
            {{tick + 6, {13}, 3}, galactic::SeatRejoin{}}, {{tick + 6, {14}, 2}, galactic::SeatRejoin{}}};
        std::vector<campaign::GameSession> peers;
        for (std::uint32_t index = 0; index < 3; ++index) peers.push_back(resume(bytes, config, {1, 2}, executor).session);
        std::vector<std::string> hashes;
        // Every peer runs the same agreed command list in (tick, seat, sequence) order and must hash the same after every tick.
        for (std::uint64_t completed = tick; completed < 14; ++completed) {
            for (auto& peer : peers)
                for (const auto& command : commands)
                    if (command.key.tick == completed) check(peer.submit(command));
            for (auto& peer : peers) (void)take(peer.step(executor));
            for (const auto& peer : peers)
                expect(peer.state_sha256() == peers.front().state_sha256(), "every peer hashes the same after every tick");
            hashes.push_back(peers.front().state_sha256());
        }
        for (const auto& peer : peers) {
            expect(controller(peer, 1).kind == galactic::FactionControl::human && controller(peer, 2).kind == galactic::FactionControl::human,
                "after the rejoins both factions are human again on every peer");
            expect(humans(peer) == 4, "four human seats on every peer");
        }
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "every worker count gives the same hashes");
    }
}
// WGS-P10: a faction no human had is taken over in a loaded campaign with per-player views. The newcomer gets the view and the discovery
// service every human has, on every peer and worker count, and a save of that game keeps them.
void joiner_has_a_view() {
    auto config = saved_setup();
    auto& observer = config.observer.emplace();
    observer.human_observers = {1};
    for (const auto& player : config.players) {
        galactic::ObserverPlayer row; row.player = player.player_id; row.ai = player.player_id != 1; row.minimum_visible_base_level = 1;
        observer.players.push_back(row);
    }
    for (const auto& planet : config.planets) {
        galactic::ObserverPlanet row; row.planet = planet.id;
        row.allegiance = row.target_owner = row.current_owner = row.current_controller = planet.owner;
        observer.planets.push_back(row);
    }
    std::set<std::uint64_t> types;
    for (const auto& fleet : config.fleets) for (const auto& member : fleet.members) types.insert(member.type);
    for (const auto type : types) { galactic::ObserverType row; row.type = type; observer.types.push_back(row); }
    const std::vector<galactic::ObserverHome> homes{{1, std::nullopt}};
    check(galactic::initialize_campaign_observers(config, homes));
    const auto owned = [&](const std::uint32_t player) {
        return std::count_if(config.planets.begin(), config.planets.end(), [&](const auto& row) { return row.owner == player; }); };
    expect(owned(2) > 0, "the taken-over faction owns a planet");
    const auto discovered = [](const campaign::GameSession& game, const std::uint32_t player) {
        const auto view = game.galaxy().view_snapshot({player});
        return view ? std::count_if(view->observations().begin(), view->observations().end(), [](const auto& row) { return row.discovered; }) : -1; };
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto bytes = saved_bytes(config, executor);
        auto unchanged = resume(bytes, config, {1}, executor).session;
        expect(!unchanged.galaxy().view_snapshot({2}) && unchanged.galaxy().snapshot()->observer()->human_observers == std::vector<std::uint32_t>{1},
            "a joiner on a faction that has humans adds no view");
        auto host = resume(bytes, config, {2, 2}, executor).session;
        auto guest = resume(bytes, config, {2, 2}, executor).session;
        const auto view = host.galaxy().view_snapshot({2});
        expect(view && view->view_player() == 2, "the joiner's faction has a view before the first tick");
        if (!view) return;
        expect(discovered(host, 2) == 0, "before the first tick the joiner has discovered nothing: the viewer waits with its start selection");
        const auto& table = *host.galaxy().snapshot()->observer();
        expect(table.human_observers == std::vector<std::uint32_t>({1, 2}) && !table.players[1].ai && table.players[2].ai,
            "the faction observes as a human once, the other AI factions stay as they were");
        expect(!host.galaxy().view_snapshot({3}), "an AI faction still has no view");
        std::vector<std::string> hashes{host.state_sha256()};
        for (int tick = 0; tick < 4; ++tick) {
            (void)take(host.step(executor)); (void)take(guest.step(executor));
            expect(host.state_sha256() == guest.state_sha256(), "both peers hash the same after every tick");
            hashes.push_back(host.state_sha256());
        }
        expect(discovered(host, 2) >= owned(2), "the joiner's own planets are discovered");
        const auto again = take(cp::save_game_checkpoint(host, cp::game_identities(config)));
        auto loaded = take(cp::load_game_checkpoint(again, cp::game_identities(config), load_options(), executor));
        expect(loaded.session.state_sha256() == host.state_sha256() && discovered(loaded.session, 2) == discovered(host, 2),
            "a save of the amended game keeps the joiner's view");
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "every worker count gives the same hashes with a joiner's view");
    }
}
using eawr::sim::math::Fixed;
Fixed f(const std::int64_t value) { return take(Fixed::from_integer(value)); }
// The four factions with a production service: every planet offers one type, 100 credits and 5 seconds. `pay_as_you_go`: the campaign
// constant for humans. `factor`: the difficulty's credit multiplier of the AI factions.
galactic::GalacticSetup buying_setup(const bool pay_as_you_go, const Fixed factor = f(1)) {
    auto config = saved_setup();
    config.fleet_control = galactic::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
    config.player_economy.emplace(); config.fiscal = galactic::FiscalSetup{f(100000), {}, {}}; config.production.emplace();
    config.production->maximum_human_queue = 5;
    config.rules.fiscal_cycle_frames = 3000; config.rules.maximum_fleet_movement_distance = f(10000);
    for (const auto& player : config.players) {
        const bool human = player.player_id == 1;
        config.player_economy->players.push_back({player.player_id, f(1000), f(100000), 2, 5});
        config.fiscal->players.push_back({player.player_id, true, human ? f(1) : factor});
        config.production->players.push_back({player.player_id, human, !human || pay_as_you_go, human, f(50), f(0), {}, {}, {}, {}});
    }
    for (const auto& planet : config.planets) {
        config.fiscal->planets.push_back({planet.id, f(0)});
        galactic::PlanetProduction row; row.planet = planet.id; row.target_owner = row.starbase_owner = row.ground_occupier = planet.owner;
        row.space_level = 1; row.maximum_space_level = 5; row.ground_slots = row.space_slots = 3; row.maximum_ground_forces = 10;
        row.enabled = row.surface_accessible = true;
        galactic::ProductionOffer type; type.type = 1000; type.price = type.authored_price = f(100); type.seconds = f(5); type.tech = 2; type.population = f(1);
        type.affiliated = type.direct_build_allowed = true;
        row.offers.push_back(type); config.production->planets.push_back(row);
    }
    return config;
}
galactic::PlanetId home_of(const galactic::GalacticSetup& config, const std::uint32_t player) {
    return std::find_if(config.planets.begin(), config.planets.end(), [&](const auto& row) { return row.owner == player; })->id;
}
galactic::ProductionPlayer policy(const campaign::GameSession& game, const std::uint32_t player) {
    const auto& rows = game.galaxy().snapshot()->production()->players;
    return *std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.player == player; });
}
std::vector<galactic::ProductionEntry> queue_at(const campaign::GameSession& game, const galactic::PlanetId planet) {
    const auto& rows = game.galaxy().snapshot()->production()->planets;
    return std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.planet == planet; })->queues[0];
}
Fixed credits_of(const campaign::GameSession& game, const std::uint32_t player) {
    const auto& rows = game.galaxy().snapshot()->player_economy()->players;
    return std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.player == player; })->credits;
}
galactic::ProductionCommand order_at(const galactic::PlanetId planet, const galactic::ProductionAction action) {
    return {planet, 1000, action, galactic::ProductionDomain::ground, 0, {}};
}
// Whoever takes a faction the AI began with, as a save loads, buys with it under a human's rules, and the AI has its own again when the last
// human has left. `pay_as_you_go`: the campaign constant. With it work under way still has bills; none of a human's may reach the AI, whose
// ledger does not know them (this session has no ledger at all, so such a bill would end the tick).
void taken_faction_buys() {
    for (const bool pay_as_you_go : {false, true}) {
        const auto config = buying_setup(pay_as_you_go);
        const auto home = home_of(config, 2);
        const auto queue = [&](const campaign::GameSession& game) { return queue_at(game, home); };
        const auto credits = [](const campaign::GameSession& game) { return credits_of(game, 2); };
        const auto buy = order_at(home, galactic::ProductionAction::buy);
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto bytes = saved_bytes(config, executor);
            auto untouched = resume(bytes, config, {1}, executor).session; // an extra human on the faction that has humans
            (void)take(untouched.step(executor));
            expect(!policy(untouched, 2).human && policy(untouched, 2).pay_as_you_go && !policy(untouched, 2).uses_population_cap
                && policy(untouched, 1).human && policy(untouched, 1).pay_as_you_go == pay_as_you_go, "a faction nobody takes keeps its rules");
            auto game = resume(bytes, config, {2}, executor).session; // seat 13 takes faction 2
            std::vector<std::string> hashes;
            const auto step = [&] { (void)take(game.step(executor)); hashes.push_back(game.state_sha256()); };
            const auto kept = [&](const char* what) {
                const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
                auto loaded = take(cp::load_game_checkpoint(saved, cp::game_identities(config), load_options(), executor));
                expect(loaded.session.state_sha256() == game.state_sha256()
                    && take(cp::save_game_checkpoint(loaded.session, cp::game_identities(config))) == saved, what);
                const auto replayed = take(cp::replay_game_checkpoint_for_testing(saved, cp::game_identities(config), load_options(), executor, bytes));
                expect(replayed.session.state_sha256() == game.state_sha256(), what);
            };
            step();
            expect(policy(game, 2).human && policy(game, 2).pay_as_you_go == pay_as_you_go && policy(game, 2).uses_population_cap,
                "a human's rules from the takeover on");
            expect(!policy(game, 3).human && policy(game, 3).pay_as_you_go, "the other AI factions keep theirs");
            check(game.submit({{game.completed_tick(), {13}, 1}, buy})); step();
            expect(queue(game).size() == 1 && queue(game).front().builder == 2 && queue(game).front().pay_as_you_go == pay_as_you_go,
                "what the new person orders is built");
            expect(pay_as_you_go ? credits(game) > f(900) : credits(game) == f(900), "and paid the way a human pays");
            kept("a save of the taken faction loads and replays");
            step();
            check(game.submit({{game.completed_tick(), {13}, 2}, galactic::SeatLeave{}})); step();
            expect(!policy(game, 2).human && policy(game, 2).pay_as_you_go && !policy(game, 2).uses_population_cap,
                "the AI's rules again after the last human, without a census too");
            expect(queue(game).size() == 1 && !queue(game).front().pay_as_you_go && credits(game) > f(899) && credits(game) < f(901),
                "the work goes on and is paid");
            kept("a save after the last human has left loads and replays");
            for (int tick = 0; tick < 4; ++tick) step();
            check(game.submit({{game.completed_tick(), {13}, 3}, galactic::SeatRejoin{}})); step();
            expect(policy(game, 2).human && policy(game, 2).pay_as_you_go == pay_as_you_go, "and a human's when that person returns");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "every worker count gives the same hashes");
        }
    }
}
// Hot join A4: the same for a faction taken in the RUNNING game (WGS-P12): its admission is a prologue command of the tick, not of a load.
void running_takeover_buys() {
    for (const bool pay_as_you_go : {false, true}) {
        const auto config = buying_setup(pay_as_you_go);
        const auto home = home_of(config, 2);
        const auto buy = order_at(home, galactic::ProductionAction::buy);
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = take(campaign::GameSession::create(config));
            std::vector<std::string> hashes;
            const auto step = [&] { (void)take(game.step(executor)); hashes.push_back(game.state_sha256()); };
            const auto kept = [&](const char* what) {
                const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
                auto loaded = take(cp::load_game_checkpoint(saved, cp::game_identities(config), load_options(), executor));
                expect(loaded.session.state_sha256() == game.state_sha256()
                    && take(cp::save_game_checkpoint(loaded.session, cp::game_identities(config))) == saved, what);
                const auto replayed = take(cp::replay_game_checkpoint_for_testing(saved, cp::game_identities(config), load_options(), executor));
                expect(replayed.session.state_sha256() == game.state_sha256(), what);
            };
            step();
            expect(!policy(game, 2).human && policy(game, 2).pay_as_you_go && !policy(game, 2).uses_population_cap, "running: the AI's rules at first");
            check(game.stage_seat_admission(take(game.plan_seat_admission(2)))); step();
            expect(policy(game, 2).human && policy(game, 2).pay_as_you_go == pay_as_you_go && policy(game, 2).uses_population_cap,
                "running: a human's rules from the takeover on");
            check(game.submit({{game.completed_tick(), {13}, 1}, buy})); step();
            const auto ordered = queue_at(game, home);
            expect(ordered.size() == 1 && ordered.front().builder == 2 && ordered.front().pay_as_you_go == pay_as_you_go,
                "running: what the new person orders is built");
            expect(pay_as_you_go ? credits_of(game, 2) > f(900) : credits_of(game, 2) == f(900), "running: and paid the way a human pays");
            kept("running: a save of the taken faction loads and replays");
            check(game.submit({{game.completed_tick(), {13}, 2}, galactic::SeatLeave{}})); step();
            const auto left = queue_at(game, home);
            expect(!policy(game, 2).human && policy(game, 2).pay_as_you_go, "running: the AI's rules again after the last human");
            expect(left.size() == 1 && !left.front().pay_as_you_go && credits_of(game, 2) > f(899) && credits_of(game, 2) < f(901),
                "running: the work goes on and is paid");
            kept("running: a save after the last human has left loads and replays");
            check(game.submit({{game.completed_tick(), {13}, 3}, galactic::SeatRejoin{}})); step();
            expect(policy(game, 2).human && policy(game, 2).pay_as_you_go == pay_as_you_go, "running: and a human's when that person returns");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, "running: every worker count gives the same hashes");
        }
    }
}
// A market hero of faction 2 over a planet of faction 1 that sells one item of tech 3 for 100, three times as much when it is uncommon. By a
// human's rule (WGEP-100) the highest tech of the others counts (3, the neutral player's): 100. By the AI's it is the seller's (2): 300.
galactic::GalacticSetup market_setup(const bool second_human) {
    auto config = ability_fixture::base_setup(false);
    config.networked_transport = true;
    config.seats.clear();
    config.seats.push_back({{1}, 1, galactic::SeatKind::human, 0, true, 1});
    if (second_human) config.seats.push_back({{3}, 2, galactic::SeatKind::human, 1, true, 2});
    for (const std::uint32_t player : {1U, 2U})
        config.seats.push_back({{ai_seat_of(player)}, player, galactic::SeatKind::ai, 0, player == 2 && !second_human, 0});
    auto& control = config.seat_control.emplace();
    control.teams.push_back({1, {1}, false});
    if (second_human) control.teams.push_back({2, {3}, false});
    for (const std::uint32_t player : {1U, 2U, 3U})
        control.controllers.push_back({player, player == 1 || (player == 2 && second_human) ? galactic::FactionControl::human
            : galactic::FactionControl::ai, galactic::FactionControl::ai, {1, 2}, {3, 4, 5}});
    auto& buyer = config.production->players[1];
    buyer.human = buyer.uses_population_cap = second_human; buyer.pay_as_you_go = !second_human;
    config.player_economy->players[2].current_tech = 3;
    auto& market = *config.economy_corruption;
    market.multiplayer = true; market.players[1].human = second_human;
    market.items.front().tech = 3; market.items.front().uncommon_multiplier = ability_fixture::whole(3);
    auto& observer = ability_fixture::add_observer(config, 1, {1000});
    observer.solo_reference_human = 0; observer.players[1].ai = !second_human;
    if (second_human) observer.human_observers = {1, 2};
    return config;
}
// Hot join: whoever takes a faction in the running game meets the black market as somebody who had it from the start: the same offers, price,
// account and goods, on every peer and worker count. A menu the last controller prepared is gone, and its offer cannot be bought any more.
void taken_faction_black_market() {
    const auto config = market_setup(false), human_config = market_setup(true);
    const auto hero = config.fleets[1].members[0].id, planet = config.planets[0].id;
    const galactic::CommandPayload prepare = galactic::PrepareGalacticAbility{hero, planet, galactic::AbilityKind::black_market};
    const auto offers = [](const campaign::GameSession& game) { return game.galaxy().ability_state()->preparations.size(); };
    const auto offered = [](const campaign::GameSession& game) { return galactic::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0); };
    const auto buyer = [](const campaign::GameSession& game) { return game.galaxy().economy_corruption()->players.at(1); };
    const auto shown = [](const campaign::GameSession& game) {
        const auto view = game.galaxy().view_snapshot({2});
        if (!view) throw std::runtime_error("faction 2 has no view");
        return std::vector<galactic::ObservedBlackMarketMenu>(view->black_market_menus().begin(), view->black_market_menus().end());
    };
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers), other(workers == 8U ? 1U : 8U);
        auto from_start = take(campaign::GameSession::create(human_config));
        check(from_start.submit({{0, {3}, 1}, prepare})); (void)take(from_start.step(executor));
        expect(offers(from_start) == 1 && offered(from_start).price == f(100), "market: a human from the start is offered the item at a human's price");
        check(from_start.submit({{1, {3}, 2}, galactic::ExecutePreparedAbility{offered(from_start)}})); (void)take(from_start.step(executor));
        expect(credits_of(from_start, 2) == f(900) && buyer(from_start).unlocks.contains(91), "market: and buys it");

        auto game = take(campaign::GameSession::create(config)), peer = take(campaign::GameSession::create(config));
        std::vector<std::string> hashes;
        const auto step = [&] {
            (void)take(game.step(executor)); (void)take(peer.step(other));
            hashes.push_back(game.state_sha256());
            expect(peer.state_sha256() == hashes.back(), "market: every seat has the same state after every tick");
        };
        std::map<std::uint32_t, std::uint64_t> sequences;
        const auto send = [&](const std::uint32_t seat, const galactic::CommandPayload& payload) {
            const galactic::GameCommand command{{game.completed_tick(), {seat}, ++sequences[seat]}, payload};
            check(game.submit(command)); check(peer.submit(command)); step();
        };
        const auto kept = [&](const char* what) {
            const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
            auto loaded = take(cp::load_game_checkpoint(saved, cp::game_identities(config), load_options(), executor));
            expect(loaded.session.state_sha256() == game.state_sha256()
                && take(cp::save_game_checkpoint(loaded.session, cp::game_identities(config))) == saved, what);
            const auto replayed = take(cp::replay_game_checkpoint_for_testing(saved, cp::game_identities(config), load_options(), executor));
            expect(replayed.session.state_sha256() == game.state_sha256(), what);
        };
        send(ai_seat_of(2), prepare);
        expect(!buyer(game).human && offers(game) == 1 && offered(game).price == f(300), "market: the AI's menu has the AI's price");
        const auto left_over = offered(game);
        const auto admission = take(game.plan_seat_admission(2));
        const auto newcomer = admission.key.seat.value;
        check(game.stage_seat_admission(admission)); check(peer.stage_seat_admission(admission)); step();
        expect(buyer(game).human && offers(game) == 0 && game.galaxy().economy_corruption()->menus.empty() && shown(game).empty(),
            "market: the AI's menu does not reach the new person");
        send(newcomer, galactic::ExecutePreparedAbility{left_over});
        expect(credits_of(game, 2) == f(1000) && buyer(game).unlocks.empty(), "market: nothing can be bought at the AI's price");
        send(newcomer, prepare);
        expect(offers(game) == 1 && offered(game).price == f(100), "market: the new person is offered the item at a human's price");
        const auto menu = shown(game);
        expect(menu.size() == 1 && menu.front().buyer == hero && menu.front().offers.size() == 1 && menu.front().offers.front().price == f(100)
            && menu.front().offers.front().affordable, "market: and sees that menu");
        send(newcomer, galactic::ExecutePreparedAbility{offered(game)});
        expect(credits_of(game, 2) == credits_of(from_start, 2) && buyer(game) == buyer(from_start),
            "market: the purchase leaves the account and the goods of a human from the start");
        kept("market: a save after the purchase loads and replays");
        // The person leaves with a menu open: the AI gets the goods and no human's offer, and the person finds none of the AI's.
        send(newcomer, prepare);
        send(newcomer, galactic::SeatLeave{});
        expect(!buyer(game).human && offers(game) == 0 && buyer(game).unlocks.contains(91), "market: the AI keeps the goods and gets no human's offer");
        send(ai_seat_of(2), prepare);
        expect(offers(game) == 1 && offered(game).price == f(300), "market: the AI has its own price again");
        send(newcomer, galactic::SeatRejoin{});
        expect(buyer(game).human && offers(game) == 0 && shown(game).empty(), "market: the returning person finds no menu of the AI");
        send(newcomer, prepare);
        expect(offers(game) == 1 && offered(game).price == f(100) && offered(game).owned && shown(game).size() == 1, "market: and is offered a human's price again");
        kept("market: a save after the return loads and replays");
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "market: every worker count gives the same hashes");
    }
}
// What Player.Is_Human answers in a plot's script: each entry of Log is a change, upper case for a faction that is human (A: 1, B: 2).
constexpr const char* human_script = R"LUA(
Log = ""
function Base_Definitions() end
function main()
    local before = ""
    while true do
        local now = "a"
        if Find_Player("Alpha").Is_Human() then now = "A" end
        if Find_Player("Beta").Is_Human() then now = now .. "B" else now = now .. "b" end
        if now ~= before then Log = Log .. now .. ";" end
        before = now
        coroutine.yield(true)
    end
end
)LUA";
// Hot join: the story scripts see a faction as human while a person controls it, whoever had it at the campaign's start: on every peer
// and worker count, after a load as well.
void taken_faction_is_human_to_story_scripts() {
    namespace auth = eawr::script::authoritative;
    namespace story = galactic::story;
    const auto config = saved_setup();
    const auto root = std::filesystem::temp_directory_path() / "eawr-takeover-is-human";
    std::filesystem::create_directories(root / "scripts" / "story");
    std::ofstream(root / "scripts" / "story" / "Human_Script.lua", std::ios::binary) << human_script;
    eawr::vfs::MountSpec mount; mount.layer_id = "takeover-is-human"; mount.data_root = root;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    story::SubPlotDef plot; plot.name = "Human.xml"; plot.owner = 1; plot.script = "Human_Script";
    const std::vector<story::SubPlotDef> plots{plot};
    const auto content = take(campaign::GalacticStoryScripts::load(files, plots));
    story::Config names; names.factions = {{"ALPHA", 1}, {"BETA", 2}};
    campaign::GalacticStoryPlayers players;
    players.factions = {"Alpha", "Beta"};
    players.players = {{1, "Alpha", "Normal", true}, {2, "Beta", "Normal", false}};
    auth::SessionConfig clock; clock.seed = config.seed; clock.galactic_clock = true; clock.tick_duration = {1, 30};

    struct Machine { std::optional<campaign::GameSession> game; }; // the scripts read the world of the game they run in
    const auto schedulers = [&](const Machine& machine, const std::shared_ptr<campaign::GalacticStoryLink>& link) {
        return std::pair{take(auth::ScriptScheduler::create(clock, {})), take(campaign::create_galactic_story_scheduler(*content, clock, true, players,
            [&machine]() -> std::shared_ptr<const galactic::GalacticSnapshot> { return machine.game ? machine.game->galaxy().snapshot() : nullptr; },
            {}, link))};
    };
    const auto start = [&](Machine& machine, const campaign::GameRecording* recording = nullptr) {
        const auto link = std::make_shared<campaign::GalacticStoryLink>();
        auto [ai, scripts] = schedulers(machine, link);
        std::vector<std::string> notes;
        check(campaign::start_galactic_story_scripts(scripts, *content, notes));
        expect(notes.empty(), "is human: the script starts");
        machine.game.emplace(take(recording ? campaign::GameSession::from_recording(*recording, {}) : campaign::GameSession::create(config)));
        check(machine.game->install_story(names, {{1, "plot.xml"}}, plots));
        check(machine.game->install_galactic_scripts(std::move(ai), std::move(scripts)));
        machine.game->bind_story_scripts(content);
        check(machine.game->connect_story_link(link));
    };
    const auto log = [&](Machine& machine) {
        const auto value = take(machine.game->galactic_scripts()->story_scheduler().read_global(content->find("Human.xml")->instance, "Log"));
        const auto* text = value ? std::get_if<std::string>(&value->data) : nullptr;
        return text ? *text : std::string("no log");
    };
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers), other(workers == 8U ? 1U : 8U);
        Machine host, peer, loaded;
        start(host); start(peer);
        std::vector<std::string> hashes;
        const auto step = [&] {
            for (int tick = 0; tick < 2; ++tick) {
                (void)take(host.game->step(executor)); (void)take(peer.game->step(other));
                hashes.push_back(host.game->state_sha256());
                expect(peer.game->state_sha256() == hashes.back(), "is human: every seat has the same state after every tick");
                if (!loaded.game) continue;
                (void)take(loaded.game->step(other));
                expect(loaded.game->state_sha256() == hashes.back(), "is human: a loaded game runs on like the one that was saved");
            }
        };
        std::map<std::uint32_t, std::uint64_t> sequences;
        const auto send = [&](const std::uint32_t seat, const galactic::CommandPayload& payload) {
            const galactic::GameCommand command{{host.game->completed_tick(), {seat}, ++sequences[seat]}, payload};
            for (auto* machine : {&host, &peer, &loaded}) if (machine->game) check(machine->game->submit(command));
            step();
        };
        const auto answers = [&](const std::string& expected, const char* what) {
            for (auto* machine : {&host, &peer, &loaded}) if (machine->game)
                expect(log(*machine) == expected, std::string("is human: ") + what + ": " + log(*machine));
        };
        step();
        answers("Ab;", "the setup's seats at first");
        const auto admission = take(host.game->plan_seat_admission(2));
        const auto newcomer = admission.key.seat.value;
        check(host.game->stage_seat_admission(admission)); check(peer.game->stage_seat_admission(admission)); step();
        answers("Ab;AB;", "the faction a person took over");
        // A game loaded from here knows it from the save: what its setup says about faction 2 has not changed.
        const auto identities = cp::game_identities(config);
        const auto saved = take(cp::save_game_checkpoint(*host.game, identities));
        auto options = load_options();
        const auto link = std::make_shared<campaign::GalacticStoryLink>();
        options.configure_session = [&](campaign::GameSession& fresh) {
            auto installed = fresh.install_story(names, {{1, "plot.xml"}}, plots);
            if (installed) fresh.bind_story_scripts(content);
            return installed;
        };
        options.galactic_scripts = [&] {
            return eawr::core::Result<cp::GameLoadOptions::GalacticSchedulers>::success(schedulers(loaded, link));
        };
        options.configure_native_ai = [&](campaign::GameSession& fresh) { return fresh.connect_story_link(link); };
        auto restored = take(cp::load_game_checkpoint(saved, identities, options, executor));
        loaded.game.emplace(std::move(restored.session));
        expect(loaded.game->state_sha256() == host.game->state_sha256(), "is human: the save loads");
        step();
        answers("Ab;AB;", "and nothing changes by loading");
        send(newcomer, galactic::SeatLeave{});
        answers("Ab;AB;Ab;", "the computer has the faction again");
        send(newcomer, galactic::SeatRejoin{});
        answers("Ab;AB;Ab;AB;", "the person is back");
        send(1, galactic::SeatLeave{});
        answers("Ab;AB;Ab;AB;", "a faction somebody still plays stays human");
        send(2, galactic::SeatLeave{});
        answers("Ab;AB;Ab;AB;aB;", "a faction that began human and that everybody left");
        send(1, galactic::SeatRejoin{});
        answers("Ab;AB;Ab;AB;aB;AB;", "until one of them returns");
        // The recording holds the admission as the prologue of its tick, so the scripts of a replay get the same answers at the same ticks.
        const auto recording = host.game->recording();
        Machine replayed;
        start(replayed, &recording);
        for (std::size_t tick = 0; tick < hashes.size(); ++tick) {
            (void)take(replayed.game->step(other));
            expect(replayed.game->state_sha256() == hashes[tick], "is human: a replay has the same state after every tick");
        }
        expect(log(replayed) == log(host), "is human: a replay answers like the game: " + log(replayed));
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "is human: every worker count gives the same hashes");
    }
}
// The object scripts ask their world host: who controls the faction counts, not what the script's player table was set up with. Without
// the seat-control policy that table answers.
void object_scripts_see_who_controls_a_faction() {
    namespace auth = eawr::script::authoritative;
    const eawr::sim::InlineExecutor executor;
    const std::vector<std::pair<galactic::GalacticSetup, bool>> worlds{{market_setup(true), true}, {market_setup(false), false},
        {ability_fixture::base_setup(false), false}};
    for (const auto& [config, human] : worlds) {
        auto world = take(galactic::GalacticSession::create(config));
        campaign::GalacticStoryPlayers players;
        const bool table = config.seat_control && !human; // the opposite of the controller, where there is one
        players.players = {{1, "Alpha", "Normal", true}, {2, "Beta", "Normal", table}};
        auth::SessionConfig clock; clock.galactic_clock = true;
        auth::ModuleManifest modules;
        check(modules.add("Owner.lua", "function main() if Beta().Is_Human() then Answer = 'human' else Answer = 'computer' end end\nCreate_Thread('main')\n"));
        auto scripts = take(auth::ScriptScheduler::create(clock, std::move(modules)));
        check(campaign::register_galactic_object_bindings(scripts, players));
        check(scripts.register_binding("Beta", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_player, 2}}});
        }));
        check(scripts.set_immediate_effect_host(campaign::make_galactic_world_immediate_host(world, {}, 32), 1));
        check(scripts.create_instance(7, "Owner.lua"));
        auth::ServiceOptions options; options.time_tick = 1;
        const auto report = take(scripts.service(executor, options));
        const auto value = take(scripts.read_global(7, "Answer"));
        const auto* answer = value ? std::get_if<std::string>(&value->data) : nullptr;
        expect(report.diagnostics.empty() && answer && *answer == (human ? "human" : "computer"),
            "is human: an object script sees who controls the faction: " + (answer ? *answer : std::string("no answer")));
    }
}
// The last human leaves with work still being paid for. An order the account covers is paid and goes on; one it cannot cover is cancelled
// with what was paid for it. Nobody gets more back than was paid, and no bill is left for the AI.
void unpaid_orders_at_departure() {
    struct Case { std::int64_t credits; std::size_t kept; const char* what; };
    const auto near = [](const Fixed value, const Fixed wanted) { // the bills of single frames round down
        return value.raw() <= wanted.raw() + Fixed::scale / 1000 && value.raw() >= wanted.raw() - Fixed::scale / 1000; };
    for (const auto& sample : {Case{0, 0, "nothing paid"}, Case{50, 0, "a part paid, the rest not covered"},
             Case{130, 1, "the first order covered, the waiting one not"}, Case{1000, 2, "both covered"}}) {
        auto config = buying_setup(true, f(2)); // the AI's factor must not touch a human's refund either
        config.player_economy->players[1].credits = f(sample.credits);
        const auto home = home_of(config, 2);
        const std::string what = std::string("unpaid orders, ") + sample.what + ": ";
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto bytes = saved_bytes(config, executor);
            auto game = resume(bytes, config, {2}, executor).session;
            std::vector<std::string> hashes; std::uint64_t sequence{}; std::size_t cancelled{};
            const auto step = [&] {
                (void)take(game.step(executor)); hashes.push_back(game.state_sha256());
                for (const auto& event : game.galaxy().snapshot()->events())
                    if (event.kind == galactic::GalacticEventKind::production_cancelled) { ++cancelled; expect(event.subject == home && event.value == 1000, what + "the notice names the planet and the type"); }
            };
            const auto send = [&](galactic::CommandPayload payload) {
                check(game.submit({{game.completed_tick(), {13}, ++sequence}, std::move(payload)})); step(); };
            step();
            send(order_at(home, galactic::ProductionAction::buy)); send(order_at(home, galactic::ProductionAction::buy));
            for (int tick = 0; tick < 30; ++tick) step();
            const auto before = queue_at(game, home);
            expect(before.size() == 2 && before[0].pay_as_you_go && before[1].pay_as_you_go && cancelled == 0, what + "two orders on the way");
            expect(sample.credits == 0 ? credits_of(game, 2) == f(0) : credits_of(game, 2) < f(sample.credits - 10), what + "the first is being paid for");
            send(galactic::SeatLeave{});
            const auto after = queue_at(game, home);
            expect(after.size() == sample.kept && cancelled == 2 - sample.kept, what + "the orders the account covers are kept, the others end with their notice");
            expect(std::none_of(after.begin(), after.end(), [](const auto& entry) { return entry.pay_as_you_go; }), what + "no bill is left for the AI");
            expect(near(credits_of(game, 2), f(sample.credits - 100 * static_cast<std::int64_t>(sample.kept))), what + "a kept order costs its price, a cancelled one nothing");
            const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
            const auto loaded = take(cp::load_game_checkpoint(saved, cp::game_identities(config), load_options(), executor));
            const auto replayed = take(cp::replay_game_checkpoint_for_testing(saved, cp::game_identities(config), load_options(), executor, bytes));
            expect(loaded.session.state_sha256() == game.state_sha256() && replayed.session.state_sha256() == game.state_sha256(), what + "the save loads and replays");
            send(galactic::SeatRejoin{});
            while (!queue_at(game, home).empty()) {
                const auto size = queue_at(game, home).size();
                send(order_at(home, galactic::ProductionAction::cancel_index));
                if (queue_at(game, home).size() >= size) { expect(false, what + "the returning human cancels"); break; }
            }
            expect(near(credits_of(game, 2), f(sample.credits)), what + "a returning human gets back what was paid and no more");
            if (reference.empty()) reference = hashes;
            expect(hashes == reference, what + "every worker count gives the same hashes");
        }
    }
}
// WGEP-16/46: the difficulty's credit factor is a computer player's. A human who took its faction gets refunds and income as they are, and the
// factor is the AI's again after the last human has left.
void taken_faction_credits() {
    const eawr::sim::InlineExecutor executor;
    auto config = buying_setup(false, f(2));
    for (auto& planet : config.fiscal->planets) planet.credits = f(30);
    config.rules.fiscal_cycle_frames = 6;
    const auto home = home_of(config, 2);
    const auto bytes = saved_bytes(config, executor);
    auto taken = resume(bytes, config, {2}, executor).session;
    auto untouched = resume(bytes, config, {1}, executor).session;
    expect(credits_of(taken, 2) == credits_of(untouched, 2), "both games begin with the same account");
    const auto start = credits_of(taken, 2);
    for (int tick = 0; tick < 12; ++tick) { (void)take(taken.step(executor)); (void)take(untouched.step(executor)); }
    const auto human = credits_of(taken, 2).raw() - start.raw(), computer = credits_of(untouched, 2).raw() - start.raw();
    expect(human > 0 && computer == 2 * human, "a human's income is not multiplied, the AI's is");
    expect(credits_of(taken, 3) == credits_of(untouched, 3), "another AI faction keeps its factor");
    expect(taken.galaxy().credit_multiplier(2) == f(1) && taken.galaxy().credit_multiplier(3) == f(2) && untouched.galaxy().credit_multiplier(2) == f(2),
        "the factor follows who plays the faction");

    config.rules.fiscal_cycle_frames = 3000;
    auto game = resume(saved_bytes(config, executor), config, {2}, executor).session;
    std::uint64_t sequence{};
    const auto send = [&](galactic::CommandPayload payload) {
        check(game.submit({{game.completed_tick(), {13}, ++sequence}, std::move(payload)})); (void)take(game.step(executor)); };
    (void)take(game.step(executor));
    const auto balance = credits_of(game, 2);
    send(order_at(home, galactic::ProductionAction::buy));
    expect(credits_of(game, 2).raw() == balance.raw() - f(100).raw(), "the order is paid in full");
    send(order_at(home, galactic::ProductionAction::cancel_index));
    expect(queue_at(game, home).empty() && credits_of(game, 2) == balance, "and its refund is what was paid");
    send(galactic::SeatLeave{});
    expect(game.galaxy().credit_multiplier(2) == f(2), "the AI has its factor back after the last human");
    send(galactic::SeatRejoin{});
    expect(game.galaxy().credit_multiplier(2) == f(1), "and a returning human none again");
}
namespace foc = eawr::script::foc;
namespace ga = foc::galactic_ai;
namespace auth = eawr::script::authoritative;
// The native AI's state with its real purchase and funding owners for faction 2; the other owners hold nothing. The AI's credit factor is two.
struct EmptyOwner final : ga::StateContributor {
    explicit EmptyOwner(std::string value) : name(std::move(value)) {}
    std::string name;
    eawr::core::Result<ga::NativeState> capture() const override {
        ga::NativeState state; state.components[name] = {1};
        return eawr::core::Result<ga::NativeState>::success(std::move(state));
    }
    eawr::core::Result<void> restore(const ga::NativeState&) override { return eawr::core::Result<void>::success(); }
    eawr::core::Result<std::string> state_hash() const override { return eawr::core::Result<std::string>::success(name); }
};
struct NativeAi {
    galactic::GalacticSession* world{};
    std::shared_ptr<foc::ai::GalacticFunding> funding;
    std::shared_ptr<ga::NativeActions> actions;
    // An order of the AI itself, paid from its ledger.
    eawr::sim::EntityId order(const galactic::PlanetId planet, const std::uint64_t goal) {
        check(funding->reserve(2, {goal, 1, f(100), {}, {}, {}}));
        ga::ActionRequest request; request.kind = ga::ActionKind::produce; request.player = 2; request.target = planet; request.type = 1000;
        const auto accepted = take(actions->admit_paid(request, goal));
        expect(accepted.admitted, "the AI orders");
        return accepted.request;
    }
};
eawr::core::Result<void> install_native_ai(campaign::GameSession& game, NativeAi& ai) {
    const auto installed = campaign::install_composed_galactic_ai(game, [&ai](galactic::GalacticSession& world) {
        ai.world = &world;
        ai.funding = std::make_shared<foc::ai::GalacticFunding>();
        const std::array policy{foc::ai::EvaluatedFundingTemplate{1, {{1, f(1)}}, {}}};
        check(ai.funding->initialize(2, policy, f(1000)));
        ai.actions = std::make_shared<ga::NativeActions>(world, ai.funding, ga::NativeActions::Placement{},
            std::map<galactic::PlayerId, Fixed>{{2, f(2)}, {3, f(2)}, {4, f(2)}}, ga::NativeActions::GoalResolver{}, nullptr,
            [](auto) { return eawr::core::Result<Fixed>::success(f(100)); });
        ai.actions->bind_handlers();
        const auto empty = [](const char* name) { return std::make_shared<EmptyOwner>(name); };
        campaign::GalacticAiContributors owners;
        owners.lifecycle = empty("galactic-ai-lifecycle"); owners.perception = empty("GALACTIC_PERCEPTION"); owners.goals = empty("galactic-goals");
        owners.execution = empty("galactic-execution"); owners.funding = ai.funding; owners.production = ai.actions;
        owners.validate_funding = [](const auto&) { return eawr::core::Result<void>::success(); };
        return eawr::core::Result<campaign::GalacticAiContributors>::success(std::move(owners));
    });
    return installed ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(installed.error());
}
cp::GameLoadOptions native_load_options(NativeAi& ai) {
    auto options = load_options();
    options.configure_session = [](campaign::GameSession& game) {
        return game.configure_native_replay_owners([](galactic::GalacticSession& world) {
            ga::NativeActions::bind_economic_replay_owners(world); return eawr::core::Result<void>::success(); });
    };
    options.configure_native_ai = [&ai](campaign::GameSession& game) { return install_native_ai(game, ai); };
    return options;
}
Fixed paid_for(const galactic::ProductionEntry& entry) { // of an order still being paid for
    namespace math = eawr::sim::math;
    return take(math::multiply(entry.price, take(math::subtract(f(1), take(math::divide(entry.last_remaining, entry.full_seconds))))));
}
Fixed twice(const Fixed value) { return Fixed::from_raw(2 * value.raw()); }
// #12717: work a human paid for goes on under the AI after the last human has left. The save made right then loads with the native AI's
// own check of its purchases: its ledger owes nothing for that work. What the AI itself ordered keeps the full check.
void paid_orders_left_for_the_ai() {
    struct Case { bool human, ai, cancelled; const char* what; };
    for (const bool pay_as_you_go : {false, true}) for (const auto& sample : {Case{true, false, false, "a human's order"},
             Case{false, true, false, "work the AI began"}, Case{true, true, false, "both"}, Case{false, true, true, "work the AI had cancelled too late"}}) {
        if (sample.cancelled && pay_as_you_go) continue; // that cancellation takes effect
        const auto config = buying_setup(pay_as_you_go, f(2));
        const auto home = home_of(config, 2);
        const std::string what = std::string("paid work, ") + sample.what + (pay_as_you_go ? ", paid on the way: " : ", paid at the order: ");
        const std::size_t orders = (sample.human ? 1U : 0U) + (sample.ai ? 1U : 0U);
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto run = [&](campaign::GameSession& game, const int ticks) { for (int tick = 0; tick < ticks; ++tick) (void)take(game.step(executor)); };
            NativeAi first, second, third, fourth;
            auto start = take(campaign::GameSession::create(config));
            check(install_native_ai(start, first)); run(start, 1);
            const auto build = sample.ai ? first.order(home, 7) : eawr::sim::EntityId{};
            run(start, 20);
            if (sample.ai) expect(first.actions->purchases().at(build).billed > Fixed{}, what + "the AI has paid a part");
            const auto bytes = take(cp::save_game_checkpoint(start, cp::game_identities(config)));
            auto game = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), native_load_options(second), executor)).session;
            check(game.admit_human_seats(std::vector<galactic::PlayerId>{2})); run(game, 1);
            if (sample.cancelled) { // the AI's cancellation fell due after the takeover: a human who pays at the order keeps the work
                check(second.actions->finish_task(build, false));
                check(second.actions->apply_delivery(ga::NativeActions::Delivery{galactic::GalacticSession::NativeProductionOutcome{2, build, 0, false}}));
                expect(second.actions->purchases().at(build).failed && queue_at(game, home).size() == 1, what + "the AI has written it off, the work goes on");
            }
            if (sample.human) check(game.submit({{game.completed_tick(), {13}, 1}, order_at(home, galactic::ProductionAction::buy)}));
            run(game, 20);
            check(game.submit({{game.completed_tick(), {13}, 2}, galactic::SeatLeave{}})); run(game, 1);
            const auto left = queue_at(game, home);
            expect(!policy(game, 2).human && left.size() == orders && std::none_of(left.begin(), left.end(), [](const auto& row) { return row.pay_as_you_go; }),
                what + "the work is paid for and stays");
            if (sample.ai) expect(second.actions->purchases().at(build).remaining != left.front().last_remaining, what + "it went on after the AI's last bill");
            const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
            auto loaded = cp::load_game_checkpoint(saved, cp::game_identities(config), native_load_options(third), executor);
            expect(loaded.has_value(), what + "the save loads" + (loaded ? std::string{} : ": " + loaded.error().message));
            if (!loaded) break;
            auto& again = loaded.value().session;
            expect(again.state_sha256() == game.state_sha256() && take(cp::save_game_checkpoint(again, cp::game_identities(config))) == saved,
                what + "it is the same game");
            auto replayed = take(cp::replay_game_checkpoint_for_testing(saved, cp::game_identities(config), native_load_options(fourth), executor, bytes));
            expect(replayed.session.state_sha256() == game.state_sha256(), what + "its recording gives the same game");
            // The AI's own next order is still checked against its purchase.
            const auto without = take(fourth.actions->capture());
            (void)fourth.order(home, 8);
            const auto refused = fourth.actions->restore(without);
            expect(!refused && refused.error().message.find("no reconstructed purchase") != std::string::npos, what + "an order of the AI without its purchase is refused");
            check(fourth.actions->restore(take(fourth.actions->capture())));
            for (int tick = 0; tick < 330; ++tick) { run(game, 1); run(again, 1); }
            expect(again.state_sha256() == game.state_sha256() && queue_at(game, home).empty(), what + "the work is finished, alike in both games");
            if (sample.ai) expect(second.actions->purchases().at(build).completed && third.actions->purchases().at(build).completed, what + "the AI hears of it");
            if (reference.empty()) reference = game.state_sha256();
            expect(game.state_sha256() == reference, what + "every worker count gives the same game");
        }
    }
}
using JournalRows = std::vector<std::vector<std::uint8_t>>;
JournalRows journaled(const galactic::GalacticSession& world, const galactic::NativeEffectKind kind) {
    JournalRows rows;
    for (const auto& effect : world.native_effects()) if (effect.kind == kind) rows.push_back(effect.payload);
    return rows;
}
// WGA-100: the native AI's own money paths. A script's Give_Money, the AI's cash action and the refund of a task it gives up reach a human's
// account as they are; the AI's factor is the AI's. The journal holds the factor that applied and replays to the same game.
void native_payments_to_a_taken_faction() {
    const eawr::sim::InlineExecutor executor;
    const auto config = buying_setup(true, f(2));
    const auto home = home_of(config, 2);
    NativeAi first;
    auto start = take(campaign::GameSession::create(config));
    check(install_native_ai(start, first)); (void)take(start.step(executor));
    const auto build = first.order(home, 7);
    while (paid_for(queue_at(start, home).front()) < f(39)) (void)take(start.step(executor));
    const auto bytes = take(cp::save_game_checkpoint(start, cp::game_identities(config)));
    for (const bool taken : {true, false}) {
        const std::string what = taken ? "a human on the faction: " : "the AI on the faction: ";
        const auto factor = taken ? f(1) : f(2);
        const auto scaled = [&](const Fixed value) { return taken ? value : twice(value); };
        NativeAi ai, copy;
        auto game = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), native_load_options(ai), executor)).session;
        if (taken) check(game.admit_human_seats(std::vector<galactic::PlayerId>{2}));
        (void)take(game.step(executor));
        auto balance = credits_of(game, 2);
        const auto booked = [&](const Fixed wanted, const char* label) {
            const auto now = credits_of(game, 2);
            expect(now.raw() - balance.raw() == scaled(wanted).raw(), what + label); balance = now; };
        {
            const auto host = ai.actions->immediate_host({}, 8);
            auto batch = take(host->capture());
            const auth::Value recipient{auth::Handle{foc::handle_player, 2}};
            (void)take(batch->apply("galactic.give_money", {recipient, auth::Value::number(ga::Number(50))}));
            const auto seen = take(eawr::script::numeric::to_fixed(std::get<ga::Number>(take(batch->query("galactic.credits", {recipient})).at(0).data)));
            check(host->publish(std::move(batch)));
            expect(seen.trunc_to_integer() == credits_of(game, 2).trunc_to_integer(), what + "the script sees the account it leaves");
        }
        booked(f(50), "a script's money");
        ga::ActionRequest cash; cash.kind = ga::ActionKind::give_money; cash.player = 2; cash.amount = ga::Number(50);
        expect(take(ai.actions->admit(cash)).admitted, what + "the AI's cash action"); booked(f(50), "the AI's cash action");
        const auto row = ga::economic_replay::cash(2, f(50), factor, scaled(f(50)));
        expect(journaled(*ai.world, galactic::NativeEffectKind::cash) == JournalRows{row, row}, what + "the journal holds what was booked");
        const auto entry = queue_at(game, home).front();
        const auto paid = paid_for(entry);
        expect(entry.build_id == build && entry.pay_as_you_go && paid > f(39) && paid < f(42), what + "the AI's task is paid for in part");
        check(ai.actions->finish_task(build, false));
        booked(paid, "the refund of a task the AI gives up");
        expect(queue_at(game, home).empty() && journaled(*ai.world, galactic::NativeEffectKind::production_finish)
            == JournalRows{ga::economic_replay::finish(build, false, factor)}, what + "the task is gone and journaled with the same factor");
        (void)take(game.step(executor));
        const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
        const auto replayed = take(cp::replay_game_checkpoint_for_testing(saved, cp::game_identities(config), native_load_options(copy), executor, bytes));
        expect(replayed.session.state_sha256() == game.state_sha256(), what + "the recording gives the same account");
    }
}
// The same money decided in the AI's window and booked ticks later, with a change of seat in between: who plays the faction when it is booked
// decides, in both directions.
void native_payments_cross_a_seat_change() {
    const eawr::sim::InlineExecutor executor;
    const auto config = buying_setup(true, f(2));
    const auto home = home_of(config, 2);
    NativeAi first;
    auto start = take(campaign::GameSession::create(config));
    check(install_native_ai(start, first)); (void)take(start.step(executor));
    const auto bytes = take(cp::save_game_checkpoint(start, cp::game_identities(config)));
    for (const bool human_at_decision : {true, false}) for (const bool human_at_booking : {true, false}) {
        const std::string what = std::string("decided under ") + (human_at_decision ? "a human" : "the AI") + ", booked under " + (human_at_booking ? "a human: " : "the AI: ");
        NativeAi ai, copy;
        auto game = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), native_load_options(ai), executor)).session;
        check(game.admit_human_seats(std::vector<galactic::PlayerId>{2})); (void)take(game.step(executor));
        std::uint64_t sequence{};
        const auto send = [&](galactic::CommandPayload payload) {
            check(game.submit({{game.completed_tick(), {13}, ++sequence}, std::move(payload)})); (void)take(game.step(executor)); };
        eawr::sim::EntityId build{};
        if (!human_at_decision) { // the AI's own task, which it gives up in the window
            send(galactic::SeatLeave{}); build = ai.order(home, 7);
            for (int tick = 0; tick < 20; ++tick) (void)take(game.step(executor));
        }
        auto& world = *ai.world;
        ga::IntentOutbox outbox(ga::standard_async_schedule);
        const auto from = outbox.begin_batch(game.completed_tick(), {world.next_entity_id(), world.next_native_invasion_id()});
        {
            const std::array<galactic::PlayerId, 2> players{2, 3};
            galactic::GalacticSession::NativeBarrierOptions options;
            options.first_id = from.id; options.first_invasion = from.invasion; options.intent_sink = outbox.sink(); options.lane = true;
            options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
            check(world.reserve_native_frontiers(world.next_entity_id(), options.id_end, world.next_native_invasion_id(), options.invasion_end));
            auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
            take(barrier->begin_players());
            outbox.begin_virtual_tick(1);
            take(barrier->select_player(2));
            if (build) check(ai.actions->finish_task(build, false));
            take(barrier->select_player(3)); // another AI's script pays faction 2
            const auto host = ai.actions->immediate_host({}, 8);
            auto batch = take(host->capture());
            (void)take(batch->apply("galactic.give_money", {auth::Value{auth::Handle{foc::handle_player, 2}}, auth::Value::number(ga::Number(50))}));
            check(host->publish(std::move(batch)));
            take(barrier->discard());
        }
        outbox.end_batch();
        if (human_at_decision != human_at_booking) {
            if (human_at_booking) send(galactic::SeatRejoin{}); else send(galactic::SeatLeave{});
        } else (void)take(game.step(executor));
        expect(policy(game, 2).human == human_at_booking, what + "the seats");
        const auto refund = build ? paid_for(queue_at(game, home).front()) : Fixed{};
        const auto balance = credits_of(game, 2);
        ga::IntentCommitOptions options; options.refuse_stale_identities = true; options.identity_floor = outbox.lane_floor();
        options.invasion_floor = outbox.lane_invasion_floor(); if (human_at_booking) options.stood_down = {2};
        for (auto& slice : outbox.take_due(100000)) (void)take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options));
        const auto factor = human_at_booking ? f(1) : f(2);
        const auto scaled = [&](const Fixed value) { return human_at_booking ? value : twice(value); };
        expect(credits_of(game, 2).raw() - balance.raw() == scaled(f(50)).raw() + scaled(refund).raw(), what + "the account");
        expect(journaled(world, galactic::NativeEffectKind::cash) == JournalRows{ga::economic_replay::cash(2, f(50), factor, scaled(f(50)))},
            what + "one payment in the journal, as booked");
        if (build) expect(refund > f(10) && queue_at(game, home).empty() && journaled(world, galactic::NativeEffectKind::production_finish)
            == JournalRows{ga::economic_replay::finish(build, false, factor)}, what + "the refund in the journal, as booked");
        (void)take(game.step(executor));
        const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
        const auto replayed = take(cp::replay_game_checkpoint_for_testing(saved, cp::game_identities(config), native_load_options(copy), executor, bytes));
        expect(replayed.session.state_sha256() == game.state_sha256(), what + "the recording gives the same account");
    }
}
// One window of the AI in which faction 2 decides, its slices applied ticks later: `between` runs in between.
template <class Decide, class Between> void decided_early(campaign::GameSession& game, NativeAi& ai, const Decide& decide, const Between& between) {
    const eawr::sim::InlineExecutor executor;
    auto& world = *ai.world;
    ga::IntentOutbox outbox(ga::standard_async_schedule);
    const auto from = outbox.begin_batch(game.completed_tick(), {world.next_entity_id(), world.next_native_invasion_id()});
    {
        const std::array<galactic::PlayerId, 2> players{2, 3};
        galactic::GalacticSession::NativeBarrierOptions options;
        options.first_id = from.id; options.first_invasion = from.invasion; options.intent_sink = outbox.sink(); options.lane = true;
        options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
        check(world.reserve_native_frontiers(world.next_entity_id(), options.id_end, world.next_native_invasion_id(), options.invasion_end));
        auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
        take(barrier->begin_players());
        outbox.begin_virtual_tick(1);
        take(barrier->select_player(2));
        decide(outbox, from);
        take(barrier->discard());
    }
    outbox.end_batch();
    between();
    ga::IntentCommitOptions options; options.refuse_stale_identities = true; options.identity_floor = outbox.lane_floor();
    options.invasion_floor = outbox.lane_invasion_floor();
    for (auto& slice : outbox.take_due(100000)) (void)take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options));
}
// A human who pays at the order plays the faction when its AI gives up a task: the work stays. The human leaves before the AI's slice
// applies, and the paid work goes on under the AI, in the live game and in its recording. `stray`: the outbox holds the row alone, as a
// save of an earlier build of this change can.
void finish_a_human_kept() {
    const eawr::sim::InlineExecutor executor;
    const auto config = buying_setup(false, f(2));
    const auto home = home_of(config, 2);
    NativeAi first;
    auto start = take(campaign::GameSession::create(config));
    check(install_native_ai(start, first)); (void)take(start.step(executor));
    const auto build = first.order(home, 7);
    for (int tick = 0; tick < 20; ++tick) (void)take(start.step(executor));
    const auto bytes = take(cp::save_game_checkpoint(start, cp::game_identities(config)));
    for (const bool stray : {false, true}) {
        const std::string what = stray ? "a finish row alone: " : "a finish a human kept: ";
        NativeAi ai, copy;
        auto game = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), native_load_options(ai), executor)).session;
        check(game.admit_human_seats(std::vector<galactic::PlayerId>{2})); (void)take(game.step(executor));
        expect(policy(game, 2).human && !policy(game, 2).pay_as_you_go, what + "the human pays at the order");
        Fixed balance;
        decided_early(game, ai, [&](ga::IntentOutbox& outbox, const ga::LaneIdentities& from) {
            if (!stray) { check(ai.actions->finish_task(build, false)); return; }
            using Shadow = galactic::GalacticSession::NativeActionShadow;
            outbox.sink()(2, Shadow::IntentRecord{Shadow::JournalRequest{galactic::NativeEffectKind::production_finish,
                ga::economic_replay::finish(build, false, f(1)), galactic::NativeEffectPhase::barrier}, from.id, from.id, from.invasion, from.invasion});
        }, [&] {
            check(game.submit({{game.completed_tick(), {13}, 1}, galactic::SeatLeave{}})); (void)take(game.step(executor));
            expect(!policy(game, 2).human && policy(game, 2).pay_as_you_go && queue_at(game, home).size() == 1
                && !queue_at(game, home).front().pay_as_you_go, what + "the AI has the faction again with the paid work");
            balance = credits_of(game, 2);
        });
        expect(queue_at(game, home).size() == 1 && queue_at(game, home).front().build_id == build && credits_of(game, 2) == balance,
            what + "the work stays and nothing is paid back");
        expect(journaled(*ai.world, galactic::NativeEffectKind::production_finish).empty(), what + "no cancellation in the journal");
        (void)take(game.step(executor));
        const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
        const auto replayed = cp::replay_game_checkpoint_for_testing(saved, cp::game_identities(config), native_load_options(copy), executor, bytes);
        expect(replayed && replayed.value().session.state_sha256() == game.state_sha256(), what + "the recording gives the same game");
    }
}
// Several tasks given up in one window: each cancellation has its own row, once, and a salvaged task has none. Decided under the AI and
// applied under the AI, a human who pays on the way (refunded as paid), or a human who pays at the order (who keeps the work).
void several_finishes_in_one_window() {
    const eawr::sim::InlineExecutor executor;
    for (const bool pay_as_you_go : {true, false}) for (const bool human : {false, true}) {
        const std::string what = std::string("several tasks, ") + (human ? "a human who pays " : "the AI, humans pay ") + (pay_as_you_go ? "on the way: " : "at the order: ");
        const auto config = buying_setup(pay_as_you_go, f(2));
        const auto home = home_of(config, 2);
        NativeAi first, ai, copy;
        auto start = take(campaign::GameSession::create(config));
        check(install_native_ai(start, first)); (void)take(start.step(executor));
        const auto bytes = take(cp::save_game_checkpoint(start, cp::game_identities(config)));
        auto game = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), native_load_options(ai), executor)).session;
        check(game.admit_human_seats(std::vector<galactic::PlayerId>{2})); (void)take(game.step(executor));
        std::uint64_t sequence{};
        const auto send = [&](galactic::CommandPayload payload) {
            check(game.submit({{game.completed_tick(), {13}, ++sequence}, std::move(payload)})); (void)take(game.step(executor)); };
        send(galactic::SeatLeave{});
        const std::array builds{ai.order(home, 7), ai.order(home, 8), ai.order(home, 9)};
        for (int tick = 0; tick < 20; ++tick) (void)take(game.step(executor));
        decided_early(game, ai, [&](ga::IntentOutbox&, const ga::LaneIdentities&) {
            check(ai.actions->finish_task(builds[0], false)); check(ai.actions->finish_task(builds[1], true)); check(ai.actions->finish_task(builds[2], false));
        }, [&] { if (human) send(galactic::SeatRejoin{}); else (void)take(game.step(executor)); });
        const bool kept = human && !pay_as_you_go;
        const auto left = queue_at(game, home);
        expect(kept ? left.size() == 3 : left.size() == 1 && left.front().build_id == builds[1], what + "the work that stays");
        const auto factor = human ? f(1) : f(2);
        expect(journaled(*ai.world, galactic::NativeEffectKind::production_finish) == (kept ? JournalRows{}
            : JournalRows{ga::economic_replay::finish(builds[0], false, factor), ga::economic_replay::finish(builds[2], false, factor)}),
            what + "one row for each cancellation");
        (void)take(game.step(executor));
        const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
        const auto replayed = cp::replay_game_checkpoint_for_testing(saved, cp::game_identities(config), native_load_options(copy), executor, bytes);
        expect(replayed && replayed.value().session.state_sha256() == game.state_sha256(), what + "the recording gives the same game");
    }
}
// #13153: the AI orders a unit in a window; a human takes the faction for a moment and leaves it again before the order falls due. The AI
// plays the faction then, and the old order is void all the same. The seat command itself tells the AI's owner, so a human who comes and
// goes within one tick, or within a pause, is seen too. `saved`: the outbox and the takeovers go through a save while the human plays.
// The human is the one who had the faction before, or a new person who joins the running game (hot join) and is lost again.
void short_human_turn_voids_old_orders() {
    enum class Turn { none, back, joins };
    for (const auto turn : {Turn::none, Turn::back, Turn::joins}) for (const bool saved : {false, true}) {
        const bool taken = turn != Turn::none;
        const std::string what = std::string(turn == Turn::joins ? "a new person's short turn" : taken ? "a short human turn" : "no human turn") + (saved ? ", saved in between: " : ": ");
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto config = buying_setup(false, f(2));
            const auto home = home_of(config, 2);
            NativeAi first, ai;
            auto start = take(campaign::GameSession::create(config));
            check(install_native_ai(start, first)); (void)take(start.step(executor));
            const auto bytes = take(cp::save_game_checkpoint(start, cp::game_identities(config)));
            auto game = take(cp::load_game_checkpoint(bytes, cp::game_identities(config), native_load_options(ai), executor)).session;
            check(game.admit_human_seats(std::vector<galactic::PlayerId>{2})); (void)take(game.step(executor));
            std::uint64_t sequence{};
            const auto send = [&](galactic::CommandPayload payload) { check(game.submit({{game.completed_tick(), {13}, ++sequence}, std::move(payload)})); };
            send(galactic::SeatLeave{}); (void)take(game.step(executor));
            auto& world = *ai.world;
            campaign::GalacticAiTakeovers takeovers;
            std::uint64_t ai_tick = 1; // the window below was cut at AI tick 0
            world.set_faction_taken_handler([&](const galactic::PlayerId player) { takeovers.note(player, ai_tick); });
            ga::IntentOutbox outbox(ga::standard_async_schedule);
            const auto from = outbox.begin_batch(0, {world.next_entity_id(), world.next_native_invasion_id()});
            {
                const std::array<galactic::PlayerId, 2> players{2, 3};
                galactic::GalacticSession::NativeBarrierOptions options;
                options.first_id = from.id; options.first_invasion = from.invasion; options.intent_sink = outbox.sink(); options.lane = true;
                options.id_end = outbox.frontier().id; options.invasion_end = outbox.frontier().invasion;
                check(world.reserve_native_frontiers(world.next_entity_id(), options.id_end, world.next_native_invasion_id(), options.invasion_end));
                auto barrier = take(world.begin_native_barrier(players, 64, std::move(options)));
                take(barrier->begin_players());
                outbox.begin_virtual_tick(1);
                take(barrier->select_player(2));
                (void)ai.order(home, 7);
                take(barrier->discard());
            }
            outbox.end_batch();
            expect(outbox.pending_intents() > 0 && queue_at(game, home).empty(), what + "the order waits for its tick");
            if (turn == Turn::back) send(galactic::SeatRejoin{});
            if (turn == Turn::joins) check(game.stage_seat_admission(take(game.plan_seat_admission(2, {14}))));
            if (taken && saved) (void)take(game.step(executor));
            if (saved) {
                auto decoded = take(ga::decode_outbox_state(take(ga::encode_outbox_state(outbox, ai_tick))));
                outbox.restore(decoded.frontier, decoded.floor, std::move(decoded.slices));
                std::vector<std::uint8_t> kept; takeovers.encode(kept);
                takeovers = {};
                expect(take(takeovers.restore_prefix(kept)) == kept.size() && takeovers.empty() != taken, what + "the save holds the takeover");
            }
            if (turn == Turn::back) send(galactic::SeatLeave{}); // unsaved: in the tick of the return, so no tick ever ended with the human there
            if (turn == Turn::joins) check(game.submit({{game.completed_tick(), {14}, 1}, galactic::SeatLeave{}}));
            (void)take(game.step(executor));
            expect(controller(game, 2).kind == galactic::FactionControl::ai && !policy(game, 2).human, what + "the AI plays the faction when the order falls due");
            ga::IntentCommitOptions options; options.refuse_stale_identities = true; options.identity_floor = outbox.lane_floor();
            options.invasion_floor = outbox.lane_invasion_floor();
            const galactic::GalacticSession::PreparedNotifications prepared(world); // the AI heard of its own decisions when it made them
            for (auto& slice : outbox.take_due(1000)) {
                options.stood_down.clear(); if (takeovers.voids(2, slice.snapshot_tick)) options.stood_down = {2};
                (void)take(ga::commit_ordered_intents(world, std::move(slice.intents), executor, options));
            }
            expect(queue_at(game, home).size() == (taken ? 0U : 1U), what + (taken ? "the old order does not come back" : "the order runs"));
            const auto hash = world.state_sha256();
            if (reference.empty()) reference = hash;
            expect(hash == reference, what + "every worker count gives the same world");
        }
    }
}
// A save written by the build before #12717 (main 7ca4fa3b08) with buying_setup(false, f(2)), after a human took faction 2: the seat is a
// human's, the production row still the AI's. It loads and goes on; the human's rules come with the next change of the faction's controller.
void save_of_the_old_build(const std::string& path) {
    const auto config = buying_setup(false, f(2));
    std::ifstream in(path, std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    expect(!bytes.empty(), "the old build's save is there");
    // Its v89 owner predates today's loader. Read the actual pooled replay in the unmodified save
    // before the whole-save version check below, which may legitimately refuse the older owner.
    const auto saved = take(cp::parse_checkpoint(bytes));
    const auto* session = saved.find(cp::SectionId::session);
    const auto* offers = saved.find(cp::SectionId::offer_pool);
    if (!session || !offers) throw std::runtime_error("missing old setup sections");
    cp::detail::Reader reader(session->bytes);
    const auto prefix = cp::detail::read_session_prefix(reader);
    const auto pool = galactic::OfferPool::decode(offers->bytes);
    if (reader.failed() || !pool) throw std::runtime_error("malformed old setup");
    const auto old = take(galactic::parse_replay(prefix.replay, {}, &*pool));
    expect(old.setup.auto_resolve_selection == galactic::AutoResolveSelection{},
        "pre-choice save uses original v1 with difficulty enabled");
    const auto home = home_of(config, 2);
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto restored = cp::load_game_checkpoint(bytes, cp::game_identities(config), load_options(), executor);
        if (!restored && (restored.error().code == cp::diagnostic_codes::other_build || restored.error().code == cp::diagnostic_codes::version)) {
            // Saves do not outlive a format bump before 1.0; the refusal by name is all that is left to check then.
            std::cout << "the old build's save has another format version: " << restored.error().message << '\n'; return;
        }
        auto game = take(std::move(restored)).session;
        expect(controller(game, 2).kind == galactic::FactionControl::human && !policy(game, 2).human && policy(game, 2).pay_as_you_go,
            "the old save holds a human on a faction with the AI's rules");
        std::vector<std::string> hashes; std::uint64_t sequence{};
        const auto step = [&] { (void)take(game.step(executor)); hashes.push_back(game.state_sha256()); };
        const auto send = [&](galactic::CommandPayload payload) {
            check(game.submit({{game.completed_tick(), {13}, ++sequence}, std::move(payload)})); step(); };
        step(); send(galactic::SeatLeave{});
        expect(!policy(game, 2).human && credits_of(game, 2) == f(1000), "leaving it changes no account");
        send(galactic::SeatRejoin{});
        expect(policy(game, 2).human && !policy(game, 2).pay_as_you_go && policy(game, 2).uses_population_cap, "the returning human has a human's rules");
        send(order_at(home, galactic::ProductionAction::buy));
        expect(queue_at(game, home).size() == 1 && credits_of(game, 2) == f(900), "and buys");
        send(order_at(home, galactic::ProductionAction::cancel_index));
        expect(queue_at(game, home).empty() && credits_of(game, 2) == f(1000), "and gets back what was paid");
        const auto saved = take(cp::save_game_checkpoint(game, cp::game_identities(config)));
        expect(take(cp::load_game_checkpoint(saved, cp::game_identities(config), load_options(), executor)).session.state_sha256() == game.state_sha256(),
            "a new save of it loads");
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "every worker count gives the same hashes from the old save");
    }
}
} // namespace
int case_galactic_seat_admission_tests(int argc, char** argv) {
    try { shared_seat_and_takeover(); refusals(); third_and_fourth_side(); leave_rejoin_and_determinism(); departed_seat_taken_back(); load_then_leave(); command_before_admission(); amended_lockstep(); joiner_has_a_view(); running_admission(); taken_faction_buys(); running_takeover_buys(); taken_faction_black_market();
        taken_faction_is_human_to_story_scripts(); object_scripts_see_who_controls_a_faction();
        unpaid_orders_at_departure(); taken_faction_credits(); paid_orders_left_for_the_ai(); native_payments_to_a_taken_faction();
        native_payments_cross_a_seat_change(); finish_a_human_kept(); several_finishes_in_one_window(); short_human_turn_voids_old_orders();
        if (argc != 2) throw std::runtime_error("expected the old build's save");
        save_of_the_old_build(argv[1]); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return failures == 0 ? 0 : 1;
}
