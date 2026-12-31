// UI-07 (#304): the command sink (UI-C1, UI-C2) and the input routing policy (UI-I1, UI-I3).
// The Godot dispatch half of UI-I1 to UI-I3 runs in the viewer
// (tests/presentation/renderer/test_input_routing.py).

#include "eawr/platform/sim_workers.hpp"
#include "eawr/presentation/ui/ability_buttons.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/audio/gift_notifications.hpp"
#include "eawr/presentation/ui/input_routing.hpp"
#include "eawr/presentation/ui/land_garrison_click.hpp"
#include "eawr/presentation/ui/land_garrison_sounds.hpp"
#include "eawr/presentation/ui/unit_cards.hpp"
#include "eawr/presentation/ui/special_weapon.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "ui_test_support.hpp"
#include "../../apps/viewer/src/scripted_input_dispatch.hpp"
#include "../../apps/viewer/src/edge_pointer.hpp"
#include "../../apps/viewer/src/window_settle.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
namespace tactical = sim::tactical;
using test::ui::expect;

constexpr tactical::PlayerId local_player = 1;

sim::math::Vec3 point(const std::int64_t x, const std::int64_t y) {
    return {sim::math::Fixed::from_integer(x).value(), sim::math::Fixed::from_integer(y).value(),
        sim::math::Fixed::from_integer(0).value()};
}

// Every aggregate field is given: the Linux presets build with -Wmissing-field-initializers.
ui::WorldPick at(const sim::math::Vec3 where, const sim::EntityId entity = sim::invalid_entity_id,
    const bool hostile = false) {
    return ui::WorldPick{where, entity, hostile, false, false};
}

ui::TacticalIntent intent(const ui::TacticalVerb verb, std::vector<sim::EntityId> units,
    const sim::math::Vec3 destination = {}, const sim::EntityId target = sim::invalid_entity_id,
    const std::uint32_t ability = 0, const ui::CommandOrigin origin = ui::CommandOrigin::world_click) {
    return ui::TacticalIntent{verb, std::move(units), destination, target, ability, origin};
}

tactical::TacticalSetup setup() {
    tactical::TacticalSetup out;
    out.seed = 304;
    out.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    for (const auto& [id, owner] : std::vector<std::pair<sim::EntityId, tactical::PlayerId>>{
             {1, 1}, {2, 1}, {3, 1}, {10, 2}, {11, 2}}) {
        tactical::UnitState unit;
        unit.entity_id = id;
        unit.type_id = 7;
        unit.owner = owner;
        unit.position = point(static_cast<std::int64_t>(id) * 10, 0);
        out.units.push_back(unit);
    }
    return out;
}

// One frame script: what the player does before tick `tick` executes.
using Script = std::map<std::uint64_t, std::function<void(ui::OrderInput&)>>;

struct Run {
    std::vector<tactical::PlayerCommand> stream;
    std::vector<std::string> hashes;
    tactical::TacticalReplay replay;
};

// Plays `script` through OrderInput -> CommandScheduler -> TacticalSession, the path the live
// session bridge (#80) takes: intents queue during the frame and are stamped and submitted at
// the tick boundary.
Run play(const Script& script, const sim::PartitionExecutor& executor, const std::uint64_t ticks = 8) {
    Run run;
    auto created = tactical::TacticalSession::create(setup());
    expect(static_cast<bool>(created), "UI-C1 setup session is valid");
    if (!created) return run;
    auto session = std::move(created).value();
    ui::CommandScheduler scheduler(local_player);
    ui::OrderInput input(scheduler);
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        if (const auto step = script.find(tick); step != script.end()) {
            const std::string before = session.state_sha256();
            step->second(input);
            expect(session.state_sha256() == before && session.pending_command_count() == 0,
                "UI-C1: issuing an intent never touches the session");
        }
        for (auto& command : scheduler.take(session.completed_tick())) {
            expect(static_cast<bool>(session.submit(command)), "UI-C1: stamped commands are accepted");
            run.stream.push_back(std::move(command));
        }
        auto stepped = session.step(executor);
        expect(static_cast<bool>(stepped), "UI-C1 tick executes");
        if (!stepped) return run;
        run.hashes.push_back(stepped.value().state_sha256);
    }
    run.replay = session.record();
    return run;
}

void check(ui::OrderInput&, const core::Result<void>& result, const char* message) {
    expect(static_cast<bool>(result), message);
}

// The same three orders given from the world (right clicks, a stop hotkey) and from the HUD
// (move and attack buttons then a left click, the stop button).
Script world_script() {
    return {
        {0, [](ui::OrderInput& in) {
             in.set_selection({2, 1});
             auto issued = in.world_command(at(point(50, 60)));
             expect(issued && issued.value(), "world: right click on the ground moves");
         }},
        {2, [](ui::OrderInput& in) {
             auto issued = in.world_command(at(point(100, 0), 10, true));
             expect(issued && issued.value(), "world: right click on an enemy attacks");
         }},
        {5, [](ui::OrderInput& in) { check(in, in.stop(ui::CommandOrigin::hotkey), "world: stop hotkey"); }},
    };
}

Script hud_script() {
    return {
        {0, [](ui::OrderInput& in) {
             in.set_selection({1, 2});
             in.arm(ui::OrderMode::move);
             auto issued = in.world_command(at(point(50, 60), 3), ui::CommandOrigin::hud_button);
             expect(issued && issued.value() && in.mode() == ui::OrderMode::none,
                 "HUD: move mode moves even onto a unit, then disarms");
         }},
        {2, [](ui::OrderInput& in) {
             in.arm(ui::OrderMode::attack);
             auto issued = in.world_command(at(point(100, 0), 10, true),
                 ui::CommandOrigin::hud_button);
             expect(issued && issued.value(), "HUD: attack mode attacks the enemy");
         }},
        {5, [](ui::OrderInput& in) { check(in, in.stop(ui::CommandOrigin::hud_button), "HUD: stop button"); }},
    };
}

// The HUD script plus presentation-local churn: selection changes that are undone, hover-like
// clicks with nothing selected, armed and cancelled modes, attack-mode clicks on friendly units
// and ground, and refused face/ability orders. None of it may reach the stream (UI-C2).
Script noisy_hud_script() {
    Script script = hud_script();
    script[0] = [](ui::OrderInput& in) {
        auto empty = in.world_command(at(point(1, 1)));
        expect(empty && !empty.value(), "UI-C2: an order click with no selection issues nothing");
        in.set_selection({3});
        in.arm(ui::OrderMode::attack);
        in.cancel_mode();
        in.set_selection({1, 2, 2, 0});
        in.arm(ui::OrderMode::move);
        auto issued = in.world_command(at(point(50, 60), 3), ui::CommandOrigin::hud_button);
        expect(issued && issued.value(), "UI-C2: HUD move after selection churn");
    };
    script[1] = [](ui::OrderInput& in) {
        in.arm(ui::OrderMode::attack);
        auto friendly = in.world_command(at(point(30, 0), 3));
        auto ground = in.world_command(at(point(30, 30)));
        expect(friendly && !friendly.value() && ground && !ground.value() && in.mode() == ui::OrderMode::attack,
            "UI-C2: attack mode ignores friendly units and ground and stays armed");
        in.cancel_mode();
        const auto ability = in.ability(0x1234U, at(point(5, 5)), ui::CommandOrigin::hud_button);
        expect(!ability && ability.error().code == ui::diagnostic_codes::unsupported_intent,
            "UI-C2: an ability order is refused until the rules have one, and queues nothing");
    };
    script[3] = [](ui::OrderInput& in) {
        const auto keep = in.selection();
        in.set_selection({11});
        in.set_selection(keep);
    };
    return script;
}

// MP-11, MP-12, MP-14 (G2, legacy #1434): every command carries the units selected when it was issued, so
// reselecting inside one frame, another player's orders on the same tick or a selection made before the
// command executes cannot change who obeys it.
void selection_scope_contracts() {
    const auto order = [](ui::OrderInput& input, const ui::WorldPick& pick, const ui::OrderModifiers modifiers = {}) {
        const auto issued = input.world_command(pick, ui::CommandOrigin::world_click, modifiers);
        expect(issued && issued.value(), "MP-11: the order is issued");
    };
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        ui::CommandScheduler first(local_player);
        ui::CommandScheduler second(2);
        ui::OrderInput one(first);
        ui::OrderInput two(second);
        // One frame: select A, move, select B, move, and the other player's own pair in between.
        one.set_selection({2, 1});
        order(one, at(point(50, 60)));
        two.set_selection({11});
        order(two, at(point(-70, 5)));
        one.set_selection({3});
        order(one, at(point(-20, 40)));
        two.set_selection({10});
        auto hardpoint = at(point(10, 0), 1, true);
        hardpoint.hardpoint = 4;
        order(two, hardpoint);
        one.set_selection({1});
        order(one, at(point(90, 90)), ui::OrderModifiers{false, true, false}); // Alt queues it
        one.set_selection({2, 3}); // selected afterwards: no command takes it

        auto commands = first.take(0);
        const auto theirs = second.take(0);
        commands.insert(commands.end(), theirs.begin(), theirs.end());
        expect(commands.size() == 5, "MP-11: every order of the frame is its own command");
        if (commands.size() != 5) return;
        using Units = std::vector<sim::EntityId>;
        const auto move = [&](const std::size_t index) { return std::get_if<tactical::MovePayload>(&commands[index].payload); };
        expect(commands[0].units == Units{1, 2} && move(0) && move(0)->destination == point(50, 60) && !move(0)->append,
            "MP-12: the first move keeps the first selection");
        expect(commands[1].units == Units{3} && move(1) && move(1)->destination == point(-20, 40),
            "MP-12: the second move keeps the second");
        expect(commands[2].units == Units{1} && move(2) && move(2)->append, "MP-12: a queued move keeps its own");
        expect(commands[3].units == Units{11} && move(3) && move(3)->destination == point(-70, 5),
            "MP-11: the other player's move keeps that player's selection");
        const auto* attack = std::get_if<tactical::AttackPayload>(&commands[4].payload);
        expect(commands[4].units == Units{10} && attack && attack->target == 1 && attack->hardpoint == 4,
            "MP-14: an attack carries its attackers, its target and the hardpoint");
        for (std::size_t index = 0; index < commands.size(); ++index) {
            expect(commands[index].key.player_id == (index < 3 ? 1U : 2U) && commands[index].key.sequence == (index < 3 ? index : index - 3),
                "MP-11: a player's commands keep the order they were given in");
        }

        auto created = tactical::TacticalSession::create(setup());
        expect(static_cast<bool>(created), "MP-11: the session is created");
        if (!created) return;
        auto session = std::move(created).value();
        for (const auto& command : commands) {
            expect(static_cast<bool>(session.submit(command)), "MP-11: the frame's commands are accepted");
        }
        const platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 4; ++tick) {
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "MP-11: the frame executes");
            if (!stepped) return;
            hashes.push_back(stepped.value().state_sha256);
        }
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "MP-11: the frame hashes alike on 1/2/4/8 workers");
    }
}

void command_sink_contracts() {
    ui::CommandScheduler scheduler(local_player, 40);
    std::vector<std::pair<std::uint64_t, std::uint64_t>> issued;
    scheduler.set_issue_observer([&](std::uint64_t sequence, std::uint64_t epoch) { issued.emplace_back(sequence, epoch); });
    expect(scheduler.take(0).empty(), "an empty scheduler yields no commands");

    const auto no_units = scheduler.issue(intent(ui::TacticalVerb::stop, {}));
    expect(!no_units && no_units.error().code == ui::diagnostic_codes::invalid_intent, "an order needs units");
    const auto zero = scheduler.issue(intent(ui::TacticalVerb::stop, {0, 4}));
    expect(!zero && zero.error().code == ui::diagnostic_codes::invalid_intent, "unit ID zero is refused");
    const auto untargeted = scheduler.issue(intent(ui::TacticalVerb::attack, {4}));
    expect(!untargeted && untargeted.error().code == ui::diagnostic_codes::invalid_intent,
        "an attack needs a target");
    for (const auto verb : {ui::TacticalVerb::ability}) {
        const auto refused = scheduler.issue(intent(verb, {4}, point(1, 2), sim::invalid_entity_id, 9));
        expect(!refused && refused.error().code == ui::diagnostic_codes::unsupported_intent,
            "an ability intent without a modelled ability has no rules-v1 command");
    }
    // O-2, MV-20: the facing-only right drag is the existing face command, one point for the whole selection.
    const auto face_payload = ui::command_payload(intent(ui::TacticalVerb::face, {4, 5}, point(1, 2)));
    expect(face_payload && face_payload.value() == tactical::CommandPayload{tactical::FacePayload{point(1, 2)}},
        "a face intent becomes the face command");
    // #76 (space-abilities AB-50): an ability intent naming a modelled unit ability is an ability command.
    auto switch_on = intent(ui::TacticalVerb::ability, {4});
    switch_on.unit_ability = tactical::AbilityKind::turbo;
    switch_on.ability_action = tactical::AbilityAction::deactivate;
    const auto ability_payload = ui::command_payload(switch_on);
    const auto* ability = ability_payload ? std::get_if<tactical::AbilityPayload>(&ability_payload.value()) : nullptr;
    expect(ability != nullptr && ability->ability == tactical::AbilityKind::turbo
               && ability->action == tactical::AbilityAction::deactivate,
        "a unit ability intent becomes an ability command");
    for (const auto kind : {tactical::AbilityKind::ion_cannon_shot, tactical::AbilityKind::concentrate_fire,
        tactical::AbilityKind::energy_weapon, tactical::AbilityKind::tractor_beam, tactical::AbilityKind::leech_shields,
        tactical::AbilityKind::lucky_shot}) {
        auto beam = intent(ui::TacticalVerb::ability, {4}, {}, 12, 0, ui::CommandOrigin::world_click);
        beam.unit_ability = kind;
        beam.hardpoint = 5;
        const auto transferred = ui::command_payload(beam);
        expect(transferred && transferred.value() == tactical::CommandPayload{
            tactical::AbilityPayload{kind, tactical::AbilityAction::activate, 12, 5}},
            "targeted ability world click preserves target and hardpoint through the command sink");
        beam.target = sim::invalid_entity_id;
        expect(!ui::command_payload(beam), "targeted ability activation refuses a missing world target");
    }
    {
        // #10843, WLAB-28: the button asks for a target, the pointer aims at a friendly unit, and the clicked unit
        // travels through the sink into the command; without it the simulation refuses the command.
        const auto index = ui::ability_index("TARGETED_INVULNERABILITY");
        expect(ui::ability_targeted(index) && ui::ability_targets_friendly(index)
                && !ui::ability_targets_friendly(ui::ability_index("ION_CANNON_SHOT")),
            "the invulnerability button takes a friendly target first");
        ui::AbilityButton button;
        button.ability = index;
        button.units = {4};
        ui::ReadyAbilities ready;
        ui::CardUnit card;
        card.id = 4;
        card.members = {4};
        card.ability = index;
        const std::vector<ui::CardUnit> cards{card};
        ready.set_units(cards);
        const auto request = ui::ability_click(button, false, ready);
        expect(request && request->targeted && request->units == std::vector<sim::EntityId>{4},
            "the ready invulnerability button raises a targeted request");
        auto click = intent(ui::TacticalVerb::ability, {4}, {}, 12, 0, ui::CommandOrigin::world_click);
        click.unit_ability = tactical::ability_kind(ui::ability_name(index));
        ui::CommandScheduler sink(local_player);
        expect(static_cast<bool>(sink.issue(click)), "the aimed invulnerability click is issued");
        const auto taken = sink.take(0);
        const auto* sent = taken.size() == 1 ? std::get_if<tactical::AbilityPayload>(&taken[0].payload) : nullptr;
        expect(sent && sent->ability == tactical::AbilityKind::targeted_invulnerability
                && sent->action == tactical::AbilityAction::activate && sent->target == 12,
            "the clicked unit is the invulnerability command's target");
        click.target = sim::invalid_entity_id;
        expect(!sink.issue(click), "an unaimed invulnerability activation is refused at the sink");
    }
    // #531 (space-orders OR-20): an attack intent that names a hardpoint becomes an attack on it.
    auto on_hardpoint = intent(ui::TacticalVerb::attack, {4}, {}, 12, 0, ui::CommandOrigin::world_click);
    on_hardpoint.hardpoint = 5;
    const auto hardpoint_payload = ui::command_payload(on_hardpoint);
    expect(hardpoint_payload && hardpoint_payload.value() == tactical::CommandPayload{tactical::AttackPayload{12, 5}},
        "an attack intent with a hardpoint is an attack on that hardpoint");
    const auto hull_payload = ui::command_payload(intent(ui::TacticalVerb::attack, {4}, {}, 12, 0, ui::CommandOrigin::world_click));
    expect(hull_payload && hull_payload.value() == tactical::CommandPayload{tactical::AttackPayload{12, tactical::attack_hull}},
        "an attack intent without one is an attack on the unit");
    {
        ui::CommandScheduler reserve_scheduler(local_player);
        auto drop = intent(ui::TacticalVerb::reinforce, {}, point(3, 4));
        drop.type = 71;
        drop.reinforcement_token = 9001;
        drop.reinforcement_facing = sim::math::Fixed::from_raw(1234);
        expect(static_cast<bool>(reserve_scheduler.issue(drop)), "WGM-48: persistent reserve click schedules normally");
        const auto commands = reserve_scheduler.take(0);
        expect(commands.size() == 1 && std::get<tactical::ReinforcePayload>(commands[0].payload).pool_token == 9001
            && std::get<tactical::ReinforcePayload>(commands[0].payload).type == 71
            && std::get<tactical::ReinforcePayload>(commands[0].payload).facing_yaw == drop.reinforcement_facing,
            "WGM-48: command boundary retains reserve identity, type and deployment facing");
        drop.reinforcement_token = 0;
        const auto ordinary = ui::command_payload(drop);
        expect(ordinary && std::get<tactical::ReinforcePayload>(ordinary.value()).pool_token == 0,
            "ordinary tactical reinforcements retain type-based admission");
    }
    std::vector<sim::EntityId> many(tactical::max_units_per_command + 1U);
    for (std::size_t i = 0; i < many.size(); ++i) many[i] = i + 1U;
    expect(!scheduler.issue(intent(ui::TacticalVerb::stop, many)), "the per-command unit limit holds");
    expect(scheduler.pending() == 0, "refused intents queue nothing");
    expect(issued.empty(), "refused intents produce no issue-stage receipt");

    expect(static_cast<bool>(scheduler.issue(intent(ui::TacticalVerb::move, {9, 4, 9},
               point(3, 4), sim::invalid_entity_id, 0, ui::CommandOrigin::hud_button))),
        "a move is queued");
    expect(static_cast<bool>(scheduler.issue(intent(ui::TacticalVerb::attack, {4}, {}, 12, 0,
               ui::CommandOrigin::world_click))),
        "an attack is queued");
    const auto first = scheduler.take(17);
    expect(first.size() == 2 && scheduler.pending() == 0, "take drains the queue");
    if (first.size() == 2) {
        expect(first[0].key == sim::CommandKey{17, local_player, 40} && first[1].key == sim::CommandKey{17, local_player, 41},
            "take stamps (next tick, local player, sequence) in issue order");
        expect(first[0].units == std::vector<sim::EntityId>{4, 9}, "units are sorted and deduplicated");
        expect(first[0].payload == tactical::CommandPayload{tactical::MovePayload{point(3, 4)}}
                && first[1].payload == tactical::CommandPayload{tactical::AttackPayload{12}},
            "verbs map to rules-v1 payloads");
    }
    expect(scheduler.open_tick() == 18, "take closes its tick");
    static_cast<void>(scheduler.issue(intent(ui::TacticalVerb::stop, {4})));
    expect(scheduler.take(17).empty(), "an intent issued after take(17) never lands in tick 17");
    const auto second = scheduler.take(18);
    expect(second.size() == 1 && second[0].key == sim::CommandKey{18, local_player, 42},
        "it lands in the next tick, and sequences never repeat");
    static_cast<void>(scheduler.issue(intent(ui::TacticalVerb::stop, {4})));
    static_cast<void>(scheduler.issue(intent(ui::TacticalVerb::stop, {5})));
    const auto skipped = scheduler.take(25);
    expect(skipped.size() == 2 && skipped[0].key == sim::CommandKey{25, local_player, 43}
            && skipped[1].key == sim::CommandKey{25, local_player, 44},
        "commands for a tick the consumer skipped land in the tick it takes, in issue order");
    expect(scheduler.open_tick() == 26 && scheduler.next_sequence() == 45, "open tick and sequence advance");
    expect(issued == std::vector<std::pair<std::uint64_t, std::uint64_t>>{{40, 1}, {41, 1}, {42, 18}, {43, 19}, {44, 19}},
        "issue receipts retain original epochs while take restamps skipped commands");

    // The origin is presentation-only: identical orders from every origin give identical commands.
    std::vector<tactical::PlayerCommand> by_origin;
    for (const auto origin : {ui::CommandOrigin::hud_button, ui::CommandOrigin::hotkey, ui::CommandOrigin::world_click,
             ui::CommandOrigin::minimap}) {
        ui::CommandScheduler fresh(local_player);
        static_cast<void>(fresh.issue(intent(ui::TacticalVerb::stop, {5}, {}, sim::invalid_entity_id, 0, origin)));
        auto taken = fresh.take(3);
        if (taken.size() == 1) by_origin.push_back(std::move(taken[0]));
    }
    expect(by_origin.size() == 4 && std::all_of(by_origin.begin(), by_origin.end(),
                                        [&](const auto& c) { return c == by_origin.front(); }),
        "UI-C1: the origin never reaches the command");

    // UI-C1 and UI-C2 end to end, at 1, 2 and 4 workers.
    const sim::InlineExecutor inline_executor;
    const Run world = play(world_script(), inline_executor);
    const Run hud = play(hud_script(), inline_executor);
    const Run noisy = play(noisy_hud_script(), inline_executor);
    expect(world.stream.size() == 3, "the world script issues three commands");
    expect(hud.stream == world.stream, "UI-C1: HUD-issued and world-issued orders give equal command streams");
    expect(hud.hashes == world.hashes, "UI-C1: and equal state hashes every tick");
    expect(noisy.stream == hud.stream && noisy.hashes == hud.hashes,
        "UI-C2: selection, modes and refused orders never enter the stream or the hash");

    // Without the UI: the recorded replay alone reproduces every hash.
    auto replayed = tactical::TacticalSession::from_replay(world.replay);
    expect(static_cast<bool>(replayed) && world.replay.commands == world.stream,
        "UI-C1: the replay records exactly the sink's commands");
    if (replayed) {
        auto session = std::move(replayed).value();
        std::vector<std::string> hashes;
        for (std::uint64_t tick = 0; tick < world.replay.final_tick_count; ++tick) {
            auto stepped = session.step(inline_executor);
            if (!stepped) break;
            hashes.push_back(stepped.value().state_sha256);
        }
        expect(hashes == world.hashes, "UI-C1: replay hashes are unchanged with and without the UI");
    }
    for (const std::size_t workers : {1U, 2U, 4U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        const Run threaded = play(noisy_hud_script(), executor);
        expect(threaded.stream == world.stream && threaded.hashes == world.hashes,
            "UI-C1/UI-C2 streams and hashes are identical at 1, 2 and 4 workers");
    }
}

// The live session (#80) steps on its own thread: the Godot main thread issues while the
// simulation thread takes at each tick boundary. One producer thread issues moves whose points
// encode their issue index while a consumer thread takes tick after tick. Every command must
// arrive exactly once, stamped for the tick that took it, in issue order, the stream must equal
// the one a single thread gives, and an intent issued after take(t) returned must land after t.
void command_scheduler_cross_thread() {
    constexpr std::uint64_t count = 20000;
    constexpr std::uint64_t first_sequence = 7;
    constexpr std::uint64_t first_tick = 3;
    const auto order = [](const std::uint64_t index) {
        return intent(ui::TacticalVerb::move, {static_cast<sim::EntityId>(1U + index % 3U)},
            point(static_cast<std::int64_t>(index), 0));
    };
    std::vector<tactical::PlayerCommand> expected;
    {
        ui::CommandScheduler serial(local_player, first_sequence, first_tick);
        for (std::uint64_t index = 0; index < count; ++index) static_cast<void>(serial.issue(order(index)));
        expected = serial.take(first_tick);
    }
    expect(expected.size() == count, "the serial reference stream is complete");
    for (int round = 0; round < 4; ++round) {
        ui::CommandScheduler scheduler(local_player, first_sequence, first_tick);
        // Every tick below `closed` has been taken.
        std::atomic<std::uint64_t> closed{first_tick};
        std::vector<std::uint64_t> earliest(count);
        std::vector<std::pair<std::uint64_t, std::vector<tactical::PlayerCommand>>> batches;
        std::thread consumer([&] {
            std::uint64_t received = 0;
            for (std::uint64_t tick = first_tick; received < count; ++tick) {
                auto batch = scheduler.take(tick);
                closed.store(tick + 1U, std::memory_order_release);
                received += batch.size();
                if (!batch.empty()) batches.emplace_back(tick, std::move(batch));
                if (tick % 64U == 0U) std::this_thread::yield();
            }
        });
        std::uint64_t refused = 0;
        for (std::uint64_t index = 0; index < count; ++index) {
            earliest[index] = closed.load(std::memory_order_acquire);
            if (!scheduler.issue(order(index))) ++refused;
            if (index % 97U == 0U) std::this_thread::yield();
        }
        consumer.join();

        std::vector<tactical::PlayerCommand> stream;
        bool stamped = true;
        bool after_close = true;
        std::uint64_t previous_tick = 0;
        for (auto& [tick, batch] : batches) {
            stamped = stamped && (stream.empty() || tick > previous_tick);
            previous_tick = tick;
            for (auto& command : batch) {
                stamped = stamped && command.key.tick == tick;
                const std::size_t index = stream.size();
                after_close = after_close && index < count && tick >= earliest[index];
                stream.push_back(std::move(command));
            }
        }
        expect(refused == 0 && stream.size() == count, "P2: every issued command is taken exactly once");
        expect(stamped, "P2: each batch is stamped for the tick that took it, ticks increasing");
        expect(after_close, "P2: an intent issued after take(t) returned never lands in tick t or earlier");
        bool same_order = stream.size() == expected.size();
        for (std::size_t index = 0; same_order && index < stream.size(); ++index) {
            same_order = stream[index].key.player_id == local_player
                && stream[index].key.sequence == expected[index].key.sequence
                && stream[index].units == expected[index].units && stream[index].payload == expected[index].payload;
        }
        expect(same_order, "P2: sequences and order equal the single-thread stream whatever the thread timing");
        expect(scheduler.pending() == 0 && scheduler.next_sequence() == first_sequence + count,
            "P2: nothing is left behind and no sequence is skipped");
    }
}

void input_routing_contracts() {
    using ui::InputClass;
    const ui::InputFocus unfocused{};
    const ui::InputFocus typing{false, true};
    const ui::InputFocus modal{true, false};
    const ui::InputFocus both{true, true};
    for (const auto input : {InputClass::key, InputClass::button_press, InputClass::button_release, InputClass::wheel,
             InputClass::motion}) {
        expect(ui::world_accepts(input, unfocused), "UI-I1: with no modal or text focus the world takes every unhandled event");
        expect(ui::world_accepts(input, modal) == (input == InputClass::button_release),
            "UI-I1: a modal dialog blocks the world except releases");
        expect(ui::world_accepts(input, both) == (input == InputClass::button_release),
            "UI-I1: modal and text focus together block the world except releases");
    }
    expect(!ui::world_accepts(InputClass::key, typing), "UI-I3: a focused edit box suppresses hotkeys and camera keys");
    for (const auto input : {InputClass::button_press, InputClass::button_release, InputClass::wheel, InputClass::motion}) {
        expect(ui::world_accepts(input, typing), "UI-I3: text focus leaves the pointer to the world");
    }

    // #4571: the position-only pointer feed ahead of the GUI obeys the same gates as the world path.
    {
        ui::PointerFeedState feed;
        expect(ui::world_feeds_pointer_position(feed), "#4571: a normal battle feeds the pointer over the HUD (edge scroll)");
        feed.focus = modal;
        expect(!ui::world_feeds_pointer_position(feed), "#4571: a modal dialog stops the pointer feed");
        feed = {};
        feed.focus = typing;
        expect(ui::world_feeds_pointer_position(feed), "#4571: a focused edit box leaves the pointer to the world");
        feed = {};
        feed.ready_phase = true;
        expect(!ui::world_feeds_pointer_position(feed), "#4571: the loading screen stops the pointer feed");
        feed = {};
        feed.camera_movie = true;
        expect(!ui::world_feeds_pointer_position(feed), "#4571: the camera movie stops the pointer feed");
        feed = {};
        feed.attract = true;
        expect(!ui::world_feeds_pointer_position(feed), "#4571: the demo battle stops the pointer feed");
    }

    {
        ui::PanWheel pan;
        expect(pan.turns(0.4F) == 0 && pan.turns(0.4F) == 0 && pan.turns(0.4F) == 1, "a slow pan adds up to one turn down");
        expect(pan.turns(-0.9F) == 0 && pan.turns(-0.2F) == -1, "a new direction starts from zero");
        expect(pan.turns(-2.95F) == -3, "a fast pan gives several turns, the rest of the last one counted");
        expect(pan.turns(0.0F) == 0 && pan.turns(std::numeric_limits<float>::quiet_NaN()) == 0, "no way, no turn");
    }

    ui::WorldPointerCapture capture;
    expect(!capture.active() && !ui::world_takes_before_gui(InputClass::motion, 0, capture),
        "without a world hold the GUI sees motion first");
    capture.pressed(2);
    capture.pressed(3);
    expect(capture.active() && capture.holds(2) && capture.holds(3) && !capture.holds(1), "holds track buttons");
    expect(ui::world_takes_before_gui(InputClass::motion, 0, capture), "a world hold takes motion before the GUI");
    expect(ui::world_takes_before_gui(InputClass::button_release, 2, capture), "and the release of a held button");
    expect(!ui::world_takes_before_gui(InputClass::button_release, 1, capture), "but not another button's release");
    expect(!ui::world_takes_before_gui(InputClass::button_press, 1, capture)
            && !ui::world_takes_before_gui(InputClass::wheel, 4, capture)
            && !ui::world_takes_before_gui(InputClass::key, 0, capture),
        "presses, wheel and keys always go to the GUI first");
    // #9910: a reinforcement unit held out of the pool keeps the GUI's mouse focus; only then does the world take the
    // press of the middle button ahead of the GUI (the camera law runs as without the held unit), nothing else.
    expect(!ui::world_takes_before_gui(InputClass::button_press, ui::middle_mouse_button, capture, false),
        "#9910: without a held pool unit the middle press goes to the GUI first");
    expect(ui::world_takes_before_gui(InputClass::button_press, ui::middle_mouse_button, capture, true),
        "#9910: a held pool unit lets the world take the middle press before the GUI");
    expect(!ui::world_takes_before_gui(InputClass::button_press, 1, capture, true)
            && !ui::world_takes_before_gui(InputClass::button_press, 2, capture, true),
        "#9910: the left and right presses (drop, cancel) stay with the GUI during the drag");
    expect(!ui::world_takes_before_gui(InputClass::wheel, 4, capture, true)
            && !ui::world_takes_before_gui(InputClass::key, 0, capture, true),
        "#9910: the wheel (the held unit's facing) and the keys stay with the GUI during the drag");
    {
        ui::WorldPointerCapture held;
        expect(!ui::world_takes_before_gui(InputClass::motion, 0, held, true),
            "#9910: a held pool unit alone does not make the world take motion");
        held.pressed(ui::middle_mouse_button);
        expect(ui::world_takes_before_gui(InputClass::motion, 0, held, true)
                && ui::world_takes_before_gui(InputClass::button_release, ui::middle_mouse_button, held, true),
            "#9910: once the world holds the middle button it takes the motion and the release before the GUI");
    }
    capture.released(2);
    expect(capture.active() && !capture.holds(2), "a release clears only its button");
    capture.released(3);
    expect(!capture.active(), "the hold ends with the last release");
    capture.pressed(0);
    capture.pressed(40);
    expect(!capture.active(), "out-of-range buttons are ignored");
    capture.pressed(1);
    capture.clear();
    expect(!capture.active(), "clear releases everything");

    ui::ModalHoldGuard guard;
    expect(!guard.changed(false) && !guard.open(), "no modal: nothing to cancel");
    expect(guard.changed(true) && guard.open(), "UI-I1: a modal opening cancels world holds");
    expect(!guard.changed(true), "only once while it stays open");
    expect(guard.changed(false) && !guard.open(), "UI-I1: and closing it cancels again");
    expect(!guard.changed(false), "then nothing until the next edge");
}

} // namespace

void land_garrison_click_contracts() {
    tactical::TacticalInstance local{};
    local.entity_id = 9;
    local.owner = local_player;
    const std::array<sim::EntityId, 2> seen{7, 9};
    expect(ui::land_garrison_controlled(local, local_player, true, seen)
        && !ui::land_garrison_controlled(local, local_player, false, seen)
        && !ui::land_garrison_controlled(local, local_player, true, {})
        && !ui::land_garrison_controlled(local, 2, true, seen), "only visible, owned and controlled bodies can host");
    local.script_hidden = true;
    expect(!ui::land_garrison_controlled(local, local_player, true, seen), "hidden hosts are unavailable");
    local.script_hidden = false;
    local.script_unselectable = true;
    expect(!ui::land_garrison_controlled(local, local_player, true, seen), "scripts can remove a host from selection");
    tactical::LandSessionContent content;
    units::LandGarrisonData hold;
    hold.host = true;
    hold.slots = 2;
    content.garrisons = {{10, hold}, {20, hold}, {30, hold}};
    ui::BattleUnit first;
    first.entity = 7; first.type = 10; first.part = 8; first.part_type = 20; first.own = true;
    first.box.low = {-1, -1, -1}; first.box.high = {1, 1, 1};
    auto second = first;
    second.part = 9;
    second.box.model_to_world[3] = 4;
    const std::array bodies{first, second};
    const auto picked = ui::pick_index({{4, 0, 5}, {0, 0, -1}}, bodies);
    expect(picked && *picked == 1, "LC-97: the release ray hits the second of two carriers on one root");
    if (!picked) return;
    const auto& hit = bodies[*picked];
    const std::vector<sim::EntityId> entrants{3, 7, 1}, selected{7};
    const auto click = [&](const ui::BattleUnit& body, const std::vector<sim::EntityId>& selection,
                           const ui::RightRelease gesture = ui::RightRelease::click,
                           const ui::OrderMode mode = ui::OrderMode::none, const ui::Modifiers modifiers = {}) {
        return ui::land_garrison_click(body, gesture, mode, modifiers, selection, content);
    };
    ui::CommandScheduler sink(local_player);
    sink.present_snapshot(0);
    auto unloading = hit;
    unloading.selectable = false;
    expect(!click(unloading, entrants), "a host a script made unselectable takes no boarding click");
    unloading.unloading = true;
    expect(click(unloading, entrants).has_value(), "LR5-14: squads can board a host whose own company is still unloading");
    const auto board = click(hit, entrants);
    const auto unload = click(hit, selected);
    expect(board && sink.issue(*board) && unload && sink.issue(*unload),
        "LC-97/98: ordinary world gestures schedule board and release");
    expect(board && !sink.issue(*board) && unload && !sink.issue(*unload),
        "a repeated click before the next tick cannot enqueue the same operation twice");
    const auto orders = sink.take(0);
    const auto* entry = orders.size() == 2 ? std::get_if<tactical::LandGarrisonPayload>(&orders[0].payload) : nullptr;
    const auto* release = orders.size() == 2 ? std::get_if<tactical::LandUnloadPayload>(&orders[1].payload) : nullptr;
    expect(entry && entry->host == 9 && entry->bone == 0 && orders[0].units == std::vector<sim::EntityId>{1, 3},
        "LC-97: board with sorted entrant roots, excluding the host team");
    expect(release && release->all && release->occupant == sim::invalid_entity_id && orders[1].units == std::vector<sim::EntityId>{9},
        "LC-98: select the root and release only the clicked member's occupants");
    sink.present_snapshot(1);
    expect(sink.reservations().empty(), "garrison requests retire on the completed frame");

    ui::BattleUnit bunker;
    bunker.entity = 12; bunker.type = 30; bunker.own = true;
    const auto into = click(bunker, selected);
    const auto out = click(bunker, {12});
    expect(into && into->target == 12 && out && out->verb == ui::TacticalVerb::land_unload
        && out->units == std::vector<sim::EntityId>{12}, "a structure is its own host and selection root");
    auto plain = hit;
    plain.part_type = 40;
    expect(!click(plain, selected), "a sibling cannot use the role inherited from another member");
    auto& company = content.companies.emplace_back();
    company.type = 10; company.company.team_garrison.host = true;
    const auto team = click(plain, selected);
    expect(team && team->units == selected, "an authored team host uses the team itself");
    expect(!click(hit, {}) && !click(hit, selected, ui::RightRelease::compass)
        && !click(hit, selected, ui::RightRelease::click, ui::OrderMode::move)
        && !click(hit, selected, ui::RightRelease::click, ui::OrderMode::none, {false, true, true}),
        "empty selection, drags, explicit modes and modified orders keep their ordinary routes");
    for (auto flag : {&ui::BattleUnit::controlled, &ui::BattleUnit::own, &ui::BattleUnit::mouse_sensitive,
                      &ui::BattleUnit::selectable, &ui::BattleUnit::selection_denied, &ui::BattleUnit::hostile,
                      &ui::BattleUnit::neutral, &ui::BattleUnit::decoration}) {
        auto denied = hit;
        denied.*flag = !(hit.*flag);
        expect(!click(denied, selected), "an ineligible hit never produces a garrison action");
    }
    auto friendly = hit;
    friendly.controlled = false;
    expect(ui::land_garrison_click(friendly, ui::RightRelease::click, ui::OrderMode::none, {}, selected, content, true)
        && !click(friendly, selected), "LR8-18: an ally's community body takes the order without being controlled");
    expect(!sink.issue(intent(ui::TacticalVerb::land_unload, {8, 9}))
        && !sink.issue(intent(ui::TacticalVerb::land_unload, {8}, {}, 8))
        && !sink.issue(intent(ui::TacticalVerb::land_garrison, {1}))
        && !sink.issue(intent(ui::TacticalVerb::land_garrison, {1}, {}, 1))
        && sink.take(1).empty(), "invalid garrison intents leave the scheduler empty");

    // LC-98: each occupant has a card after the host's own; a click on it releases that one.
    std::vector<ui::CardUnit> display(1);
    display.front().id = 9; display.front().type = "bunker";
    auto layout = ui::layout_unit_cards(display, 24);
    std::vector<ui::CardUnit> passengers(2);
    passengers[0].id = 31; passengers[0].type = "trooper"; passengers[0].health = 0.5;
    passengers[1].id = 32; passengers[1].type = "trooper";
    ui::add_passenger_cards(layout, display, passengers, 24);
    expect(layout.cards.size() == 3 && layout.cards[1].slot == 2 && layout.cards[2].slot == 3 && display.size() == 3
        && layout.cards[1].passenger && layout.cards[1].health_level < layout.cards[2].health_level,
        "LC-98: occupants stack two to a column after the host's card");
    expect(!ui::passenger_click(layout, display, 0) && ui::passenger_click(layout, display, 2) == sim::EntityId{31}
        && ui::passenger_click(layout, display, 3) == sim::EntityId{32} && !ui::passenger_click(layout, display, 4),
        "LC-98: only an occupant's card names an occupant");
    std::vector<ui::CardUnit> five_display(1);
    five_display.front().id = 9; five_display.front().type = "bunker";
    auto five = ui::layout_unit_cards(five_display, 24);
    std::vector<ui::CardUnit> squads(5);
    for (std::size_t i = 0; i < squads.size(); ++i) { squads[i].id = 41 + i; squads[i].type = "trooper"; }
    ui::add_passenger_cards(five, five_display, squads, 24);
    expect(five.borders.size() == 4 && five.borders[1].piece == ui::BorderPiece::left
        && five.borders[2].piece == ui::BorderPiece::centre && five.borders[3].piece == ui::BorderPiece::right
        && ui::passenger_click(five, five_display, 6) == sim::EntityId{45},
        "LC-98: five occupants fill three columns framed as one group");
    ui::CommandScheduler cards(local_player);
    cards.present_snapshot(0);
    expect(cards.issue(intent(ui::TacticalVerb::land_unload, {9}, {}, 31))
        && cards.issue(intent(ui::TacticalVerb::land_unload, {9}, {}, 32))
        && !cards.issue(intent(ui::TacticalVerb::land_unload, {9}, {}, 31)),
        "two occupants may be released in one tick, each once");
    const auto released = cards.take(0);
    const auto* card_release = released.size() == 2 ? std::get_if<tactical::LandUnloadPayload>(&released[0].payload) : nullptr;
    expect(card_release && !card_release->all && card_release->occupant == 31 && released[0].units == std::vector<sim::EntityId>{9},
        "LC-98: the card's command names the host and that occupant only");

    // LC-109: the garrison and vacated sounds follow the published occupants.
    ui::GarrisonInside inside;
    std::vector<tactical::LandPassengerView> occupants(2);
    occupants[0].host = 9; occupants[0].entrant = 31; occupants[0].owner = 1;
    occupants[1].host = 9; occupants[1].entrant = 32; occupants[1].owner = 2;
    const auto entered = ui::garrison_changes(inside, occupants);
    expect(entered.size() == 2 && entered[0].entered && entered[0].entrant == 31 && entered[0].host == 9 && entered[1].entered
        && ui::garrison_changes(inside, occupants).empty(), "LC-109: one entry per squad, once");
    occupants.erase(occupants.begin());
    const auto left = ui::garrison_changes(inside, occupants);
    expect(left.size() == 1 && !left[0].entered && left[0].entrant == 31 && left[0].host == 9 && left[0].owner == 1
        && inside.size() == 1, "LC-109: the released squad is the one that leaves, still its owner's");
}

void paused_reservation_contracts() {
    ui::CommandScheduler scheduler(local_player);
    scheduler.present_snapshot(4);
    ui::TacticalIntent request; request.units = {1}; request.verb = ui::TacticalVerb::ability;
    request.unit_ability = tactical::AbilityKind::ion_cannon_shot; request.target = 2;
    expect(static_cast<bool>(scheduler.issue(request)), "paused activation reserves its ability");
    request.target = 3;
    expect(!scheduler.issue(request), "changing target cannot consume the same pending ability twice");
    scheduler.present_snapshot(6);
    expect(scheduler.consumed(request), "an untaken command cannot be acknowledged by an unrelated newer snapshot");
    const auto taken = scheduler.take(7);
    expect(taken.size() == 1 && scheduler.consumed(request), "handoff keeps presentation reservation");
    expect(scheduler.reservations()[0].execution_tick == 7,
        "offline handoff records its actual execution tick for live-ledger projection");
    scheduler.present_snapshot(7);
    expect(scheduler.consumed(request), "execution tick snapshot still predates its effect");
    scheduler.present_snapshot(8);
    expect(!scheduler.consumed(request), "next completed snapshot retires the restamped command");
    for (const auto verb : {ui::TacticalVerb::pad_build, ui::TacticalVerb::pad_sell,
                           ui::TacticalVerb::repair_hardpoint, ui::TacticalVerb::special_fire}) {
        ui::CommandScheduler sink(local_player); sink.present_snapshot(0);
        request.verb = verb; request.hardpoint = 0;
        expect(static_cast<bool>(sink.issue(request)) && !sink.issue(request), "one consumed entity action per snapshot");
    }
    ui::CommandScheduler selling(local_player); selling.present_snapshot(0);
    request.verb = ui::TacticalVerb::pad_sell;
    expect(static_cast<bool>(selling.issue(request)), "sale consumes child entity");
    request.verb = ui::TacticalVerb::guard;
    expect(!selling.issue(request), "repeated sale gesture cannot fall through into an order for sold child");
    ui::CommandScheduler lan(local_player, 0, 0, [] { return 2U; });
    lan.present_snapshot(2); request.verb = ui::TacticalVerb::ability;
    expect(static_cast<bool>(lan.issue(request)), "LAN ability admitted");
    static_cast<void>(lan.take(2)); lan.present_snapshot(3);
    expect(lan.consumed(request), "LAN producer epoch is not an execution receipt");
    lan.present_result(0);
    expect(!lan.consumed(request), "LAN command result releases reservation");

    expect(static_cast<bool>(lan.issue(request)), "LAN reservation for a lost result admitted");
    static_cast<void>(lan.take(3));
    const auto gap_revision = lan.reservation_revision();
    lan.present_event_gap(20);
    expect(lan.consumed(request), "a producer epoch is never a lost execution receipt");
    lan.note_execution(1, 25);
    lan.present_event_gap(25);
    expect(lan.consumed(request), "gap ends before the command completes");
    lan.present_event_gap(26);
    expect(!lan.consumed(request) && lan.reservation_revision() == gap_revision + 1,
        "lost completed result clears reservation and invalidates its projection");
    expect(static_cast<bool>(lan.issue(request)), "cleared LAN action can be retried");
    lan.present_event_gap(100);
    expect(lan.consumed(request), "lost gap preserves a newly queued command");
    static_cast<void>(lan.take(3));
    lan.note_execution(2, 120);
    lan.present_snapshot(120);
    expect(lan.consumed(request), "LAN snapshot at execution tick still predates its effect");
    lan.present_snapshot(121);
    expect(!lan.consumed(request), "LAN snapshot releases after execution without filtered command results");

    tactical::EconomyView ledger; ledger.credits = sim::math::Fixed::from_raw(1000 * sim::math::Fixed::scale);
    ledger.pool = {11, 11}; ledger.pool_tokens = {40, 41}; ledger.population_cap = 3;
    tactical::BuildOption option; option.type = 11; option.price = sim::math::Fixed::from_raw(500 * sim::math::Fixed::scale);
    option.build_frames = 30; option.population = 2;
    auto option_of = [&](sim::EntityId, tactical::TypeId) { return &option; };
    ui::TacticalIntent buy; buy.verb = ui::TacticalVerb::buy; buy.units = {1}; buy.type = 11;
    ui::TacticalIntent drop; drop.verb = ui::TacticalVerb::reinforce; drop.type = 11;
    {
        ui::CommandScheduler paused(local_player);
        paused.present_snapshot(5);
        ui::TacticalIntent move;
        move.verb = ui::TacticalVerb::move;
        move.units = {1};
        move.destination = point(2, 3);
        ui::TacticalIntent cancel_entry;
        cancel_entry.verb = ui::TacticalVerb::cancel;
        cancel_entry.queue_entry_id = 7;
        expect(paused.issue(move) && paused.issue(buy) && paused.issue(cancel_entry) && paused.issue(drop),
            "TMC-08: movement and economy commands enter the same scheduler");
        const auto batch = paused.take_paused_economy(5);
        expect(batch.size() == 3 && std::holds_alternative<tactical::BuyPayload>(batch[0].payload)
                && std::holds_alternative<tactical::CancelPayload>(batch[1].payload)
                && std::holds_alternative<tactical::ReinforcePayload>(batch[2].payload),
            "TMC-08: paused economy commands keep issue order");
        paused.settle_paused_economy(batch, {});
        const auto resumed = paused.take(5);
        expect(paused.reservations().empty() && resumed.size() == 1 && !batch.empty()
                && resumed.front().key.sequence > batch.back().key.sequence,
            "TMC-08: no duplicate preview and the earlier move remains admissible");
    }
    {
        ui::CommandScheduler paused(local_player);
        paused.present_snapshot(5);
        expect(bool(paused.issue(buy)), "a purchase races a held command");
        paused.settle_paused_economy({}, {}, {}, 1);
        const auto batch = paused.take_paused_economy(5);
        const auto pending = paused.reservations();
        expect(batch.size() == 1 && batch.front().key.sequence >= 1 && pending.size() == 1
                && pending.front().sequence == batch.front().key.sequence,
            "a held command advances queued producer keys and their reservations together");
        paused.settle_paused_economy({}, {}, batch);
        expect(paused.reservations().empty() && paused.pending() == 0, "a refusal retires the rekeyed reservation");
    }
    const std::vector<ui::PendingCommand> rows{{5, 0, buy}, {5, 1, drop}};
    const auto billed_later = ui::pending_economy(ledger, rows, option_of, std::nullopt, true);
    expect(billed_later.credits == ledger.credits && billed_later.queues[0].size() == 1
        && billed_later.queues[0][0].paid == sim::math::Fixed{}, "PU-15: a pay-as-you-go buy previews no debit");
    const auto projected = ui::pending_economy(ledger, rows, option_of);
    expect(projected.credits.raw() == 500 * sim::math::Fixed::scale && projected.queues[0].size() == 1,
        "pending buy consumes money and queue capacity");
    expect(projected.queues[0][0].entry_id == 0, "pending buy cannot forge an authoritative cancel identity");
    auto executed_rows = rows;
    for (auto& row : executed_rows) row.execution_tick = 5;
    const auto before_execution = ui::pending_economy(ledger, executed_rows, option_of, 5);
    expect(before_execution.queues[0] == projected.queues[0], "execution tick alone does not prematurely remove the preview");
    const auto after_execution = ui::pending_economy(projected, executed_rows, option_of, 6);
    expect(after_execution.queues == projected.queues && after_execution.credits == projected.credits
        && after_execution.population == projected.population, "snapshot projection never repeats an already executed purchase or reinforcement");
    auto campaign_ledger = ledger;
    campaign_ledger.pool = {11, 11, 11};
    campaign_ledger.pool_tokens = {40, 41, 42};
    campaign_ledger.reserves = {{40, 11, 2, false}, {41, 11, 5, false}, {42, 11, 3, true}};
    auto campaign_drop = drop;
    campaign_drop.reinforcement_token = 41;
    auto restricted_drop = drop;
    restricted_drop.reinforcement_token = 42;
    const std::vector<ui::PendingCommand> campaign_rows{
        {5, 0, campaign_drop}, {5, 1, campaign_drop}, {5, 2, restricted_drop}};
    const auto campaign_projection = ui::pending_economy(campaign_ledger, campaign_rows, option_of);
    expect(campaign_projection.population == 5 && campaign_projection.pool_tokens == std::vector<std::uint64_t>{40, 42}
        && campaign_projection.reserves == std::vector<tactical::ReserveView>{{40, 11, 2, false}, {42, 11, 3, true}},
        "campaign reservation consumes its persistent token and original population once, preserving restrictions");
    ui::TacticalIntent synthetic_cancel; synthetic_cancel.verb = ui::TacticalVerb::cancel;
    const auto next_sequence = scheduler.next_sequence();
    expect(!scheduler.issue(synthetic_cancel) && scheduler.next_sequence() == next_sequence,
        "zero cancel identity queues nothing and consumes no sequence");
    const std::vector<ui::PendingCommand> synthetic_cancels{{5, 0, synthetic_cancel}};
    const auto unchanged = ui::pending_economy(projected, synthetic_cancels, option_of);
    expect(unchanged.credits == projected.credits && unchanged.queues == projected.queues,
        "zero cancel identity cannot preview a refund for a pending purchase");

    tactical::ProductionCounts base;
    base.owned_player = 1; base.owned_allies = 2;
    base.current_player = 3; base.current_allies = 6;
    base.queued_allies = 1; base.lifetime_player = 4; base.lifetime_allies = 8;
    const auto pending_counts = ui::pending_production_counts(base, ledger, 5, rows, option_of, 11);
    expect(pending_counts.queued_player == 1 && pending_counts.queued_allies == 2
        && pending_counts.current_player == 4 && pending_counts.current_allies == 7
        && pending_counts.owned_player == 1 && pending_counts.owned_allies == 2
        && pending_counts.lifetime_player == 4 && pending_counts.lifetime_allies == 8,
        "pending purchase counts once and retains owned, pool, ally and lifetime counts");
    // Purchase-ahead: the atomic live read already contains the pending command.
    auto ahead = base; ++ahead.current_player; ++ahead.current_allies;
    ++ahead.queued_player; ++ahead.queued_allies;
    auto executed = rows;
    for (auto& row : executed) { row.handed_off = true; row.execution_tick = 5; }
    const auto ahead_counts = ui::pending_production_counts(ahead, projected, 6, executed, option_of, 11);
    expect(ahead_counts.current_player == pending_counts.current_player
        && ahead_counts.queued_player == pending_counts.queued_player
        && ahead_counts.current_allies == pending_counts.current_allies
        && ahead_counts.queued_allies == pending_counts.queued_allies,
        "world one tick ahead cannot double-count an executed pending purchase");
    // Completion-ahead: queue -> pool leaves current unchanged. The presented
    // ledger still has the queue entry, but must not be used with these live counts.
    auto finished = ahead; --finished.queued_player; --finished.queued_allies;
    auto finished_ledger = projected;
    finished_ledger.queues[0].clear(); finished_ledger.pool.push_back(11);
    const auto finished_counts = ui::pending_production_counts(finished, finished_ledger, 7, executed, option_of, 11);
    expect(finished_counts.current_player == ahead.current_player
        && finished_counts.current_allies == ahead.current_allies
        && finished_counts.queued_player == 0 && finished_counts.queued_allies == base.queued_allies,
        "completion ahead of presentation cannot overcount current player or allies");
    // The exact review arithmetic: presented current=5 and queue=2, world
    // current=5 and queue=1. No reservations; current must remain 5, not 6.
    tactical::ProductionCounts review_base;
    review_base.current_player = 5; review_base.current_allies = 5;
    review_base.queued_player = 1; review_base.queued_allies = 1;
    auto review_ledger = ledger;
    review_ledger.queues[0].push_back({11, 1, option.price, 30, 35, 90});
    const auto review_counts = ui::pending_production_counts(review_base, review_ledger, 7, {}, option_of, 11);
    expect(review_counts.current_player == 5 && review_counts.current_allies == 5,
        "F1 completion-ahead arithmetic remains at five");
    const auto future_counts = ui::pending_production_counts(base, ledger, 5, executed, option_of, 11);
    expect(future_counts.current_player == pending_counts.current_player,
        "execution at completed tick is still pending until the next completed step");
    auto cancel_ledger = projected;
    cancel_ledger.queues[0][0].entry_id = 90;
    ui::TacticalIntent count_cancel; count_cancel.verb = ui::TacticalVerb::cancel; count_cancel.queue_entry_id = 90;
    const std::vector<ui::PendingCommand> count_cancels{{6, 2, count_cancel, false, {}}};
    const auto cancelled_counts = ui::pending_production_counts(ahead, cancel_ledger, 6, count_cancels, option_of, 11);
    expect(cancelled_counts.current_player == base.current_player
        && cancelled_counts.queued_allies == base.queued_allies,
        "unexecuted cancellation replaces only the live local queue contribution");
    expect(projected.pool == std::vector<tactical::TypeId>{11} && projected.pool_tokens == std::vector<std::uint64_t>{41}
        && projected.population == 2, "pending drop consumes one pool entry and reserves its population");
    ledger.queues[0].push_back({11, 1, option.price, 30, 35, 90});
    ui::TacticalIntent cancel; cancel.verb = ui::TacticalVerb::cancel; cancel.queue_entry_id = 90;
    const std::vector<ui::PendingCommand> cancels{{5, 0, cancel}};
    const auto refunded = ui::pending_economy(ledger, cancels, option_of);
    expect(refunded.queues[0].empty() && refunded.credits.raw() == 1500 * sim::math::Fixed::scale,
        "pending cancel hides exact identity and previews one refund");
    ui::CommandScheduler cancelling(local_player); cancelling.present_snapshot(0);
    expect(static_cast<bool>(cancelling.issue(cancel)) && !cancelling.issue(cancel), "duplicate cancellation reserves no second refund");
    request.verb = ui::TacticalVerb::move;
    expect(static_cast<bool>(cancelling.issue(request)) && static_cast<bool>(cancelling.issue(request)), "paused replacement orders stay legal");
}

int main() {
    {
        tactical::Event gift{5, tactical::EventKind::controller_changed, 1, 4, 7, tactical::OrderKind::gift};
        gift.previous_controller = {11}; gift.controller = {12};
        auto member = gift; member.unit = 8;
        const std::array transfer{gift, member};
        expect(presentation::audio::gift_notifications(transfer, {11}) == 1, "giver hears one cue per committed gift");
        expect(presentation::audio::gift_notifications(transfer, {12}) == 1, "receiver hears one cue per committed gift");
        expect(presentation::audio::gift_notifications(transfer, {13}) == 0, "other seats hear no gift cue");
        expect(presentation::audio::gift_notifications(transfer, {}) == 0, "observer hears no gift cue");
        auto second = gift; ++second.sequence;
        const std::array two{gift, member, second};
        expect(presentation::audio::gift_notifications(two, {11}) == 2, "separate gifts in one tick retain separate cues");
        auto other_seat = member; other_seat.previous_controller = {13};
        const std::array mixed{gift, other_seat};
        expect(presentation::audio::gift_notifications(mixed, {12}) == 1, "units from two previous seats play one receiver cue");
        expect(presentation::audio::gift_notifications(mixed, {11}) == 1 && presentation::audio::gift_notifications(mixed, {13}) == 1,
            "each previous seat hears its own single cue");
        second.kind = tactical::EventKind::order_rejected;
        expect(presentation::audio::gift_notifications(std::span(&second, 1), {11}) == 0, "rejected gifts are silent");
        second = gift; second.controller = second.previous_controller;
        expect(presentation::audio::gift_notifications(std::span(&second, 1), {11}) == 0, "unchanged controller is silent");
    }
    {
        ui::CommandScheduler scheduler(local_player, 7, 10);
        auto fire = intent(ui::TacticalVerb::special_fire, {91});
        fire.target = 92;
        expect(static_cast<bool>(scheduler.issue(fire)), "WSW-31: special click schedules a source without selecting it");
        const auto commands = scheduler.take(10);
        expect(commands.size() == 1 && commands[0].key.player_id == local_player
            && commands[0].key.sequence == 7 && commands[0].units == std::vector<sim::EntityId>{91}
            && std::get<tactical::SpecialFirePayload>(commands[0].payload)
                == tactical::SpecialFirePayload{92, tactical::SpecialFireAdmission::player},
            "WSW-31: player admission and object identity reach the replay scheduler");
        fire.target = 0;
        expect(!scheduler.issue(fire), "WSW-31: empty target queues no shot");
        fire.target = 92; fire.units = {91, 93};
        expect(!scheduler.issue(fire) && scheduler.next_sequence() == 8, "WSW-31: multiple sources use no sequence");
        const auto one = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
        const auto half = sim::math::Fixed::from_raw(sim::math::Fixed::scale / 2);
        using State = ui::SpecialWeaponAvailability;
        expect(ui::special_weapon_pick_target(8, 74) == 74,
            "MC-10: special targeting keeps the bomber craft instead of its squadron container");
        expect(ui::special_weapon_pick_target(7, sim::invalid_entity_id) == 7,
            "MC-10: an ordinary valid target keeps its identity");
        expect(ui::special_weapon_pick_target(8, sim::invalid_entity_id, true) == sim::invalid_entity_id
            && ui::special_weapon_pick_target(8, 74, true) == sim::invalid_entity_id,
            "MC-11: an icon refuses both its container and a world craft underneath it");
        expect(ui::special_weapon_availability(false, true, true, one) == State::unavailable,
            "WSW-28: setup disables a ready source");
        expect(ui::special_weapon_availability(true, false, true, one) == State::unavailable,
            "WSW-28: missing station/source disables the button");
        expect(ui::special_weapon_availability(true, true, false, one) == State::unavailable,
            "WSW-12: ready does not replace purchase permission");
        expect(ui::special_weapon_availability(true, true, true, {}) == State::purchased,
            "WSW-28: enabled but unavailable manual gun cannot activate");
        expect(ui::special_weapon_availability(true, true, true, half) == State::charging,
            "WSW-27: partial recharge disables activation");
        expect(ui::special_weapon_availability(true, true, true, one) == State::ready,
            "WSW-16: full readiness permits activation");
        ui::SpecialWeaponButton button;
        expect(button.dial() == 1.0 && !button.enabled(), "WSW-29: zero dial and disabled are independent");
        button.readiness = half;
        expect(button.dial() == 0.5, "WSW-29: positive readiness reaches the dial unchanged");
        const std::vector<tactical::SnapshotPlayer> players{{1, 1, false}, {2, 2, true}, {3, 1, false}, {4, 2, false}};
        tactical::TacticalInstance source, target;
        source.entity_id = 91; source.owner = 1;
        source.planetary_weapon = tactical::TacticalInstance::PlanetaryWeaponView{};
        source.planetary_weapon->valid_targets = 6;
        target.entity_id = 92; target.owner = 2; target.category_bits = 2;
        const auto valid = [&] {
            const auto admitted = tactical::manual_special_fire_admission(players, source, target, false);
            return admitted && admitted.value().has_value();
        };
        expect(valid(), "WSW-13: planetary HUD admission includes non-allied neutral targets");
        target.owner = 4;
        expect(valid(), "WSW-13: planetary HUD admission includes ordinary enemies");
        target.owner = 3;
        expect(!valid(), "WSW-13: planetary HUD admission rejects allies");
        target.owner = 2; target.category_bits = 1;
        expect(!valid(), "WSW-13: planetary HUD admission rejects disjoint categories");
        target.category_bits = 2; target.durability.emplace();
        expect(!valid(), "WSW-13: planetary HUD admission rejects dead targets");
        target.durability.reset(); target.entity_id = source.entity_id;
        expect(!valid(), "WSW-13: planetary HUD admission rejects its source");
    }
    {
        ui::CommandScheduler scheduler(local_player);
        ui::OrderInput input(scheduler);
        input.set_selection({1});
        auto issued = input.world_command(at(point(100, 0)), ui::CommandOrigin::world_click,
            ui::OrderModifiers{false, false, true});
        expect(issued && issued.value(), "WHZ-08a: right double click issues a movement order");
        auto commands = scheduler.take(0);
        const auto* move = commands.size() == 1 ? std::get_if<tactical::MovePayload>(&commands[0].payload) : nullptr;
        expect(move && move->through_hazards, "WHZ-08a: double click survives input and command scheduling");
        tactical::TacticalReplay replay{setup(), 1, commands};
        auto bytes = tactical::write_replay(replay);
        expect(static_cast<bool>(bytes), "WHZ-08a: explicit hazard movement has a valid replay encoding");
        if (bytes) {
            auto parsed = tactical::parse_replay(bytes.value());
            expect(parsed && parsed.value() == replay, "WHZ-08a: hazard movement replay round trips");
        }
        const auto script = [](const bool through) {
            return Script{
                {0, [through](ui::OrderInput& in) {
                    in.set_selection({1});
                    const auto result = in.world_command(at(point(100, 0)), ui::CommandOrigin::world_click,
                        ui::OrderModifiers{false, false, through});
                    expect(result && result.value(), "WHZ-08a: movement submits for canonical flag contract");
                }},
                {2, [](ui::OrderInput& in) { check(in, in.stop(ui::CommandOrigin::hotkey), "WHZ-08a: stop replaces the prior movement flag"); }},
            };
        };
        const sim::InlineExecutor executor;
        const auto ordinary = play(script(false), executor, 3);
        const auto forced = play(script(true), executor, 3);
        expect(ordinary.hashes.size() == 3 && forced.hashes.size() == 3
            && ordinary.hashes[0] != forced.hashes[0] && ordinary.hashes[2] == forced.hashes[2],
            "WHZ-08a: MVHZ binds a retained flag even without motion and disappears on replacement");
        issued = input.world_command(at(point(100, 0), 10, true), ui::CommandOrigin::world_click,
            ui::OrderModifiers{false, false, true});
        commands = scheduler.take(1);
        expect(issued && commands.size() == 1 && std::holds_alternative<tactical::AttackPayload>(commands[0].payload),
            "WHZ-08a: double click on an enemy retains the ordinary attack command");
    }
    {
        auto sell = intent(ui::TacticalVerb::pad_sell, {91});
        ui::CommandScheduler scheduler(local_player);
        expect(static_cast<bool>(scheduler.issue(sell)), "WBP-30 sale schedules one selected child");
        const auto commands = scheduler.take(0);
        expect(commands.size() == 1 && commands.front().units == std::vector<sim::EntityId>{91}
            && std::holds_alternative<tactical::PadSellPayload>(commands.front().payload),
            "WBP-30 sale reaches the recorded command stream");
        sell.units.clear();
        expect(!scheduler.issue(sell), "sale requires a child");
        sell.units = {91, 92};
        expect(!scheduler.issue(sell), "sale refuses multiple children");
    }
    {
        auto build = intent(ui::TacticalVerb::pad_build, {91});
        build.type = 123;
        const auto payload = ui::command_payload(build);
        expect(payload && std::holds_alternative<tactical::PadBuildPayload>(payload.value()),
            "WBP-36 palette dispatches the pad build payload");
        if (payload) {
            const auto* pad = std::get_if<tactical::PadBuildPayload>(&payload.value());
            expect(pad && pad->type == 123, "UC type survives dispatch");
        }
        ui::CommandScheduler scheduler(local_player);
        expect(static_cast<bool>(scheduler.issue(build)), "the palette request queues");
        const auto commands = scheduler.take(0);
        expect(commands.size() == 1 && commands.front().units == std::vector<sim::EntityId>{91},
            "the parent pad survives dispatch to the replay command");
        build.units.push_back(92);
        expect(!scheduler.issue(build), "a pad request cannot become a multi-station purchase");
    }

    {
        ui::CommandScheduler scheduler(local_player);
        ui::OrderInput input(scheduler);
        input.set_selection({1});
        input.arm(ui::OrderMode::waypoint);
        expect(input.world_command(at(point(200, 300), 10, true)).value()
            && input.mode() == ui::OrderMode::waypoint, "HCB-57: hostile point placement retains waypoint mode");
        expect(input.world_command(at(point(400, 300)), ui::CommandOrigin::minimap).value(),
            "HCB-57: minimap point placement shares the waypoint command path");
        const auto commands = scheduler.take(0);
        expect(commands.size() == 2 && std::get<tactical::MovePayload>(commands[0].payload).append
            && std::get<tactical::MovePayload>(commands[1].payload).append,
            "HCB-60: persistent waypoint input records append moves");
        expect(input.world_command(at(point(500, 300)), ui::CommandOrigin::world_click, {true, true, false}).value(),
            "HCB-57: Ctrl+Alt suppresses queuing even while waypoint is armed");
        expect(std::holds_alternative<tactical::GuardPayload>(scheduler.take(1)[0].payload)
            && input.mode() == ui::OrderMode::waypoint, "HCB-57: guard modifier preserves the armed waypoint toggle");
        input.cancel_mode();
        expect(input.world_command(at(point(500, 300)), ui::CommandOrigin::world_click, {false, true, false}).value(),
            "HCB-57: Alt alone appends point movement");
        expect(std::get<tactical::MovePayload>(scheduler.take(2)[0].payload).append,
            "HCB-57: Alt queue modifier survives the scheduler");
        expect(input.world_command(at(point(500, 300)), ui::CommandOrigin::world_click, {true, true, false}).value(),
            "HCB-57: Ctrl+Alt remains guard");
        expect(std::holds_alternative<tactical::GuardPayload>(scheduler.take(3)[0].payload),
            "HCB-57: guard suppresses append movement");
    }
    selection_scope_contracts();
    command_sink_contracts();
    {
        auto barrage = intent(ui::TacticalVerb::ability, {91});
        barrage.unit_ability = tactical::AbilityKind::barrage;
        barrage.ability_action = tactical::AbilityAction::activate;
        barrage.destination = {eawr::sim::math::Fixed::from_raw(17), eawr::sim::math::Fixed::from_raw(-31), {}};
        const auto payload = ui::command_payload(barrage);
        const auto* area = payload ? std::get_if<tactical::AreaAbilityPayload>(&payload.value()) : nullptr;
        expect(area && area->ability == tactical::AbilityKind::barrage && area->point == barrage.destination,
            "WAD-38: BARRAGE world point becomes the admitted area command without an object target");
        barrage.ability_action = tactical::AbilityAction::deactivate;
        const auto ended = ui::command_payload(barrage);
        const auto* ability = ended ? std::get_if<tactical::AbilityPayload>(&ended.value()) : nullptr;
        expect(ability && ability->ability == tactical::AbilityKind::barrage
            && ability->action == tactical::AbilityAction::deactivate && !ability->position,
            "WAD-38: BARRAGE cancellation retains its ordinary ability command");
    }
    for (const auto point_kind : {tactical::AbilityKind::weaken_enemy, tactical::AbilityKind::fow_reveal_ping}) {
        auto weaken = intent(ui::TacticalVerb::ability, {91});
        weaken.unit_ability = point_kind;
        weaken.ability_action = tactical::AbilityAction::activate;
        weaken.destination = {eawr::sim::math::Fixed::from_raw(17), eawr::sim::math::Fixed::from_raw(-31), {}};
        const auto payload = ui::command_payload(weaken);
        const auto* ability = payload ? std::get_if<tactical::AbilityPayload>(&payload.value()) : nullptr;
        expect(ability && ability->position == weaken.destination && ability->target == 0,
            "weaken/ping world point survives the command sink without an object target");
        weaken.ability_action = tactical::AbilityAction::deactivate;
        const auto ended = ui::command_payload(weaken);
        expect(ended && !std::get<tactical::AbilityPayload>(ended.value()).position,
            "a non-activation carries no world point");
    }
    {
        ui::CommandScheduler scheduler(local_player);
        auto repair = intent(ui::TacticalVerb::repair_hardpoint, {91});
        repair.hardpoint = 3;
        expect(static_cast<bool>(scheduler.issue(repair)), "WSL-40: repair click schedules one station");
        const auto commands = scheduler.take(0);
        expect(commands.size() == 1 && commands[0].key.player_id == local_player
            && commands[0].units == std::vector<sim::EntityId>{91}
            && std::get<tactical::RepairHardpointPayload>(commands[0].payload).hardpoint == 3,
            "WSL-40: scheduler stamps the station, index and paying player for replay");
        repair.units = {91, 92};
        expect(!scheduler.issue(repair), "WSL-40: repair rejects multiple stations");
        repair.units = {91}; repair.hardpoint = tactical::attack_hull;
        expect(!scheduler.issue(repair), "WSL-40: repair requires a hardpoint rather than hull");
    }
    // #2328: exercise the viewer's dispatch helper with a buffered engine. An
    // engaged optional containing an empty standalone scope must NOT flush.
    {
        struct BufferedInput {
            ui::CommandScheduler& scheduler;
            std::vector<ui::TacticalIntent> events;
            unsigned flushes{};
            void parse_input_event(const ui::TacticalIntent& event) { events.push_back(event); }
            void flush_buffered_events() {
                ++flushes;
                for (const auto& event : events) expect(static_cast<bool>(scheduler.issue(event)), "scripted order accepted");
                events.clear();
            }
        };
        ui::CommandScheduler standalone(local_player);
        BufferedInput engine{standalone, {}, 0};
        std::optional<ui::CommandScheduler::IntentEpochScope> epoch;
        epoch.emplace(standalone.capture_intent_epoch());
        presentation::godot_backend::dispatch_scripted_input(engine, intent(ui::TacticalVerb::move, {1}, point(50, 60)), epoch);
        expect(engine.flushes == 0 && standalone.pending() == 0,
            "standalone scripted input remains buffered during replay");
        expect(standalone.take(4).empty(), "standalone closes the current tick before normal input dispatch");
        epoch.reset();
        engine.flush_buffered_events(); // The engine's next normal dispatch boundary.
        const auto commands = standalone.take(5);
        expect(commands.size() == 1 && commands[0].key.tick == 5 && commands[0].key.sequence == 0,
            "standalone scripted input keeps its previous next-boundary command stamp");

        ui::CommandScheduler lan(local_player, 0, 0, [] { return 4U; });
        BufferedInput lan_engine{lan, {}, 0};
        epoch.emplace(lan.capture_intent_epoch());
        presentation::godot_backend::dispatch_scripted_input(lan_engine, intent(ui::TacticalVerb::move, {1}, point(50, 60)), epoch);
        expect(lan_engine.flushes == 1 && lan.pending() == 1,
            "LAN scripted input dispatches while its epoch is held");
        const auto lan_commands = lan.take(5);
        expect(lan_commands.size() == 1 && lan_commands[0].key.tick == 4,
            "LAN scripted input retains its captured producer epoch");
        epoch.reset();
        expect(!lan.pending_intent_epoch(), "scripted gesture releases the LAN epoch");
    }
    {
        // #5217: scripted viewport pixels reach Input::parse_input_event as window pixels, so a
        // click equals the real one at content scale 1.0 and 1.5 (final transform = scale).
        namespace gb = presentation::godot_backend;
        const gb::Affine2D identity{1, 0, 0, 1, 0, 0};
        const gb::Affine2D scale15{1.5F, 0, 0, 1.5F, 0, 0};
        const auto p1 = gb::viewport_to_window_point(identity, {632.944F, 350.186F});
        expect(p1[0] == 632.944F && p1[1] == 350.186F, "scale 1.0 scripted click keeps its pixel");
        const auto p15 = gb::viewport_to_window_point(scale15, {632.944F, 350.186F});
        expect(std::abs(p15[0] - 949.416F) < 0.001F && std::abs(p15[1] - 525.279F) < 0.001F,
            "scale 1.5 scripted click is sent in window pixels (the engine divides by 1.5 again)");
        const auto d15 = gb::viewport_to_window_delta({1.5F, 0, 0, 1.5F, 20, 30}, {10, -4});
        expect(d15[0] == 15.0F && d15[1] == -6.0F, "a motion delta scales without the origin offset");
    }
    {
        ui::CommandScheduler scheduler(local_player, 0, 0, {}, sim::SeatId{11});
        auto gift = intent(ui::TacticalVerb::gift, {7, 3, 7}); gift.gift_recipient = {12};
        expect(static_cast<bool>(scheduler.issue(gift)), "gift enters the ordinary command queue");
        const auto gifts = scheduler.take(0);
        expect(gifts.size() == 1 && gifts[0].units == std::vector<sim::EntityId>({3, 7})
            && gifts[0].issuing_seat == sim::SeatId{11} && gifts[0].origin == tactical::CommandOrigin::seat
            && std::get<tactical::GiftPayload>(gifts[0].payload).recipient == sim::SeatId{12},
            "gift command retains sorted units, recipient and authenticated local seat");
        gift.gift_recipient = {};
        expect(!scheduler.issue(gift), "zero recipient cannot enter the queue");
        gift.gift_recipient = {12}; gift.units.clear();
        expect(!scheduler.issue(gift), "empty gift cannot enter the queue");
        expect(static_cast<bool>(scheduler.issue(intent(ui::TacticalVerb::move, {3, 7}, point(20, 30)))), "queued mixed move accepted");
        expect(static_cast<bool>(scheduler.issue(intent(ui::TacticalVerb::stop, {3}))), "queued donor stop accepted");
        scheduler.discard_unit_orders(3);
        const auto pending = scheduler.take(1);
        expect(pending.size() == 1 && pending[0].units == std::vector<sim::EntityId>{7},
            "transfer prunes local queued gesture units and removes empty unit orders");
        ui::CommandScheduler ordinary(local_player);
        expect(static_cast<bool>(ordinary.issue(intent(ui::TacticalVerb::stop, {3}))), "legacy command accepted");
        const auto legacy = ordinary.take(0);
        expect(legacy.size() == 1 && legacy[0].issuing_seat.value == 0 && legacy[0].origin == tactical::CommandOrigin::ordinary,
            "policy OFF retains identical ordinary provenance");
    }
    {
        namespace gb = presentation::godot_backend;
        using Mode = gb::PointerWindowMode;
        expect(gb::preview_pointer_captured(true, true, false, false), "preview captures the pointer");
        expect(!gb::preview_pointer_captured(false, true, false, false), "exit or escape releases preview capture");
        expect(!gb::preview_pointer_captured(true, false, false, false), "focus loss releases preview capture");
        expect(!gb::preview_pointer_captured(true, true, true, false), "minimize releases preview capture");
        expect(!gb::preview_pointer_captured(true, true, false, true), "options or modal releases preview capture");
        expect(!gb::pointer_confined(Mode::windowed, true, false, false), "windowed pointer remains free");
        expect(gb::pointer_confined(Mode::fullscreen, true, false, false), "fullscreen pointer is confined");
        expect(gb::pointer_confined(Mode::exclusive_fullscreen, true, false, false), "exclusive fullscreen pointer is confined");
        expect(!gb::pointer_confined(Mode::fullscreen, false, false, false), "focus loss releases pointer");
        expect(!gb::pointer_confined(Mode::fullscreen, true, true, false), "minimize releases pointer");
        expect(!gb::pointer_confined(Mode::fullscreen, true, false, true), "modal releases pointer");
        {
            gb::WindowSettle settle;
            expect(!settle.settled(5000, {0, 0, 800, 600}), "a window that did not leave full screen is left alone");
            settle.start(0);
            expect(!settle.settled(10, {0, 0, 2816, 1762}) && !settle.settled(900, {0, 0, 2816, 1762}), "still before the end of the transition");
            expect(!settle.settled(1010, {256, 322, 2560, 1440}), "moved at the end of the transition: wait again");
            expect(!settle.settled(1200, {256, 322, 2560, 1440}), "at rest, but not long enough");
            expect(settle.settled(1310, {256, 322, 2560, 1440}), "at rest: fit the window now");
            expect(!settle.settled(5000, {256, 322, 2560, 1440}) && !settle.waiting(), "only once");
            settle.start(6000);
            settle.cancel();
            expect(!settle.settled(9000, {0, 0, 800, 600}), "back in full screen: nothing to fit");
        }
        expect(gb::window_above_dock(Mode::exclusive_fullscreen, true), "the full-screen game covers the Dock");
        expect(!gb::window_above_dock(Mode::exclusive_fullscreen, false), "focus loss puts the window back below the Dock");
        expect(!gb::window_above_dock(Mode::windowed, true), "a window stays below the Dock");
        {
            constexpr gb::PointerPixel window{2816, 1762};
            for (const gb::PointerPixel at : {gb::PointerPixel{0, 0}, {1200, 900}, {2815, 1761}, {2816, 1762}, {0, 1762}, {-1, -1}})
                expect(!gb::pointer_return(true, at, window), "a pointer in the window or on its edge is never placed");
            expect(gb::pointer_return(true, {3000, 900}, window) == gb::PointerPixel{2815, 900}, "a pointer on the right display comes back");
            expect(gb::pointer_return(true, {-400, -300}, window) == gb::PointerPixel{0, 0}, "a pointer past the corner comes back");
            expect(gb::pointer_return(true, {1200, 2500}, window) == gb::PointerPixel{1200, 1761}, "a pointer below comes back");
            expect(!gb::pointer_return(false, {3000, 900}, window), "a free pointer may leave the window");
            expect(!gb::pointer_return(true, {3000, 900}, {0, 0}), "no window, no place to go back to");
        }
        ui::PointerFeedState feed{};
        expect(gb::map_pointer_feed_allowed(feed, true, false, false), "focused map samples pointer");
        feed.attract = true;
        expect(!gb::map_pointer_feed_allowed(feed, true, false, false), "attract blocks pointer sample");
        feed.attract = false; feed.ready_phase = true;
        expect(!gb::map_pointer_feed_allowed(feed, true, false, false), "ready phase blocks pointer sample");
        feed.ready_phase = false; feed.camera_movie = true;
        expect(!gb::map_pointer_feed_allowed(feed, true, false, false), "movie blocks pointer sample");
        feed.camera_movie = false; feed.focus.modal_open = true;
        expect(!gb::map_pointer_feed_allowed(feed, true, false, false), "modal blocks pointer sample");
        feed.focus.modal_open = false;
        expect(!gb::map_pointer_feed_allowed(feed, false, false, false), "focus loss blocks pointer sample");
        expect(!gb::map_pointer_feed_allowed(feed, true, true, false), "menu blocks pointer sample");
        expect(!gb::map_pointer_feed_allowed(feed, true, false, true), "external blocker stops pointer sample");
        expect(!gb::galactic_pointer_feed_allowed(true, true, true, false), "minimized galaxy does not scroll");
    }
    land_garrison_click_contracts();
    paused_reservation_contracts();
    command_scheduler_cross_thread();
    input_routing_contracts();
    if (test::ui::failures() != 0) {
        std::cerr << test::ui::failures() << " UI input/command contract(s) failed\n";
        return 1;
    }
    std::cout << "UI input and command contracts passed\n";
    return 0;
}
