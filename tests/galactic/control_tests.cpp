#include "../support/result.hpp"
#include "../support/env.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/control.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/auto_resolve_outcome.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "../../src/campaign/battle_return_internal.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/script/authoritative/galactic_bridge.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "eawr/vfs/vfs.hpp"
#include "galactic/planet_hud.hpp"
#include "../../src/script/foc/galactic_ai_economic_replay.hpp"
#include "../../src/script/foc/galactic_ai_world.hpp"
#include "../../src/campaign/galactic_ai_runtime.hpp"
#include "../../src/campaign/galactic_object_perception.hpp"
#include "../../src/sim/galactic/encoding.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <iostream>
#include <limits>
#include <optional>
#include <ostream>
#include <ranges>
#include <span>
#include <stdexcept>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {
namespace gc = eawr::sim::galactic;
namespace cp = eawr::checkpoint;
using galactic_test::expect;
using eawr::sim::math::Fixed;
Fixed f(std::int64_t value) { return Fixed::from_integer(value).value(); }
gc::GalacticSetup setup() {
    gc::GalacticSetup s;
    s.players = {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}};
    s.seats = {{gc::SeatId{1}, 1, gc::SeatKind::human, 0, true, 1}, {gc::SeatId{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    s.planets = {{1, {}, 1}, {2, {f(12), {}, {}}, 3}, {3, {f(24), {}, {}}, 3}};
    s.routes = {{4, 1, 2, f(2)}}; s.rules.maximum_fleet_movement_distance = f(12); s.rules.fiscal_cycle_frames = 7;
    s.fleets = {{10, 1, 1, {{20, 1}, {21, 2}}}, {11, 2, 3, {{22, 1}}}};
    s.fleet_control.emplace(); s.fleet_control->types = {{1, false, true, false}, {2, true, true, false}, {3, false, true, false}};
    s.movement.emplace(); auto& m = *s.movement; m.mode_modifier = f(1);
    m.types = {{1, f(2), f(100), 0, true, false, false, false}, {2, f(2), f(50), 0, true, false, false, false}, {3, f(2), f(50), 0, true, false, false, true}};
    m.players = {{1, f(1), f(1), false}, {2, f(1), f(1), false}, {3, f(1), f(1), false}};
    m.planets = {{1, f(1), false}, {2, f(1), false}, {3, f(1), false}};
    for (const auto& player : s.players) for (const auto& p : s.planets) m.access.push_back({player.player_id, p.id, true, false});
    s.control.emplace(); auto& c = *s.control;
    c.change_seconds = f(7); c.max_ground_forces = 10;
    c.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
    for (const auto& a : c.players) for (const auto& b : c.players) c.relations.push_back({a.player, b.player, a.player == b.player});
    c.types = {{1, 1, false, false}, {2, 0, false, true}, {3, 1, true, false}};
    for (const auto& p : s.planets) {
        gc::ControlPlanet row; row.planet = p.id; row.type = 100 + p.id;
        row.surface_accessible = true; row.capture_reward = f(250); c.planets.push_back(row);
    }
    c.planets[0].ground_base = {1, 2}; c.routes = {{4, f(1)}};
    return s;
}
void enable_production(gc::GalacticSetup& s);
void payload_ground_capability() {
    auto s = setup();
    // Two companies share the exact same current carrier type. Their direct
    // payloads, rather than a shared type flag, supply different answers.
    s.control->ground_capability_types = {{1, f(7), false, false}, {2, {}, true, false}, {3, f(9), false, true}};
    s.movement->contents = {{21, {{30, 1}}}, {31, {{32, 3}}}};
    expect(gc::has_ground_capability(*s.control, {21, 2}, &*s.movement).value()
        && !gc::has_ground_capability(*s.control, {31, 2}, &*s.movement).value(),
        "WGM-106 shared carrier differs by direct company payload");
    s.movement->contents[0].children.push_back({35, 3});
    expect(gc::has_ground_capability(*s.control, {21, 2}, &*s.movement).value(),
        "one capable direct payload suffices alongside a stay-in-transport payload");
    s.movement->contents[0].children[0].type = 3;
    expect(!gc::has_ground_capability(*s.control, {21, 2}, &*s.movement).value(),
        "two stay-in-transport direct payloads are incapable");
    s.movement->contents[0].children = {{30, 1}};
    s.movement->contents.push_back({30, {{33, 3}}});
    expect(gc::has_ground_capability(*s.control, {21, 2}, &*s.movement).value(), "payload capability does not recursively test its own contents");
    s.control->absent_forces = {30};
    expect(gc::has_ground_capability(*s.control, {21, 2}, &*s.movement).value(), "payload query does not independently filter death state");
    s.control->ground_capability_types[1].stays_in_transport = true;
    expect(!gc::has_ground_capability(*s.control, {21, 2}, &*s.movement).value(), "transport's own stay flag defeats capability");
    s.control->ground_capability_types[1].stays_in_transport = false;
    expect(!gc::has_ground_capability(*s.control, {34, 2}, &*s.movement).value()
        && !gc::has_ground_capability(*s.control, {30, 1}, &*s.movement).value(), "empty carrier and ordinary nontransport are incapable");
    s.movement->contents[0].children[0].type = 999;
    expect(!gc::has_ground_capability(*s.control, {21, 2}, &*s.movement), "missing direct payload facts refuse");
    s.control->ground_capability_types.clear();
    expect(gc::has_ground_capability(*s.control, {21, 2}, &*s.movement).value(), "absent sourced tail preserves legacy supplied predicate");
    auto replay = gc::GalacticReplay{setup(), 1, {}};
    replay.setup.control->ground_capability_types = {{1, f(7), false, false}, {2, {}, true, false}, {3, f(9), false, true}};
    auto encoded = gc::write_replay(replay);
    expect(encoded && gc::parse_replay(encoded.value()).value() == replay, "ground capability facts replay round trip");
    eawr::units::GalacticTypeTable types;
    eawr::units::GalacticType transport; transport.name = "Carrier"; transport.behavior = {"TRANSPORT"};
    eawr::units::GalacticType troop; troop.name = "Troop"; troop.ai_combat_power = f(7); troop.stays_in_transport = true;
    types.types = {transport, troop};
    const std::vector<eawr::campaign::FleetTypeBinding> bindings{{1, "Carrier"}, {2, "Troop"}};
    auto prepared = eawr::campaign::prepare_ground_capability_types(types, bindings);
    expect(prepared && prepared.value()[0].transport && prepared.value()[0].combat_power == Fixed{}
        && !prepared.value()[0].stays_in_transport && prepared.value()[1].stays_in_transport,
        "current-type authoring precedes fresh power/stay omission defaults");
    for (const bool friendly : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto initial = setup(); const gc::PlanetId destination = friendly ? 1 : 2; initial.fleets[0].orbit = destination; initial.fleets[0].members = {{21, 2}, {31, 2}};
            initial.movement->types[1].transport = true;
            initial.control->ground_capability_types = {{1, f(7), false, false}, {2, {}, true, false}, {3, f(9), false, true}};
            initial.movement->contents = {{21, {{30, 1}}}, {31, {{32, 3}}}};
            const eawr::platform::ThreadWorkerAdapter pool(workers);
            auto created = eawr::campaign::GameSession::create(initial);
            if (!created) throw std::runtime_error(created.error().message);
            auto game = std::move(created).value();
            const auto identities = cp::game_identities(initial);
            const auto saved = cp::save_game_checkpoint(game, identities).value();
            auto loaded = cp::load_game_checkpoint(saved, identities, {}, pool).value();
            expect(cp::save_game_checkpoint(loaded.session, identities).value() == saved, "ground payload facts retain canonical tick-zero checkpoint");
            const gc::GameCommand command{{0, gc::SeatId{1}, 1}, gc::LandFleet{10, destination}};
            game.submit(command).value(); loaded.session.submit(command).value();
            std::vector<std::string> actual;
            for (int tick = 0; tick < 3; ++tick) {
                const auto stepped = game.step(pool).value(); actual.push_back(stepped.state_hash.get());
                expect(loaded.session.step(pool).value().state_hash.get() == actual.back(), "restored payload capability continuation agrees");
            }
            const auto snapshot = game.galaxy().snapshot();
            const auto& landed = snapshot->control()->planets[friendly ? 0 : 1].landed;
            expect(landed.size() == (friendly ? 2U : 1U) && landed[0].id == 21,
                "allied landing includes noncombat passengers; hostile landing requires capable cargo");
            expect(friendly ? landed.size() == 2 && landed[1].id == 31 && snapshot->fleets().size() == 1
                : !snapshot->fleets().empty() && snapshot->fleets()[0].members == std::vector<gc::FleetMember>{{31, 2}},
                "noncombat transport leaves orbit only at an allied destination");
            if (workers == 1) reference = actual; else expect(actual == reference, "direct payload landing has 1/2/4/8 canonical equality");
        }
    }
}
void selected_landing_commands() {
    const gc::CommandPayload payload = gc::LandUnits{1, {21, 23}};
    auto bytes = gc::encode_payload(payload);
    expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::land_units, bytes) == payload,
        "selected landing payload round trips");
    bytes.pop_back();
    expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::land_units, bytes), "truncated selection is rejected");
    expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::land_units,
        gc::encode_payload(gc::LandUnits{1, {21, 21}})), "duplicate selection is rejected");
    const eawr::sim::InlineExecutor executor;
    auto initial = setup();
    initial.fleets[0].members.push_back({24, 2});
    initial.fleets.push_back({12, 1, 1, {{23, 2}, {25, 2}}});
    auto world = gc::GalacticSession::create(initial).value();
    const auto send = [&](std::uint64_t seq, gc::SeatId seat, gc::LandUnits order) {
        world.submit({{world.completed_tick(), seat, seq}, std::move(order)}).value();
        return world.step(executor).value();
    };
    auto result = send(1, gc::SeatId{1}, {1, {21, 999}});
    expect(result.snapshot->control()->planets[0].landed.empty() && result.snapshot->fleets()[0].members.size() == 3,
        "invalid membership rejects every selection without mutation");
    result = send(1, gc::SeatId{2}, {1, {21, 23}});
    expect(result.snapshot->control()->planets[0].landed.empty(), "foreign seat cannot land selected members");
    result = send(2, gc::SeatId{1}, {1, {21, 23}});
    const auto& landed = result.snapshot->control()->planets[0].landed;
    expect(landed.size() == 2 && landed[0].id == 21 && landed[1].id == 23,
        "selection lands members across fleets in command order");
    const auto& fleets = result.snapshot->fleets();
    expect(fleets[0].members == std::vector<gc::FleetMember>{{20, 1}, {24, 2}}
        && fleets[2].members == std::vector<gc::FleetMember>{{25, 2}}, "partial landing keeps remaining members aloft");
    result = send(3, gc::SeatId{1}, {1, {24, 25}});
    expect(result.snapshot->control()->planets[0].landed.size() == 4 && result.snapshot->fleets().size() == 2
        && result.snapshot->fleets()[0].members == std::vector<gc::FleetMember>{{20, 1}},
        "empty source fleet is removed while another partially selected fleet remains");
    auto paused_setup = initial; paused_setup.fleet_control->pause.surface_deploy = gc::PausedAdmission::refuse;
    auto paused = gc::GalacticSession::create(paused_setup).value();
    paused.submit({{0, gc::SeatId{1}, 1}, gc::PauseGalaxy{}}).value();
    paused.submit({{0, gc::SeatId{1}, 2}, gc::LandUnits{1, {21, 23}}}).value();
    expect(paused.step(executor).value().snapshot->control()->planets[0].landed.empty(), "paused landing is refused");
    auto whole = gc::GalacticSession::create(setup()).value();
    whole.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 1}}).value();
    const auto whole_result = whole.step(executor).value();
    expect(whole_result.snapshot->control()->planets[0].landed.size() == 1
        && whole_result.snapshot->control()->planets[0].landed[0].id == 21
        && whole_result.snapshot->fleets()[0].members == std::vector<gc::FleetMember>{{20, 1}}, "whole-fleet landing remains unchanged");
}
void ground_layout_commands() {
    std::vector<std::string> hashes;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto initial = setup();
        initial.control->planets[0].landed = {{30, 2, 1}, {31, 2, 1}};
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = gc::GalacticSession::create(initial).value();
        const auto send = [&](std::uint64_t sequence, gc::SeatId seat, gc::SetGroundLayout command) {
            world.submit({{world.completed_tick(), seat, sequence}, std::move(command)}).value();
            return world.step(executor).value();
        };
        auto step = send(1, gc::SeatId{1}, {1, {{30, 7}, {31, 8}}});
        expect(step.snapshot->control()->planets[0].ground_layout == std::vector<gc::GroundLayoutEntry>{{30, 7}, {31, 8}}, "layout assigns both markers");
        step = send(2, gc::SeatId{1}, {1, {{30, 8}, {31, 7}}});
        const auto swapped = step.snapshot->control()->planets[0].ground_layout;
        expect(swapped == std::vector<gc::GroundLayoutEntry>{{30, 8}, {31, 7}}, "layout swaps atomically");
        step = send(3, gc::SeatId{1}, {1, {{30, 7}}});
        expect(step.snapshot->control()->planets[0].ground_layout == swapped, "duplicate marker refuses without mutation");
        step = send(4, gc::SeatId{1}, {1, {{30, 9}, {99, 10}}});
        expect(step.snapshot->control()->planets[0].ground_layout == swapped, "missing object refuses the whole layout");
        step = send(1, gc::SeatId{2}, {1, {{30, 9}}});
        expect(step.snapshot->control()->planets[0].ground_layout == swapped, "foreign seat cannot change layout");
        if (hashes.empty()) hashes.push_back(step.state_hash.get());
        else expect(step.state_hash.get() == hashes.front(), "layout commands agree across worker counts");
    }
    const gc::CommandPayload payload = gc::SetGroundLayout{1, {{30, 7}, {31, {}}}};
    auto bytes = gc::encode_payload(payload);
    expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::set_ground_layout, bytes) == payload, "layout payload round trips");
    bytes.pop_back();
    expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::set_ground_layout, bytes), "truncated layout payload is rejected");
    const gc::CommandPayload duplicate = gc::SetGroundLayout{1, {{30, 7}, {30, 8}}};
    expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::set_ground_layout, gc::encode_payload(duplicate)), "duplicate object payload is rejected");
    auto encoded_control = *setup().control;
    const auto decode_layout = [&](std::vector<gc::GroundLayoutEntry> rows) {
        encoded_control.planets[0].ground_layout = std::move(rows);
        std::vector<std::uint8_t> encoded;
        gc::detail::encode_control(encoded, encoded_control);
        return gc::detail::decode_control(encoded);
    };
    expect(static_cast<bool>(decode_layout({{30, 1}, {31, 2}})), "ordered layout decodes");
    expect(!decode_layout({{31, 1}, {30, 2}}), "unordered layout is rejected by decoder");
    expect(!decode_layout({{30, 1}, {30, 2}}), "duplicate layout is rejected by decoder");
    auto initial = setup(); initial.control->planets[0].landed = {{30, 2, 1}};
    const eawr::sim::InlineExecutor executor;
    auto game = eawr::campaign::GameSession::create(initial).value();
    game.submit({{0, gc::SeatId{1}, 1}, gc::SetGroundLayout{1, {{30, 42}}}}).value();
    (void)game.step(executor).value();
    const auto identities = cp::game_identities(initial);
    const auto saved = cp::save_game_checkpoint(game, identities).value();
    auto restored = cp::load_game_checkpoint(saved, identities, {}, executor).value();
    expect(restored.session.galaxy().snapshot()->control()->planets[0].ground_layout == std::vector<gc::GroundLayoutEntry>{{30, 42}}, "checkpoint restores ground layout");
    expect(restored.session.state_sha256() == game.state_sha256(), "checkpoint restores layout hash");
    auto launch_world = gc::GalacticSession::create(initial).value();
    launch_world.submit({{0, gc::SeatId{1}, 1}, gc::SetGroundLayout{1, {{30, 42}}}}).value();
    (void)launch_world.step(executor).value();
    const auto launched = launch_world.launch_native_transport(1, 30);
    expect(launched && launched.value().admitted && launch_world.snapshot()->control()->planets[0].ground_layout.empty(),
        "launch clears the departing marker");
    initial.debug_commands = true;
    auto capture = gc::GalacticSession::create(initial).value();
    capture.submit({{0, gc::SeatId{1}, 1}, gc::SetGroundLayout{1, {{30, 42}}}}).value();
    (void)capture.step(executor).value();
    capture.submit({{capture.completed_tick(), gc::SeatId{1}, 2}, gc::DebugSetPlanetOwner{1, 2}}).value();
    expect(capture.step(executor).value().snapshot->control()->planets[0].ground_layout.empty(), "owner change clears layout");
    auto visible = gc::ObservedPlanet{}; visible.planet = 1; visible.knowledge.ground_contents = true;
    auto hidden = visible; hidden.knowledge.ground_contents = false;
    auto source = *initial.control; source.planets[0].ground_layout = {{30, 42}};
    std::vector<gc::ObservedPlanet> views{visible, hidden};
    gc::project_ground_layout(views, &source);
    expect(views[0].ground_layout == source.planets[0].ground_layout && views[1].ground_layout.empty(), "layout publication follows ground intelligence");
    auto paused_setup = initial;
    paused_setup.fleet_control->pause.fleet_management = gc::PausedAdmission::refuse;
    auto paused = gc::GalacticSession::create(paused_setup).value();
    paused.submit({{0, gc::SeatId{1}, 1}, gc::PauseGalaxy{}}).value();
    paused.submit({{0, gc::SeatId{1}, 2}, gc::SetGroundLayout{1, {{30, 9}}}}).value();
    const auto result = paused.step(executor).value();
    expect(result.snapshot->control()->planets[0].ground_layout.empty(), "paused management refusal leaves layout unchanged");
}
void authored_mixed_surface_owners() {
    auto initial = setup();
    initial.control->planets[0].ground_base = {};
    const std::vector<gc::SurfaceForce> expected{{30, 3, 1}, {31, 3, 2}, {32, 3, 3}};
    initial.control->planets[0].landed = expected;
    initial.player_economy.emplace(); initial.fiscal.emplace(); initial.fiscal->credit_cap_per_planet = f(1000);
    for (const auto& player : initial.players) {
        initial.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
        initial.fiscal->players.push_back({player.player_id, true, f(1)});
    }
    for (const auto& planet : initial.planets) initial.fiscal->planets.push_back({planet.id, f(1)});
    enable_production(initial);
    expect(bool(gc::validate_setup(initial)), "WGS-181 admits authored mixed surface owners");
    auto bad = initial; bad.control->planets[0].landed.back().owner = 99;
    expect(!gc::validate_setup(bad), "mixed-owner admission still rejects an unknown owner");
    bad = initial; bad.control->planets[0].landed.back().id = 30;
    expect(!gc::validate_setup(bad), "mixed-owner admission still rejects duplicate identities");
    bad = initial; bad.control->max_ground_forces = 1;
    expect(!gc::validate_setup(bad), "mixed-owner admission still enforces shared surface capacity");
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto created = eawr::campaign::GameSession::create(initial);
        if (!created) throw std::runtime_error(created.error().message);
        auto game = std::move(created).value();
        const auto identities = cp::game_identities(initial);
        const auto saved = cp::save_game_checkpoint(game, identities).value();
        auto restored = cp::load_game_checkpoint(saved, identities, {}, executor).value();
        expect(restored.session.galaxy().snapshot()->control()->planets[0].landed == expected,
            "mixed surface owners and authored order survive checkpoint restore");
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 3; ++tick) {
            const auto step = game.step(executor).value();
            hashes.push_back(step.state_sha256);
            expect(restored.session.step(executor).value().state_sha256 == step.state_sha256,
                "mixed-owner restored continuation matches live control");
        }
        expect(game.galaxy().snapshot()->control()->planets[0].landed == expected,
            "ordinary control preserves each authored surface owner");
        expect(game.galaxy().snapshot()->control()->state[0].controller == 1
            && game.galaxy().snapshot()->production()->planets[0].ground_occupier == 1,
            "WGS-186 mixed list controller and ground occupation select the first owner");
        if (baseline.empty()) baseline = hashes;
        else expect(hashes == baseline, "mixed-owner surface continuation equals on 1/2/4/8 workers");
    }
    auto control = *initial.control;
    std::vector<gc::CensusObject> actors(3);
    actors[0].id = 30; actors[0].delete_pending = true; actors[1].id = 31; actors[2].id = 32;
    const auto calculate = [&] {
        return gc::calculate_planet_control(control, control.planets[0], {}, {},
            &*initial.movement, {}, 0, actors).value().state;
    };
    expect(calculate().controller == 2, "WGS-186 political controller skips the deleting first owner in a mixed list");
    actors[0].delete_pending = false;
    expect(calculate().controller == 1, "WGS-186 first live entry wins rather than the last or political owner");
    for (auto& actor : actors) actor.delete_pending = true;
    expect(calculate().controller == 0 && calculate().target == Fixed{},
        "WGS-186 all-deleting mixed transports contribute neither controller nor military presence");
    for (auto& force : control.planets[0].landed) force.owner = 1;
    expect(calculate().controller == 0 && calculate().target == Fixed{},
        "WGS-186 all-deleting single-owner transports also contribute no military presence");
    control.planets[0].landed = expected;
    for (auto& actor : actors) actor.delete_pending = false;
    std::swap(control.planets[0].landed[0], control.planets[0].landed[1]);
    expect(calculate().controller == 2, "WGS-186 mixed political controller follows authored list order");
    control.planets[0].ground_base = {1, 2};
    expect(calculate().controller == 1, "WGS-186 nonzero ground base precedes the mixed surface list");
    auto admission = initial;
    admission.control = eawr::campaign::prepare_initial_control(admission, *admission.control).value();
    for (const auto target : {0U, 1U, 2U, 3U}) {
        admission.control->state[0].target_player = target;
        auto world = gc::GalacticSession::create(admission).value();
        world.enable_native_invasions(true);
        const auto receipt = world.admit_native_invasion(1, 10).value();
        expect(receipt.admitted && world.native_invasion(receipt.request)->defender == (target == 0 || target == 3 ? 1U : target),
            "WGS-186 native defender uses target over current owner, with first-owner fallback for a neutral target");
    }
    admission.control->state[0].target_player = 99;
    expect(!gc::GalacticSession::create(admission), "unknown target identities refuse before native defender selection");
    for (const auto target : {0U, 1U, 2U, 3U}) for (const bool base : {false, true}) {
        auto input = admission; input.control->state[0].target_player = target;
        input.control->planets[0].ground_base = base ? gc::ControlBase{3, 1} : gc::ControlBase{};
        input.production->planets[0].ground_occupier = base ? 3U : 0U;
        input.production->planets[0].ground_level = base ? 1U : 0U;
        auto staged = gc::GalacticSession::create(input).value(); auto direct = gc::GalacticSession::create(input).value();
        staged.enable_native_invasions(true); direct.enable_native_invasions(true);
        const auto initial_bytes = staged.canonical_state_bytes();
        const std::array<gc::PlayerId, 1> players{1};
        auto barrier = std::move(staged.begin_native_barrier(players, 16)).value(); barrier->select_player(1).value();
        const auto actual = staged.admit_native_invasion(1, 10).value(); const auto oracle = direct.admit_native_invasion(1, 10).value();
        const auto expected_defender = base ? 3U : (target == 0 || target == 3 ? 1U : target);
        expect(actual == oracle && actual.admitted && staged.native_invasion(actual.request)->defender == expected_defender,
            "WGS-186 staged defender follows target allegiance, with mixed-prefix fallback only without a base");
        expect(staged.canonical_state_bytes() == initial_bytes, "mixed-owner invasion reader leaves the live owner unchanged before commit");
        barrier->commit().value(); barrier.reset();
        expect(staged.canonical_state_bytes() == direct.canonical_state_bytes() && staged.record() == direct.record(),
            "mixed-owner invasion shadow commits the live owner's exact state and journal");
    }
}
void initial_control_provider() {
    auto s = setup();
    auto& inputs = *s.control;
    inputs.planets[1].ground_base = {1, 1};
    // Already-controlled neighbours make trade eligible even at startup if
    // accidentally passed to the ordinary calculator.
    auto prepared = eawr::campaign::prepare_initial_control(s, inputs);
    expect(prepared && prepared.value().state[0].current == f(2)
        && prepared.value().state[1].current == f(1), "CGS-02 excludes trade at root start");
    if (!prepared) return;
    for (const auto& state : prepared.value().state)
        expect(state.initialized && state.current == state.target && state.current_player == state.target_player,
            "CGS-02 sets current and target together");
    expect(prepared.value().captured_types.empty(), "startup does not award conquest rewards");
    expect(!eawr::campaign::prepare_initial_control(s, prepared.value()), "root provider refuses prior initialized control");
    auto malformed = inputs; malformed.types.clear();
    expect(!eawr::campaign::prepare_initial_control(s, malformed), "missing live political quantities refuse");
    s.control = prepared.value();
    for (std::size_t i = 0; i < s.planets.size(); ++i) s.planets[i].owner = s.control->state[i].current_player;
    std::string first_hash;
    for (const auto count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter workers(count);
        auto game = eawr::campaign::GameSession::create(s).value();
        const auto identities = cp::game_identities(s);
        const auto saved = cp::save_game_checkpoint(game, identities).value();
        auto restored = cp::load_game_checkpoint(saved, identities, {}, workers).value();
        expect(restored.session.state_sha256() == game.state_sha256(), "initial control round trips at tick zero");
        const auto step = game.step(workers).value();
        expect(restored.session.step(workers).value().state_sha256 == step.state_sha256, "initial checkpoint continues identically");
        expect(step.galaxy->control()->state[0].target == f(3), "ordinary service subsequently applies eligible trade influence");
        if (count == 1) first_hash = step.state_sha256;
        else expect(first_hash == step.state_sha256, "initial control continues equally on 1/2/4/8 workers");
    }
}
void control_and_outcome_extensions() {
    auto s = setup();
    s.player_economy.emplace(); s.fiscal.emplace();
    s.fiscal->credit_cap_per_planet = f(1000);
    for (const auto& player : s.players) {
        s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
        s.fiscal->players.push_back({player.player_id, true, f(1)});
    }
    for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
    enable_production(s);
    s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, f(0), 0}, {3, f(1), 0}},
        {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}}, {}};
    eawr::campaign::AutoResolveOutcomeApplication application;
    application.planet = s.planets.front().id; application.planet_type = "SyntheticPlanet";
    application.invader = 2; application.defender = 1;
    application.result.conflict = 900; application.result.winner = 1;
    application.destroyed = {20};
    std::vector<std::string> hashes;
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter workers(count);
        auto game = eawr::campaign::GameSession::create(s).value();
        expect(game.galaxy().snapshot()->population()[0].used == f(1), "census initially counts the original member");
        expect(bool(game.stage_auto_resolve_outcome(application)), "control setup stages trusted outcome");
        const auto recording = game.record();
        const auto bytes = gc::write_replay(recording).value();
        const auto parsed = gc::parse_replay(bytes);
        expect(parsed && parsed.value().setup == recording.setup,
            "control tag 8, census tag 10 and outcome tag 11 coexist in ascending replay order");
        const auto tick = game.step(workers).value();
        expect(tick.state_hash.get() == game.state_sha256(), "combined return publishes committed hash");
        expect(tick.galaxy->population()[0].used == f(0), "outcome return publishes post-casualty census");
        const auto identities = cp::game_identities(s);
        const auto saved = cp::save_game_checkpoint(game, identities).value();
        auto restored = cp::load_game_checkpoint(saved, identities, {}, workers).value();
        expect(restored.session.state_sha256() == game.state_sha256(),
            "checkpoint retains control section 9, census section 11 and applied outcome section 12");
        const auto continued = game.step(workers).value();
        expect(restored.session.step(workers).value().state_sha256 == continued.state_sha256,
            "combined control/outcome checkpoint continues identically");
        if (count == 1) hashes = {tick.state_sha256, continued.state_sha256};
        else expect(hashes == std::vector<std::string>{tick.state_sha256, continued.state_sha256},
            "combined control/outcome state equals on 1/2/4/8 workers");
    }
}
void enable_production(gc::GalacticSetup& s) {
    s.production.emplace(); s.production->maximum_human_queue = 5;
    for (const auto& player : s.players) {
        gc::ProductionPlayer row; row.player = player.player_id;
        row.human = player.player_id == 1; row.pay_as_you_go = !row.human;
        row.uses_population_cap = row.human; row.population_capacity = f(100);
        s.production->players.push_back(row);
    }
    for (std::size_t i = 0; i < s.planets.size(); ++i) {
        gc::PlanetProduction row; row.planet = s.planets[i].id;
        row.target_owner = s.planets[i].owner; row.enabled = true; row.surface_accessible = true;
        row.maximum_space_level = 5; row.ground_slots = 3; row.space_slots = 3;
        row.maximum_ground_forces = s.control->max_ground_forces;
        row.ground_occupier = s.control->planets[i].ground_base.owner;
        row.ground_level = s.control->planets[i].ground_base.level;
        row.starbase_owner = s.control->planets[i].starbase.owner;
        row.space_level = s.control->planets[i].starbase.level;
        s.production->planets.push_back(row);
    }
}
// WGM-163: combat-skip evaluation refuses actors without a qualified combat role.
void qualify_census_roles(gc::PopulationCensus& census, const std::vector<eawr::sim::EntityId>& transports = {}) {
    for (auto& object : census.objects)
        object.combat_role = std::find(transports.begin(), transports.end(), object.id) != transports.end()
            ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
}
void landed_census_checkpoint() {
    auto s = setup();
    s.fleets[0].members = {{21, 2}}; // transport containing two live original children
    s.movement->types[1].fleet_container = true;
    s.movement->contents = {{21, {{30, 1}, {31, 1}}}};
    s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
    for (const auto& player : s.players) {
        s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
        s.fiscal->players.push_back({player.player_id, true, f(1)});
    }
    for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
    enable_production(s);
    s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, f(0), 0}, {3, f(1), 0}},
        {{1, 2, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
        // Ascending identities; every fleet member needs a census row for combat-skip evaluation.
        {{21, 2, 1, 1, 10, false, false}, {22, 1, 2, 3, 11, false, false}, {30, 1, 1, 1, 21, false, false},
         {31, 1, 1, 1, 21, false, false}}};
    qualify_census_roles(*s.census, {21});
    gc::ProductionOffer offer; offer.type = 1; offer.price = f(1); offer.seconds = f(1); offer.population = f(1);
    offer.affiliated = true; offer.direct_build_allowed = true;
    s.production->planets[0].offers = {offer};
    gc::GalacticReplay replay{s, 3, {{{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 1}},
        {{0, gc::SeatId{1}, 2}, gc::ProductionCommand{1, 1, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0}}}};
    expect(gc::parse_replay(gc::write_replay(replay).value()).value() == replay, "landing census replay round trip");
    std::vector<std::string> hashes;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = eawr::campaign::GameSession::from_replay(replay).value();
        expect(game.galaxy().snapshot()->population()[0].used == f(2), "orbit children contribute before landing");
        const auto tick = game.step(pool).value();
        expect(tick.galaxy->control()->planets[0].landed.size() == 1 && tick.galaxy->fleets().size() == 1, "landing transfers transport and destroys its empty fleet");
        expect(tick.galaxy->population()[0].used == f(2), "landed transport children preserve usage");
        expect(tick.galaxy->production()->players[0].counts == std::vector<gc::ProductionCount>{{1, 2, 0}, {2, 1, 0}}, "landed original and child owned counts preserved");
        expect(std::any_of(tick.galaxy->events().begin(), tick.galaxy->events().end(), [](const auto& event) {
            return event.kind == gc::GalacticEventKind::command_rejected && event.value == static_cast<std::uint64_t>(gc::ProductionAdmission::population);
        }), "same-tick buy after landing still respects cap");
        const auto identities = cp::game_identities(s);
        const auto saved = cp::save_game_checkpoint(game, identities).value();
        auto restored = cp::load_game_checkpoint(saved, identities, {}, pool).value();
        expect(cp::save_game_checkpoint(restored.session, identities).value() == saved, "landed children checkpoint canonical round trip");
        std::vector<std::string> actual{tick.state_hash.get()};
        for (int i = 1; i < 3; ++i) {
            actual.push_back(game.step(pool).value().state_hash.get());
            expect(restored.session.step(pool).value().state_hash.get() == actual.back(), "landed checkpoint continuation equality");
        }
        if (workers == 1) hashes = actual; else expect(hashes == actual, "landed census 1/2/4/8 equality");
    }
    auto initial = s; initial.fleets.erase(initial.fleets.begin()); initial.census->objects.clear();
    initial.control->planets[0].landed = {{21, 2, 1}};
    auto world = gc::GalacticSession::create(initial).value();
    expect(world.snapshot()->population()[0].used == f(2), "tick-zero landed provider includes its original children");
    initial.census->types.erase(initial.census->types.begin() + 1);
    expect(!gc::validate_setup(initial), "landed forces require original census traits");
}
gc::PlanetControl state(gc::PlanetId id, gc::PlayerId player, std::int64_t amount) {
    gc::PlanetControl s; s.planet = id; s.initialized = true; s.current_player = player; s.target_player = player; s.current = f(amount); s.target = f(amount); return s;
}
gc::ControlStep calculate(const gc::PoliticalControlSetup& s, const gc::ControlPlanet& p, const gc::PlanetControl& prior,
    const std::vector<gc::Fleet>& orbit = {}, const std::vector<gc::Route>& routes = {}, std::uint64_t frame = 0) {
    return gc::calculate_planet_control(s, p, prior, orbit, nullptr, routes, frame).value();
}
void categories() {
    auto s = setup(); auto c = *s.control; auto p = c.planets[0]; const auto prior = state(1, 1, 2);
    expect(calculate(c, p, prior, {s.fleets[0]}).state.target == f(2), "WGM-68 military sources take category maximum, not their sum");
    auto enemy = s.fleets[1]; enemy.orbit = 1; enemy.members.push_back({30, 1});
    auto result = calculate(c, p, prior, {enemy});
    expect(result.state.target == f(1) && result.state.controller == 1 && result.state.blockaded && result.state.contested,
        "enemy fleet subtotal clamps to minus one; a defended surface retains its controller");
    result = calculate(c, p, prior, {s.fleets[0], enemy});
    expect(!result.state.blockaded && result.state.contested, "WGM-C02 first ordinary orbit fleet decides blockade even with a later hostile fleet");
    auto stealth = enemy; stealth.members = {{30, 3}};
    result = calculate(c, p, prior, {stealth, s.fleets[0]});
    expect(!result.state.blockaded && result.state.orbital_player == 1, "WGM-C01 stealth fallback yields to first ordinary occupant");
    result = calculate(c, p, prior, {stealth});
    expect(result.state.orbital_player == 2 && !result.state.blockaded, "only-stealth orbit has an occupant but no blockade");
    p.ground_base = {}; p.landed = {{50, 2, 2}}; p.starbase = {1, 5};
    expect(calculate(c, p, prior).state.controller == 2, "landed troop precedes starbase in controller selection");
    p.landed.clear(); expect(calculate(c, p, prior).state.controller == 1, "starbase controls without surface forces");
    p.starbase = {}; p.production_owner = {{2, 1}};
    expect(calculate(c, p, prior).state.controller == 2, "ground production is examined before space production");
    p.production_owner = {}; p.surface_accessible = false;
    expect(calculate(c, p, prior, {stealth, enemy}).state.controller == 2, "inaccessible surface admits ordinary orbital control");
    p.surface_accessible = true;
    result = calculate(c, p, prior, {enemy});
    expect(result.state.current_player == 3 && result.state.target == Fixed{}, "accessible neutral surface is not conquered by orbital arrival alone");
    p.retains_residual = true;
    expect(calculate(c, p, prior).state.target == f(1), "live residual influence retains prior player");
    p.destroyed = true;
    expect(calculate(c, p, prior).state.target == Fixed{}, "destroyed planet cannot retain residual influence");
    p = c.planets[0]; p.leaning_player = 2; p.leaning = f(9);
    expect(calculate(c, p, prior).state.target == f(1), "opposing leaning clamps to five and military minimum remains one");
    c.players[1].faction = 1;
    expect(calculate(c, p, prior).state.target == f(5), "another player in the controlling faction has positive leaning");
    c.players[1].faction = 2;
    p.leaning_player = 1; p.special_control = {f(1), f(2)}; p.caps = {{1, 3}};
    expect(calculate(c, p, prior).state.target == f(3), "special categories add while faction cap applies");
    p.caps[0].maximum = 0;
    expect(calculate(c, p, prior).state.target == f(5), "invalid faction cap below minimum falls back to five");
    p = c.planets[0]; c.state = {prior, state(2, 1, 1), state(3, 3, 0)};
    expect(calculate(c, p, prior, {}, s.routes).state.target == f(3), "allied trade endpoint at allegiance one contributes gain");
    c.state[1].current = Fixed::from_ratio(1, 2).value();
    expect(calculate(c, p, prior, {}, s.routes).state.target == f(2), "trade needs BOTH endpoints at allegiance at least one");
}
void live_special_categories() {
    auto s = setup(); auto inputs = *s.control; auto planet = inputs.planets[0];
    planet.ground_base = {1, 1}; planet.special_control = {f(4)};
    inputs.types = {{1, 1, false, false}, {2, 0, false, false},
        {3, 0, false, false, 3}, {4, 0, false, false, -2}};
    gc::PlanetProduction production; production.planet = planet.planet;
    production.objects = {
        {30, 3, 1, {}, gc::ProductionDomain::space, gc::ProductionKind::structure},
        {31, 4, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure},
        {32, 1, 2, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure},
        {33, 2, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure},
        {34, 3, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::unit}};
    const auto prior = state(1, 1, 1);
    const auto current = [&] {
        return gc::calculate_planet_control(inputs, planet, prior, {}, nullptr, {}, 0, {}, nullptr, &production).value();
    };
    expect(current().state.target == f(3) && !current().degraded,
        "live ground and orbital specials add signed integers, regardless of owner; zero and ordinary units add nothing");
    expect(calculate(inputs, planet, prior).state.target == f(5),
        "explicit control-only inputs retain their supplied special categories");
    auto explicit_planet = planet; explicit_planet.special_control = {f(-2), f(1), f(3)};
    expect(current().state.target == calculate(inputs, explicit_planet, prior).state.target,
        "live special projection agrees with equivalent direct-placement categories");
    const std::array<gc::CensusObject, 1> changed{{{30, 3, 1, planet.planet, planet.planet, false, true, 4}}};
    const auto represented = gc::calculate_planet_control(inputs, planet, prior, {}, nullptr, {}, 0,
        changed, nullptr, &production).value();
    expect(represented.state.target == f(1),
        "special contribution reads the current representation type without an independent deleting-source filter");
    production.objects.push_back({35, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
    expect(current().state.target == f(1) && current().degraded,
        "the first three nonzero ground categories exhaust the range before the earlier-ID orbital special");
    production.objects.clear();
    expect(current().state.target == f(1), "an empty live roster replaces stale retained special values");
    production.objects.push_back({36, 99, 1, {}, gc::ProductionDomain::space, gc::ProductionKind::structure});
    expect(current().state.target == f(1) && current().degraded,
        "missing live special type facts are diagnosed without inventing a contribution");
}
// #6798 / WGM-66, WGM-67: a system with no ground surface changes hands by orbital presence alone, through the live session and its
// events. The production controller is the owner of the item currently under production, derived every tick, never the planet's owner.
void with_production(gc::GalacticSetup& s) {
    s.fleets[0].members = {{21, 2}};
    s.movement->types[1].fleet_container = true;
    s.movement->contents = {{21, {{30, 1}, {31, 1}}}};
    s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
    for (const auto& player : s.players) {
        s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
        s.fiscal->players.push_back({player.player_id, true, f(1)});
    }
    for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
    enable_production(s);
    s.census = gc::PopulationCensus{{{1, f(100), 0}, {2, f(0), 0}, {3, f(1), 0}}, // player 1's capacity leaves room for a purchase
        {{1, 2, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
        {{21, 2, 1, 1, 10, false, false}, {22, 1, 2, 3, 11, false, false}, {30, 1, 1, 1, 21, false, false},
         {31, 1, 1, 1, 21, false, false}}};
    qualify_census_roles(*s.census, {21});
}
void space_only_conquest_for(const std::string& shape, const bool retains_residual) {
    const eawr::sim::InlineExecutor executor;
    const auto owner_after = [&](gc::GalacticSetup initial, gc::PlanetId planet, std::uint64_t ticks, bool& event_seen) {
        auto world = gc::GalacticSession::create(initial).value();
        // WGA-513: the AI's listener hears each change at its own tick, the same one the published event names.
        std::vector<std::uint64_t> heard, published;
        world.set_native_owner_listener([&](const gc::GalacticEvent& event) { if (event.subject == planet) heard.push_back(event.tick); });
        gc::PlayerId owner{};
        for (std::uint64_t i = 0; i < ticks; ++i) {
            const auto tick = world.step(executor).value();
            owner = tick.snapshot->planets()[planet - 1].owner;
            for (const auto& event : tick.snapshot->events())
                if (event.kind == gc::GalacticEventKind::planet_owner_changed && event.subject == planet) { event_seen = true; published.push_back(event.tick); }
        }
        expect(heard == published, shape + ": the owner listener and the published events agree");
        // GOL-17: the galaxy keeps the last change itself, with or without a listener, and publishes it for the scripts.
        const auto* frames = world.snapshot()->event_frames();
        expect(frames != nullptr, shape + ": a session's publication always names its event frames");
        if (frames) {
            const auto row = std::find_if(frames->planets.begin(), frames->planets.end(), [&](const auto& at) { return at.planet == planet; });
            expect(row == frames->planets.end() ? heard.empty() : !heard.empty() && row->owner_change == heard.back()
                && !row->space_conflict_end && !row->ground_conflict_end, shape + ": the kept frame is the last change of owner");
        }
        return owner;
    };
    const auto retained = [](gc::GalacticSetup& initial, std::vector<gc::PlanetControl> rows) { initial.control->state = std::move(rows); };
    // Planet 3 is neutral (owner 3) and unoccupied; player 2's fleet 11 sits in its orbit. The planet row carries the stale shape the
    // campaign loader used to seed (the planet's own owner as production controller): the service must not honour it.
    bool seen = false;
    auto unoccupied = setup(); with_production(unoccupied);
    unoccupied.control->planets[2].surface_accessible = false; unoccupied.control->planets[2].retains_residual = retains_residual; unoccupied.control->planets[2].production_owner = {3, 3};
    retained(unoccupied, {state(1, 1, 2), state(2, 3, 0), state(3, 3, 0)});
    expect(owner_after(unoccupied, 3, 5, seen) == 2 && seen, shape + ": an unoccupied space-only system is conquered by a fleet's presence, with its ownership event");
    // The same with a fleet already in orbit at the start: the initial control (CGS-02) names the fleet's owner as the controller.
    seen = false;
    auto at_start = setup(); with_production(at_start);
    at_start.control->planets[2].surface_accessible = false; at_start.control->planets[2].retains_residual = retains_residual; at_start.control->planets[2].production_owner = {3, 3};
    expect(owner_after(at_start, 3, 5, seen) == 2, shape + ": a fleet present from the start controls a space-only system from the initial control");
    seen = false;
    auto accessible = setup(); with_production(accessible);
    retained(accessible, {state(1, 1, 2), state(2, 3, 0), state(3, 3, 0)});
    expect(owner_after(accessible, 3, 5, seen) == 3 && !seen, shape + ": an accessible neutral surface is not conquered by orbit alone");
    // Takeover: planet 2 belongs to player 1 with no surface force, base, structure or production; player 2's fleet moves into its orbit.
    seen = false;
    auto owned = setup(); owned.planets[1].owner = 1; with_production(owned);
    owned.control->planets[1].surface_accessible = false; owned.control->planets[1].retains_residual = retains_residual; owned.fleets[1].orbit = 2;
    owned.control->planets[1].production_owner = {1, 1};
    retained(owned, {state(1, 1, 2), state(2, 1, 1), state(3, 3, 0)});
    expect(owner_after(owned, 2, 600, seen) == 2 && seen, shape + ": a hostile fleet takes over an owned space-only system, with its ownership event");
    // An idle planet keeps no stale seed once the service has run.
    auto idle = setup(); with_production(idle);
    idle.control->planets[2].production_owner = {3, 3};
    auto world = gc::GalacticSession::create(idle).value();
    const auto settled = world.step(executor).value();
    expect(settled.snapshot->control()->planets[2].production_owner == std::array<gc::PlayerId, 2>{},
        shape + ": a planet with nothing in production has no production controller after the service");
}
// WGM-66/67: the production controller is the owner of the front queue entry; it outranks an orbiting fleet's orbital control.
void production_controller_from_queues() {
    auto s = setup(); with_production(s);
    auto control = *s.control; auto production = *s.production;
    control.planets[1].production_owner = {2, 2}; // a stale seed
    gc::ProductionEntry mine; mine.type = 1; mine.builder = 1; mine.build_id = 900;
    gc::ProductionEntry later = mine; later.builder = 2; later.build_id = 901;
    production.planets[1].queues[1] = {mine, later}; // space queue: the front entry is the one in progress
    production.planets[2].queues[0] = {later};
    expect(gc::derive_production_controllers(control, production), "a queue change updates the production controllers");
    expect(control.planets[0].production_owner == std::array<gc::PlayerId, 2>{}, "an idle planet has no production controller");
    expect(control.planets[1].production_owner == std::array<gc::PlayerId, 2>{0, 1}, "the front entry of the space queue names its owner");
    expect(control.planets[2].production_owner == std::array<gc::PlayerId, 2>{2, 0}, "the ground queue is read separately from the space queue");
    expect(!gc::derive_production_controllers(control, production), "deriving again changes nothing");
    // An inaccessible surface with an item under production keeps its controller against an orbiting enemy fleet.
    auto planet = control.planets[1]; planet.surface_accessible = false; planet.production_owner = {0, 1};
    auto enemy = s.fleets[1]; enemy.orbit = 2;
    expect(calculate(control, planet, state(2, 1, 1), {enemy}).state.controller == 1,
        "an item under production keeps the controller of a no-surface planet");
    planet.production_owner = {};
    expect(calculate(control, planet, state(2, 1, 1), {enemy}).state.controller == 2,
        "with nothing under production the orbiting fleet controls it");
}
// WGM-67: an owned planet that authors no residual influence and has no presence or production falls to the neutral player: placed that
// way it is neutral at placement without an ownership event, emptied later it changes hands once, and one that retains residual
// influence keeps its owner. The surface is accessible here (the rule is not specific to no-surface systems).
void residual_influence_none() {
    const eawr::sim::InlineExecutor executor;
    const auto events_for = [&](gc::GalacticSession& world, const gc::PlanetId planet) {
        std::size_t count = 0;
        for (const auto& event : world.snapshot()->events())
            if (event.kind == gc::GalacticEventKind::planet_owner_changed && event.subject == planet) ++count;
        return count;
    };
    // Starts owned by player 1 (planet 2), nothing present: the initial control (CGS-02) places it with the neutral player.
    auto placed = setup(); placed.planets[1].owner = 1; placed.control->planets[1].retains_residual = false;
    auto world = gc::GalacticSession::create(placed).value();
    expect(world.snapshot()->planets()[1].owner == 3 && events_for(world, 2) == 0,
        "a start-owned planet without residual influence is neutral at placement, with no ownership event");
    std::size_t later = 0;
    for (int i = 0; i < 5; ++i) { (void)world.step(executor).value(); later += events_for(world, 2); }
    expect(world.snapshot()->planets()[1].owner == 3 && later == 0, "it stays neutral afterwards");
    // Owned by player 1 under retained control, then found empty: one change of hands, one event.
    auto emptied = setup(); emptied.planets[1].owner = 1; emptied.control->planets[1].retains_residual = false;
    emptied.control->state = {state(1, 1, 2), state(2, 1, 1), state(3, 3, 0)};
    auto emptied_world = gc::GalacticSession::create(emptied).value();
    std::size_t events = 0;
    for (int i = 0; i < 8; ++i) { (void)emptied_world.step(executor).value(); events += events_for(emptied_world, 2); }
    expect(emptied_world.snapshot()->planets()[1].owner == 3 && events == 1, "an emptied planet without residual influence goes neutral with exactly one event");
    // The same planet that retains residual influence keeps its owner.
    auto retained = setup(); retained.planets[1].owner = 1; retained.control->planets[1].retains_residual = true;
    retained.control->state = {state(1, 1, 2), state(2, 1, 1), state(3, 3, 0)};
    auto retained_world = gc::GalacticSession::create(retained).value();
    std::size_t kept_events = 0;
    for (int i = 0; i < 8; ++i) { (void)retained_world.step(executor).value(); kept_events += events_for(retained_world, 2); }
    expect(retained_world.snapshot()->planets()[1].owner == 1 && kept_events == 0, "a planet that retains residual influence keeps its owner");
}
// WST-42 PLANET_FACTION: the planet goes to the named player at full control and stays there; unknown planets and players change
// nothing; an open native barrier has no staged owner change, so the call is refused there without failing the session.
void planet_faction_gift() {
    const eawr::sim::InlineExecutor executor;
    const auto owner_of = [](gc::GalacticSession& world, const gc::PlanetId planet) {
        for (const auto& row : world.snapshot()->planets()) if (row.id == planet) return row.owner;
        return gc::PlayerId{};
    };
    // The stock planets retain residual influence (the sourced default); the fixture's planets do not unless asked, and a planet
    // that retains none falls back to the neutral player on the next control tick (WGM-67), which is not what a gift is.
    auto given_setup = setup(); given_setup.control->planets[1].retains_residual = true;
    auto world = gc::GalacticSession::create(given_setup).value();
    expect(owner_of(world, 2) == 3, "planet 2 starts with the neutral player");
    const auto unknown_planet = world.set_planet_faction(99, 2), unknown_player = world.set_planet_faction(2, 9);
    expect(unknown_planet && !unknown_planet.value() && unknown_player && !unknown_player.value() && owner_of(world, 2) == 3,
        "an unknown planet or player changes nothing and is not an error");
    const auto given = world.set_planet_faction(2, 2);
    expect(given && given.value() && owner_of(world, 2) == 2, "the planet goes to the named player");
    std::size_t events = 0;
    for (const auto& event : world.snapshot()->events())
        if (event.kind == gc::GalacticEventKind::planet_owner_changed && event.subject == 2) ++events;
    expect(events == 1, "one ownership event is published");
    for (int i = 0; i < 6; ++i) (void)world.step(executor).value();
    expect(owner_of(world, 2) == 2, "full control keeps the gift in place through the following ticks");
    auto staged = gc::GalacticSession::create(setup()).value();
    const std::array<gc::PlayerId, 1> players{2};
    auto barrier = staged.begin_native_barrier(players, 8).value();
    expect(bool(barrier->select_player(2)), "the AI player's barrier opens");
    const auto refused = staged.set_planet_faction(2, 2);
    expect(refused && !refused.value(), "inside a native barrier the change is refused, not failed");
    expect(bool(barrier->begin_tail()) && bool(barrier->commit()), "the barrier commits");
    expect(owner_of(staged, 2) == 3, "the refused change leaves the planet with its owner");
    (void)staged.step(executor).value();
}
// #8378: the console's `owner` (DebugSetPlanetOwner) is a real change of control, the routine the story's PLANET_FACTION uses:
// the political-control row moves to the new owner (so no later control tick hands the planet back), one ownership event is
// published, a checkpoint of the result restores equal. Like the story gift it holds on a planet that retains residual
// influence (the stock planets do; a planet that retains none falls back to the neutral player on the next tick, WGM-67).
void debug_owner_is_a_change_of_control() {
    const eawr::sim::InlineExecutor executor;
    auto config = setup(); config.debug_commands = true;
    config.control->planets[1].retains_residual = true;
    auto game = eawr::campaign::GameSession::create(config).value();
    const auto owner_of = [](auto& session, const gc::PlanetId planet) {
        for (const auto& row : session.galaxy().snapshot()->planets()) if (row.id == planet) return row.owner;
        return gc::PlayerId{};
    };
    expect(owner_of(game, 2) == 3 && game.galaxy().snapshot()->control()->state[1].current_player == 3, "planet 2 starts with the neutral player");
    game.submit({{0, gc::SeatId{1}, 1}, gc::DebugSetPlanetOwner{2, 2}}).value();
    std::size_t events = 0;
    for (int i = 0; i < 12; ++i) {
        const auto tick = game.step(executor).value();
        for (const auto& event : tick.galaxy->events())
            if (event.kind == gc::GalacticEventKind::planet_owner_changed && event.subject == 2) ++events;
    }
    const auto snapshot = game.galaxy().snapshot();
    expect(owner_of(game, 2) == 2, "the planet is player 2's, and still is after the following control ticks");
    expect(snapshot->control()->state[1].current_player == 2 && snapshot->control()->state[1].target_player == 2,
        "the political-control row moved with it");
    expect(events == 1, "one ownership event is published");
    const auto identities = cp::game_identities(config);
    const auto saved = cp::save_game_checkpoint(game, identities).value();
    auto restored = cp::load_game_checkpoint(saved, identities, {}, executor).value();
    expect(restored.session.state_sha256() == game.state_sha256() && owner_of(restored.session, 2) == 2,
        "a checkpoint of the changed galaxy restores equal");
    // Like a story gift, an empty planet without residual influence returns to neutral (WGM-67).
    auto no_residual = setup(); no_residual.debug_commands = true;
    no_residual.control->planets[1].retains_residual = false;
    auto transient = eawr::campaign::GameSession::create(no_residual).value();
    transient.submit({{0, gc::SeatId{1}, 1}, gc::DebugSetPlanetOwner{2, 2}}).value();
    std::size_t transient_events = 0;
    bool gave_planet = false;
    for (int i = 0; i < 12; ++i) {
        const auto tick = transient.step(executor).value();
        for (const auto& event : tick.galaxy->events()) {
            if (event.kind == gc::GalacticEventKind::planet_owner_changed && event.subject == 2) {
                ++transient_events;
                if (event.value == 2) gave_planet = true;
            }
        }
    }
    expect(gave_planet && owner_of(transient, 2) == 3 && transient_events == 2,
        "an empty planet without residual influence goes neutral after the console gift");
    // The same command on a galaxy without a control model keeps the plain owner write.
    auto bare = setup(); bare.debug_commands = true; bare.control.reset();
    auto plain = gc::GalacticSession::create(bare).value();
    plain.submit({{0, gc::SeatId{1}, 1}, gc::DebugSetPlanetOwner{2, 2}}).value();
    (void)plain.step(executor).value();
    expect(plain.snapshot()->planets()[1].owner == 2, "without a control model the owner is written as before");
}
void space_only_conquest() {
    production_controller_from_queues();
    residual_influence_none();
    planet_faction_gift();
    debug_owner_is_a_change_of_control();
    space_only_conquest_for("space-only system that retains residual influence", true);
    space_only_conquest_for("Antar-shaped system (no residual influence)", false);
}
void alignment_strength() {
    const auto half = Fixed::from_ratio(1, 2).value();
    {
        auto config = setup(); auto control = *config.control; auto p = control.planets[0];
        p.ground_base = {1, 5};
        control.alignment_modifiers = {{1, 1, half}};
        control.ability_types = {{1, {{false, true, static_cast<std::uint32_t>(-1), Fixed::from_ratio(1, 4).value()}}}};
        control.ability_sources = {{1, 20, 1, 0, 1}};
        const auto result = calculate(control, p, state(1, 1, 1)).state;
        expect(result.alignment_multiplier == half
            && result.current == eawr::sim::math::add(f(1), Fixed::from_ratio(2, 105).value()).value(),
            "RGC-130 alignment and ability share category minus one minimum");
        control.alignment_modifiers[0].multiplier = Fixed::from_raw(4000003);
        control.ability_types = {{1, {{false, true, static_cast<std::uint32_t>(-3), Fixed::from_raw(8000003)},
            {false, true, static_cast<std::uint32_t>(-2), Fixed::from_raw(9600006)}}}};
        control.ability_sources.push_back({1, 20, 1, 1, 1});
        expect(calculate(control, p, state(1, 1, 1)).state.current
            == eawr::sim::math::add(f(1), Fixed::from_raw(1228114)).value(),
            "RGC-131 categories below minus one precede alignment in fixed product order");
    }
    for (const auto strength : {f(2), f(4)}) {
        const auto like = eawr::campaign::prepare_control_alignment_multiplier(strength, true, half).value();
        const auto opposing = eawr::campaign::prepare_control_alignment_multiplier(strength, false, half).value();
        expect(like == (strength == f(2) ? f(0) : f(-1)) && opposing == (strength == f(2) ? f(2) : f(3)),
            "CGS-16 control producer preserves strengths two and four without clamping");
        auto config = setup(); auto& control = *config.control;
        control.alignment_modifiers = {{1, 1, like}};
        auto p = control.planets[0]; p.ground_base = {1, 5};
        auto prior = state(1, 1, 1);
        const auto first = calculate(control, p, prior).state;
        expect(first.alignment_multiplier == like && first.current > f(1) && first.current < f(2),
            "CGS-17 raw zero/negative source is retained and consumed through the positive aggregate floor");
        std::size_t services{};
        while (prior.current != f(5) && services < 20) { prior = calculate(control, p, prior).state; ++services; }
        expect(services == 9 && prior.current == f(5), "CGS-17 seven-second base with floor0.01 gains four points in nine services");
        expect(calculate(control, p, prior).state.current == f(5), "CGS-17 exact target does not write even with a negative source");
        p.ground_base.level = 1;
        auto degrading = calculate(control, p, prior).state;
        expect(degrading.alignment_multiplier == like && degrading.current > f(4) && degrading.current < f(5),
            "CGS-17 degrading changed target keeps the installed alignment source");
        control.alignment_modifiers[0].multiplier = opposing;
        expect(calculate(control, p, degrading).state.alignment_multiplier == like,
            "CGS-17 unchanged target does not replace a retained source");
        p.ground_base.level = 5; control.alignment_modifiers.clear();
        const auto removed = calculate(control, p, degrading).state;
        expect(!removed.alignment_multiplier && removed.current < eawr::sim::math::add(degrading.current, Fixed::from_ratio(1, 100).value()).value(),
            "CGS-17 changed nondegrading target removes an absent alignment effect");
        control.alignment_modifiers = {{1, 1, like}};
        expect(!calculate(control, p, gc::PlanetControl{1}).state.alignment_multiplier,
            "CGS-17 fresh complete placement does not install an alignment source");
        control.planets[0] = p;
        for (const auto& planet : config.planets) control.state.push_back(state(planet.id, planet.owner, 0));
        control.state[0] = first;
        auto signed_config = config;
        signed_config.control->state[0].current = f(-1);
        expect(bool(gc::validate_setup(signed_config)), "CGS-17 signed current control remains admitted");
        signed_config.control->state[0].current = f(6);
        expect(bool(gc::validate_setup(signed_config)), "CGS-17 current control above five remains admitted");
        auto extreme = first; extreme.current = Fixed::from_raw(std::numeric_limits<std::int64_t>::min());
        auto recovered = gc::calculate_planet_control(control, p, extreme, {}, nullptr, {}, 0);
        expect(recovered && recovered.value().state.current == f(5) && recovered.value().degraded,
            "CGS-17 signed current overflow accepts the bounded target under class C");
        if (recovered) {
            eawr::core::LoadNoteCollector notes; notes.merge(recovered.value().notes);
            const auto emitted = notes.snapshot();
            expect(std::any_of(emitted.begin(), emitted.end(), [](const auto& note) {
                return note.code == "EAWR-LOAD-1114" && note.classification == eawr::core::LoadCategory::unknown_degrade
                    && note.action == eawr::core::LoadAction::runtime_degraded && note.object == "1"
                    && note.effective_value == std::to_string(f(5).raw());
            }), "CGS-17 signed current overflow records its class-C effective value");
        }
        auto session = eawr::campaign::GameSession::create(config).value();
        const auto identities = cp::game_identities(config);
        const auto saved = cp::save_game_checkpoint(session, identities).value();
        eawr::platform::ThreadWorkerAdapter pool(1);
        auto restored = cp::load_game_checkpoint(saved, identities, {}, pool);
        expect(restored && restored.value().session.galaxy().snapshot()->control()->state[0].alignment_multiplier == like,
            "alignment retained source survives owner checkpoint roundtrip");
        if (restored) for (int tick = 0; tick < 10; ++tick) {
            static_cast<void>(session.step(pool).value());
            static_cast<void>(restored.value().session.step(pool).value());
            expect(session.state_sha256() == restored.value().session.state_sha256(),
                "retained alignment source checkpoint continues identically");
        }
        const auto bytes = gc::write_replay({config, 1, {}});
        expect(bool(bytes), "alignment replay encodes");
        if (bytes) {
            const auto decoded = gc::parse_replay(bytes.value());
            expect(decoded && decoded.value().setup.control == config.control,
                "alignment producer and retained source survive replay roundtrip");
        }
    }
}
void transitions() {
    const auto s = setup(); auto c = *s.control; auto p = c.planets[0]; auto prior = state(1, 1, 2);
    c.ability_types = {{1, {{true, true, 0, {}}}}}; c.ability_sources = {{1, 20, 1, 0, 2}};
    p.ground_base = {2, 1};
    auto result = calculate(c, p, prior);
    expect(result.owner_changed && result.stop_production && result.state.current_player == 2 && result.state.current == Fixed{},
        "WGM-72/74 target-player reset happens before degrading protection; threshold drop stops production");
    c.ability_sources.clear(); result = calculate(c, p, prior);
    const auto delta = Fixed::from_ratio(1, 210).value();
    expect(result.state.current == delta && result.state.target == f(1), "WGM-73 rate is one point per authored duration, not whole-planet ETA");
    prior = result.state;
    for (int i = 1; i < 210; ++i) prior = calculate(c, p, prior).state;
    expect(prior.current == f(1), "transition stops exactly at target without overshoot");
    p.ground_base = {1, 2}; prior = state(1, 1, 1);
    p.transition_modifiers = {{1, 100, f(2), 0}, {1, 101, f(3), 0}, {2, 102, Fixed::from_ratio(1, 2).value(), 0}};
    expect(calculate(c, p, prior).state.current == eawr::sim::math::add(f(1), delta).value(), "transition modifiers take category minimum then multiply categories");
    p.transition_modifiers[0].expires_frame = 5;
    expect(calculate(c, p, prior, {}, {}, 6).state.current < calculate(c, p, prior, {}, {}, 5).state.current,
        "expired fastest modifier leaves slower same-category source");
    c.ability_sources = {{1, 20, 1, 0, 1}}; p.ground_base.level = 1; prior = state(1, 1, 3);
    expect(calculate(c, p, prior).state.current == f(3), "political protection suppresses same-player degradation");
    p.ground_base.level = 5;
    expect(calculate(c, p, prior).state.current > f(3), "political protection does not suppress gains");
    // WGM-U11 capture (retail debug build, stock Coruscant): a gain took 7.07 s per point without Tarkin and 1.73 s with him
    // (authored Time_Reduction_Percentage 0.25 as a direct multiplier), and the decay stayed held while he was present.
    auto hero = c; hero.ability_types = {{1, {{true, true, 0, {}}, {false, true, 0, Fixed::from_ratio(1, 4).value()}}}};
    p.ground_base = {2, 1};
    const auto frames_to_target = [&](const std::vector<gc::ControlAbilitySource>& sources) {
        hero.ability_sources = sources;
        auto now = state(1, 1, 2);
        now = calculate(hero, p, now).state;  // the target player flips to 2: current restarts from zero and takes its first step
        int frames = 1;
        while (now.current != f(1) && frames < 1000) { now = calculate(hero, p, now).state; ++frames; }
        return frames;
    };
    expect(frames_to_target({}) == 210, "no source: one point takes seven seconds (210 service frames)");
    expect(frames_to_target({{1, 20, 1, 1, 2}}) == 53, "transition source: one point takes 1.75 seconds (53 service frames)");
    expect(frames_to_target({{1, 20, 1, 0, 2}}) == 211, "protection source alone does not speed the gain (one held service at the owner flip)");
    expect(frames_to_target({{1, 20, 1, 0, 2}, {1, 20, 1, 1, 2}}) == 54, "both abilities of one hero: the held flip service, then the faster gain");
    expect(frames_to_target({{1, 20, 1, 1, 1}}) == 210, "a transition source of the other player does not speed the gain");
    hero.ability_sources = {{1, 20, 1, 0, 1}, {1, 20, 1, 1, 1}}; p.ground_base = {1, 1};
    expect(calculate(hero, p, state(1, 1, 3)).state.current == f(3), "decay stays held while the hero is present");
    hero.ability_sources.clear();
    expect(calculate(hero, p, state(1, 1, 3)).state.current < f(3), "decay resumes when the hero leaves");
}
void protection_lifecycle() {
    auto initial = setup();
    initial.planets[1].owner = 1; initial.planets[2].owner = 2;
    for (std::size_t i = 0; i < 3; ++i) initial.control->planets[i].ground_base = {initial.planets[i].owner, 1};
    initial.control->state = {state(1, 1, 5), state(2, 1, 5), state(3, 2, 1)};
    initial.control->types[2].political_control = 0; initial.control->routes[0].political_gain = {};
    initial.control->ability_types = {{3, {{true, true, 0, {}}, {true, false, 0, {}}}}};
    initial.fleets[0].members = {{21, 2}};
    initial.movement->types[1].transport = true;
    initial.movement->contents = {{21, {{30, 3}, {31, 3}}}};
    initial.player_economy.emplace(); initial.fiscal.emplace(); initial.fiscal->credit_cap_per_planet = f(1000);
    for (const auto& player : initial.players) {
        initial.player_economy->players.push_back({player.player_id, {}, f(1000), 0, 5});
        initial.fiscal->players.push_back({player.player_id, false, f(1)});
    }
    for (const auto& planet : initial.planets) initial.fiscal->planets.push_back({planet.id, {}});
    enable_production(initial);
    initial.census = gc::PopulationCensus{{{1, {}, 0}, {2, {}, 0}, {3, {}, 0}},
        {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
        {{21, 2, 1, 1, 10, false, false, 2}, {22, 1, 2, 3, 11, false, false, 1},
         {30, 3, 1, 1, 21, false, false, 3}, {31, 3, 1, 1, 21, false, false, 3}}};
    qualify_census_roles(*initial.census, {21});
    auto bad = initial; bad.control->ability_sources = {{1, 999, 3, 0, 1}};
    expect(!gc::validate_control_setup(bad), "unbound protection source refuses setup");
    const auto delta = Fixed::from_ratio(1, 210).value();
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = eawr::campaign::GameSession::create(initial);
        if (!made) throw std::runtime_error(made.error().message);
        auto game = std::move(made).value();
        const auto sources = [&]() -> const auto& { return game.galaxy().snapshot()->control()->ability_sources; };
        expect(sources().size() == 2 && sources()[0].actor == 30 && sources()[1].actor == 31,
            "nested actor sources register separately; disabled sibling is absent");
        auto step = game.step(executor).value(); std::vector<std::string> hashes{step.state_hash.get()};
        expect(step.galaxy->control()->state[0].current == f(5) && step.galaxy->control()->state[0].target == f(1),
            "capture parity: present source holds current5 against target1");
        const auto identities = cp::game_identities(initial);
        const auto saved = cp::save_game_checkpoint(game, identities).value();
        auto restored = cp::load_game_checkpoint(saved, identities, {}, executor).value();
        expect(restored.session.galaxy().snapshot()->control()->ability_sources == sources()
            && cp::save_game_checkpoint(restored.session, identities).value() == saved,
            "checkpoint retains the exact sources and canonical bytes");
        galactic_test::mark_saved(game);
        for (int tick = 0; tick < 3; ++tick)
            expect(game.step(executor).value().state_hash.get() == restored.session.step(executor).value().state_hash.get(),
                "restored protection continuation matches");
        // A GameSession hands the galaxy's loss path only to its owners, so deaths run on the galaxy itself.
        const std::array<eawr::sim::EntityId, 1> first{30}, second{31};
        auto lost = gc::GalacticSession::create(initial).value();
        const auto lost_control = [&]() -> const auto& { return *lost.snapshot()->control(); };
        auto lost_tick = lost.step(executor).value(); hashes.push_back(lost_tick.state_hash.get());
        lost.apply_battle_losses(first).value();
        expect(lost_control().ability_sources.size() == 1 && lost_control().ability_sources[0].actor == 31,
            "death removes only its own source");
        lost_tick = lost.step(executor).value(); hashes.push_back(lost_tick.state_hash.get());
        expect(lost_control().state[0].current == f(5), "overlapping surviving source holds control");
        lost.apply_battle_losses(second).value();
        expect(lost_control().ability_sources.empty(), "last source death removes protection immediately");
        for (int tick = 0; tick < 841; ++tick) {
            lost_tick = lost.step(executor).value(); hashes.push_back(lost_tick.state_hash.get());
            if (tick == 96) expect(lost_control().state[0].current == Fixed::from_raw(f(5).raw() - 97 * delta.raw()),
                "97 service frames follow one point per seven active seconds");
        }
        expect(lost_control().state[0].current == f(1), "capture parity: absent source settles at1");
        // Fleet management and a battle return move or remove actors; each source follows only its own actor.
        // A detached unit becomes a second fleet at the source planet, so the transport can merge into it and split out again.
        auto reshaped_setup = initial; reshaped_setup.fleet_control->detached_units = {{{23, 1}, 1, 1}};
        reshaped_setup.census->objects.insert(reshaped_setup.census->objects.begin() + 2, {23, 1, 1, 1, 0, false, false, 1});
        qualify_census_roles(*reshaped_setup.census, {21});
        const auto require = [](const auto& result, std::string_view what) {
            if (!result) throw std::runtime_error(std::string(what) + ": " + result.error().message);
        };
        auto made_reshaped = gc::GalacticSession::create(reshaped_setup);
        require(made_reshaped, "reshaped session");
        auto reshaped = std::move(made_reshaped).value();
        const auto held = [&]() -> const auto& { return reshaped.snapshot()->control()->ability_sources; };
        const auto before = held();
        const auto fleet_of = [&](eawr::sim::EntityId member) {
            for (const auto& row : reshaped.snapshot()->fleets())
                for (const auto& entry : row.members) if (entry.id == member) return row.id;
            return gc::FleetId{};
        };
        const auto held_at_five = [&] { return held() == before && reshaped.snapshot()->control()->state[0].current == f(5); };
        require(reshaped.submit({{0, gc::SeatId{1}, 1}, gc::CreateFleet{1, {23}, 0}}), "reshape submit 1");
        { const auto stepped = reshaped.step(executor); require(stepped, "reshape step 1"); }
        const auto anchor = fleet_of(23);
        expect(anchor != 0 && anchor != 10, "detached unit forms a second fleet");
        require(reshaped.submit({{reshaped.snapshot()->completed_tick(), gc::SeatId{1}, 2}, gc::MergeFleets{10, anchor}}), "reshape submit 2");
        { const auto stepped = reshaped.step(executor); require(stepped, "reshape step 2"); }
        expect(fleet_of(21) == anchor, "fleet merge moves the transport into the target fleet");
        expect(held_at_five(), "fleet merge keeps the carried sources");
        require(reshaped.submit({{reshaped.snapshot()->completed_tick(), gc::SeatId{1}, 3}, gc::RemoveFleetMembers{anchor, {21}}}), "reshape submit 3");
        { const auto stepped = reshaped.step(executor); require(stepped, "reshape step 3"); }
        expect(fleet_of(21) == 0, "fleet split detaches the transport");
        expect(held_at_five(), "fleet split keeps the carried sources");
        auto returned = gc::GalacticSession::create(initial).value();
        gc::ControlBattleReturn battle; battle.planet = 1; battle.invader = 2; battle.defender = 1; battle.winner = 1;
        require(returned.apply_control_battle(battle), "battle return 1");
        expect(returned.snapshot()->control()->ability_sources == before, "battle return without losses keeps every source");
        battle.destroyed = {30};
        require(returned.apply_control_battle(battle), "battle return 2");
        const auto& left = returned.snapshot()->control()->ability_sources;
        expect(left.size() == 1 && left[0].actor == 31, "battle return removes only the destroyed actor's source");
        auto traveling = eawr::campaign::GameSession::create(initial).value();
        traveling.submit({{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}).value();
        bool arrived{};
        for (unsigned tick = 0; tick < 500; ++tick) {
            const auto moved = traveling.step(executor).value(); hashes.push_back(moved.state_hash.get());
            const auto& rows = moved.galaxy->control()->ability_sources;
            if (tick == 0) expect(rows.empty() && moved.galaxy->control()->state[0].current < f(5),
                "departing carried sources cease protection while in transit");
            if (rows.empty()) continue;
            expect(rows.size() == 2 && rows[0].planet == 2 && rows[1].planet == 2, "arrival transfers both sources to destination");
            expect(traveling.step(executor).value().galaxy->control()->state[1].current == moved.galaxy->control()->state[1].current,
                "arriving source freezes destination degradation");
            arrived = true; break;
        }
        expect(arrived, "source movement reaches destination");
        if (workers == 1) baseline = hashes; else expect(hashes == baseline, "protection lifecycle equal on1/2/4/8 workers");
    }
    auto inputs = *initial.control; auto actor = initial.census->objects[2];
    auto planet = inputs.planets[0]; auto prior = state(1, 1, 5);
    gc::update_control_actor(inputs, actor);
    expect(calculate(inputs, planet, prior).state.current == f(5), "source ownership protects its target player");
    actor.owner = 2; gc::update_control_actor(inputs, actor);
    expect(calculate(inputs, planet, prior).state.current < f(5), "captured source ceases old-owner protection");
    planet.ground_base.owner = 2;
    expect(calculate(inputs, planet, prior).state.current == Fixed{}, "protection does not prevent target-player reset during capture");
    actor.dead = true; gc::update_control_actor(inputs, actor);
    expect(inputs.ability_sources.empty(), "dead actor cannot supply protection");
    actor.dead = false; actor.delete_pending = true; gc::update_control_actor(inputs, actor);
    expect(inputs.ability_sources.empty(), "delete-pending actor cannot supply protection");
    actor.delete_pending = false; actor.planet = 0; gc::update_control_actor(inputs, actor);
    expect(inputs.ability_sources.empty(), "in-transit actor has no protection target");
    actor.planet = 1; actor.owner = 1; gc::update_control_actor(inputs, actor);
    actor.current_type = 1; gc::update_control_actor(inputs, actor);
    expect(inputs.ability_sources.empty(), "type change removes the former ability");
    inputs.ability_types = {{3, {{false, true, 0, Fixed::from_ratio(1, 4).value()},
        {false, true, 0, Fixed::from_ratio(1, 2).value()}, {false, true, 1, Fixed::from_ratio(1, 2).value()}}}};
    actor.current_type = 3; gc::update_control_actor(inputs, actor); planet.ground_base = {1, 1};
    expect(calculate(inputs, planet, prior).state.current == Fixed::from_raw(f(5).raw() - Fixed::from_ratio(4, 105).value().raw()),
        "automatic time bonuses use category minimum then product, without subtracting from one");
    inputs.ability_types[0].abilities[0].multiplier = {};
    expect(calculate(inputs, planet, prior).state.current > f(4)
        && calculate(inputs, planet, prior).state.current < f(5), "CGS-17 zero authored time uses the aggregate floor");
    // Integer categories are signed in the sourced modifier service. Three
    // inexact Q24 multipliers expose an unsigned-order rounding difference.
    inputs.ability_types[0].abilities = {{false, true, std::numeric_limits<std::uint32_t>::max(), Fixed::from_raw(4000003)},
        {false, true, 0, Fixed::from_raw(8000003)}, {false, true, 1, Fixed::from_raw(9600006)}};
    // Signed-order product rounds to raw 1091396 (unsigned order: 1091395), above the CGS-17 floor, so the service rate is 1/(7 s * 30 * product).
    const auto signed_delta = Fixed::from_raw(1228112);
    expect(calculate(inputs, planet, prior).state.current == eawr::sim::math::subtract(f(5), signed_delta).value(),
        "negative mod stacking categories multiply in signed order before positive categories");
}
gc::GalacticReplay replay() {
    gc::GalacticReplay r; r.setup = setup(); r.final_tick_count = 240;
    r.commands = {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}},
        {{8, gc::SeatId{1}, 2}, gc::LandFleet{10, 2}}, {{9, gc::SeatId{1}, 3}, gc::PauseGalaxy{}},
        {{12, gc::SeatId{1}, 4}, gc::ResumeGalaxy{}}, {{20, gc::SeatId{1}, 5}, gc::SetSpeed{false, f(8)}}};
    return r;
}
void replay_checkpoint_and_hooks() {
    auto r = replay();
    r.setup.observer.emplace(); auto& observer = *r.setup.observer; observer.human_observers = {1}; observer.solo_reference_human = 1;
    for (const auto& player : r.setup.players) observer.players.push_back({player.player_id, false, false, 0});
    for (const auto& planet : r.setup.planets) {
        gc::ObserverPlanet row; row.planet = planet.id;
        row.allegiance = row.target_owner = row.current_owner = row.current_controller = planet.owner;
        observer.planets.push_back(row);
    }
    observer.types = {{1, false, false, false}, {2, false, false, false}, {3, false, false, false}};
    observer.planet_spies = {{2, 1, "capture network", gc::bit(gc::Intelligence::income), f(-1), f(30), gc::SpyStyle::galactic_automatic, true, false}};
    expect(bool(gc::initialize_campaign_observer(r.setup, {})), "control fixture initializes registered planet spy");
    const auto bytes = gc::write_replay(r).value();
    expect(gc::parse_replay(bytes).value() == r, "control inputs, current/target, history and landing command roundtrip");
    auto combined = r; combined.setup.seat_control.emplace();
    combined.setup.seat_control->teams = {{1, gc::SeatId{1}, false}};
    for (const auto& player : combined.setup.players)
        combined.setup.seat_control->controllers.push_back({player.player_id,
            player.player_id == 1 ? gc::FactionControl::human : gc::FactionControl::ai,
            gc::FactionControl::ai, {1, 2}, {3, 4}});
    combined.setup.player_economy.emplace();
    for (const auto& player : combined.setup.players)
        combined.setup.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
    combined.setup.fiscal.emplace(); combined.setup.fiscal->credit_cap_per_planet = f(1000);
    for (const auto& player : combined.setup.players)
        combined.setup.fiscal->players.push_back({player.player_id, true, f(1)});
    for (const auto& planet : combined.setup.planets)
        combined.setup.fiscal->planets.push_back({planet.id, f(20)});
    enable_production(combined.setup);
    expect(gc::parse_replay(gc::write_replay(combined).value()).value() == combined,
        "all eight graph/fleet/economy/movement/seat/fiscal/production/political replay extensions coexist");
    const eawr::sim::InlineExecutor serial;
    auto composed = eawr::campaign::GameSession::create(combined.setup).value();
    (void)composed.step(serial).value();
    expect(composed.galaxy().snapshot()->seat_control().has_value() && composed.galaxy().snapshot()->control()
        && composed.galaxy().snapshot()->player_economy()->players[0].credits == f(100),
        "seat policy and political state both survive snapshot publication with economy enabled");
    const auto identities = cp::game_identities(combined.setup);
    const auto checkpoint = cp::save_game_checkpoint(composed, identities).value();
    auto restored_composed = cp::load_game_checkpoint(checkpoint, identities, {}, serial).value();
    expect(restored_composed.session.step(serial).value().state_hash.get() == composed.step(serial).value().state_hash.get(),
        "combined seat and political checkpoint continues with identical state");
    for (std::size_t size = 0; size < bytes.size(); size += 19) expect(!gc::parse_replay(std::span(bytes).first(size)), "truncated control replay refuses");
    auto bad = r.setup; bad.control->relations.pop_back(); expect(!gc::validate_setup(bad), "relation table must cover every player pair");
    bad = r.setup; bad.control->players[0].faction = 2; expect(!gc::validate_setup(bad), "control faction identities must match owning players");
    bad = r.setup; bad.control->planets[0].landed = {{20, 2, 1}}; expect(!gc::validate_setup(bad), "surface identity cannot alias an orbit member");
    bad = r.setup; bad.control->planets[0].landed = {{40, 2, 1}}; bad.control->absent_forces = {40};
    expect(!gc::validate_setup(bad), "dead roster identity cannot supply live surface control");
    bad = r.setup; bad.control->planets[0].special_control = {f(1), f(1), f(1), f(1)}; expect(!gc::validate_setup(bad), "three special-control categories maximum");
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = eawr::campaign::GameSession::from_replay(r).value();
        std::size_t captures = 0, ownership = 0;
        game.set_control_effects_handler([&](const auto effects, const auto planets) {
            for (const auto& effect : effects) {
                if (effect.owner_changed) {
                    ++ownership; const auto planet = std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == effect.planet; });
                    expect(planet != planets.end() && planet->owner == effect.new_owner, "credit-cap/visibility hook receives COMMITTED planet owners before fiscal");
                }
                if (effect.first_capture) { ++captures; expect(effect.capture_reward == f(250), "first capture carries authored reward"); }
            }
            return eawr::core::Result<void>::success();
        });
        std::vector<std::string> hashes;
        std::optional<eawr::campaign::GameSession> restored;
        for (std::uint64_t tick = 0; tick < r.final_tick_count; ++tick) {
            const auto step = game.step(pool).value(); hashes.push_back(step.state_hash.get() + ":" + step.galaxy->sha256());
            if (tick == 0) expect(step.galaxy_work.control_planets == r.setup.planets.size()
                && step.galaxy_work.control_route_visits == 2 * r.setup.routes.size()
                && step.galaxy_work.control_member_visits == 1,
                "control work visits each planet and only its incident routes and present flattened members");
            expect(game.galaxy().state_sha256() == game.galaxy().cached_state_hash().get(), "dirty section cache equals full control state hash");
            if (tick == 8) {
                expect(step.galaxy->control()->planets[1].landed == std::vector<gc::SurfaceForce>{{21, 2, 1}}, "uncontested landing moves the persistent transport to surface");
                expect(step.galaxy->planets()[1].owner == 1 && step.galaxy->control()->state[1].current < f(1), "conquest changes controller through allegiance and retains gradual control amount");
                std::size_t old_sources{}, new_sources{};
                for (const auto& record : step.galaxy->observer()->records) for (const auto& source : record.sources)
                    if (source.source == 2 && source.ability == 1) {
                        old_sources += record.player == 3; new_sources += record.player == 1;
                    }
                expect(old_sources == 0 && new_sources == r.setup.planets.size(),
                    "ordered military capture transfers nearby spy intelligence before snapshot/fiscal readers");
            }
            if (tick == 60) {
                const auto ids = cp::game_identities(r.setup);
                const auto saved = cp::save_game_checkpoint(game, ids).value();
                auto loaded = cp::load_game_checkpoint(saved, ids, {}, pool).value();
                expect(loaded.session.state_sha256() == game.state_sha256(), "checkpoint retains half-complete political transition and capture history");
                restored.emplace(std::move(loaded.session));
            } else if (tick > 60 && restored) expect(restored->step(pool).value().state_hash.get() == step.state_hash.get(), "restored transition proceeds without a second capture reward");
        }
        expect(captures == 1 && ownership == 1, "one owner transition and one first-capture effect");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "control hash/events/snapshots equal on 1/2/4/8 workers");
    }
}
// WST-146: a tutorial player's galactic item takes 5 s whatever its authored time; the flag is kept by the replay setup and
// by a checkpoint, and set_tutorial_player marks only a galaxy player.
void tutorial_player_production() {
    const auto fixture = [](const bool tutorial) {
        auto s = setup(); s.rules.fiscal_cycle_frames = 2;
        s.control->state = {state(1, 1, 1), state(2, 1, 1), state(3, 2, 1)};
        s.control->planets[1].ground_base = {1, 1};
        s.control->planets[2].ground_base = {2, 1};
        s.planets[1].owner = 1; s.planets[2].owner = 2;
        s.control->planets[0].ground_base = {};
        s.control->planets[0].retains_residual = true;
        s.fleets[1].orbit = 1; s.fleets[1].members = {{22, 2}};
        s.player_economy.emplace();
        s.player_economy->players = {{1, f(80), f(100), 0, 5}, {2, {}, f(100), 0, 5}, {3, {}, f(100), 0, 5}};
        s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(40);
        s.fiscal->players = {{1, true, f(1)}, {2, true, f(1)}, {3, false, f(1)}};
        s.fiscal->planets = {{1, f(20)}, {2, f(5)}, {3, f(7)}};
        s.seat_control.emplace(); s.seat_control->teams = {{1, gc::SeatId{1}, false}};
        for (const auto& player : s.players)
            s.seat_control->controllers.push_back({player.player_id,
                player.player_id == 1 ? gc::FactionControl::human : gc::FactionControl::ai,
                gc::FactionControl::ai, {}, {}});
        s.control->planets[0].starbase = {1, 1};
        enable_production(s);
        s.control->ability_types = {{2, {{true, true, 0, {}}}}};
        s.census = gc::PopulationCensus{{{1, {}, 0}, {2, {}, 0}, {3, {}, 0}},
            {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
            {{20, 1, 1, 1, 10, false, false, 1}, {21, 2, 1, 1, 10, false, false, 2},
             {22, 2, 2, 1, 11, false, false, 2}}};
        qualify_census_roles(*s.census);
        gc::ProductionOffer space; space.type = 1; space.domain = gc::ProductionDomain::space;
        space.price = f(4); space.seconds = Fixed::from_ratio(1, 10).value();
        space.affiliated = true; space.direct_build_allowed = true;
        auto ground = space; ground.type = 2; ground.domain = gc::ProductionDomain::ground; ground.price = f(3);
        s.production->planets[0].offers = {space, ground};
        s.control->players[0].tutorial = tutorial;
        return s;
    };
    for (const bool tutorial : {false, true}) {
        const auto s = fixture(tutorial);
        const gc::GalacticReplay input{s, 3, {
            {{1, gc::SeatId{1}, 1}, gc::ProductionCommand{1, 1, gc::ProductionAction::buy, gc::ProductionDomain::space, 0}}}};
        const eawr::sim::InlineExecutor serial;
        auto game = eawr::campaign::GameSession::from_replay(input).value();
        for (int i = 0; i < 2; ++i) (void)game.step(serial).value();
        const auto& queue = game.galaxy().snapshot()->production()->planets[0].queues[1];
        expect(queue.size() == 1 && queue.front().full_seconds == (tutorial ? f(5) : Fixed::from_ratio(1, 10).value()),
            tutorial ? "the tutorial player's item takes 5 s" : "another player's item keeps its authored time");
        const auto identities = cp::game_identities(s);
        const auto saved = cp::save_game_checkpoint(game, identities).value();
        auto restored = cp::load_game_checkpoint(saved, identities, {}, serial).value();
        expect(cp::save_game_checkpoint(restored.session, identities).value() == saved
            && restored.session.galaxy().snapshot()->control()->players[0].tutorial == tutorial, "a checkpoint keeps the tutorial flag");
    }
    auto world = gc::GalacticSession::create(fixture(false)).value();
    const auto before = world.snapshot()->control()->players;
    expect(!world.set_tutorial_player(99) && world.snapshot()->control()->players == before, "a player outside the galaxy is refused");
    expect(world.set_tutorial_player(2) && world.set_tutorial_player(2) && world.snapshot()->control()->players[1].tutorial
        && !world.snapshot()->control()->players[0].tutorial, "the flag marks that player only, and setting it again changes nothing");
}

void political_fiscal_deadline() {
    // GFSC-02 / GFD-02/05: political commit, cap clamp, listener, fresh income.
    auto s = setup(); s.rules.fiscal_cycle_frames = 2;
    s.control->state = {state(1, 1, 1), state(2, 1, 1), state(3, 2, 1)};
    s.control->planets[1].ground_base = {1, 1};
    s.control->planets[2].ground_base = {2, 1};
    s.planets[1].owner = 1; s.planets[2].owner = 2;
    // Delay the target-owner change until a landing exactly at the deadline.
    s.control->planets[0].ground_base = {};
    s.control->planets[0].retains_residual = true;
    s.fleets[1].orbit = 1; s.fleets[1].members = {{22, 2}};
    s.player_economy.emplace();
    s.player_economy->players = {{1, f(80), f(100), 0, 5}, {2, {}, f(100), 0, 5}, {3, {}, f(100), 0, 5}};
    s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(40);
    s.fiscal->players = {{1, true, f(1)}, {2, true, f(1)}, {3, false, f(1)}};
    s.fiscal->planets = {{1, f(20)}, {2, f(5)}, {3, f(7)}};
    s.seat_control.emplace(); s.seat_control->teams = {{1, gc::SeatId{1}, false}};
    for (const auto& player : s.players)
        s.seat_control->controllers.push_back({player.player_id,
            player.player_id == 1 ? gc::FactionControl::human : gc::FactionControl::ai,
            gc::FactionControl::ai, {}, {}});
    s.control->planets[0].starbase = {1, 1};
    enable_production(s);
    s.control->ability_types = {{2, {{true, true, 0, {}}}}};
    s.census = gc::PopulationCensus{{{1, {}, 0}, {2, {}, 0}, {3, {}, 0}},
        {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
        {{20, 1, 1, 1, 10, false, false, 1}, {21, 2, 1, 1, 10, false, false, 2},
         {22, 2, 2, 1, 11, false, false, 2}}};
    qualify_census_roles(*s.census);
    gc::ProductionOffer space; space.type = 1; space.domain = gc::ProductionDomain::space;
    space.price = f(4); space.seconds = Fixed::from_ratio(1, 10).value();
    space.affiliated = true; space.direct_build_allowed = true;
    auto ground = space; ground.type = 2; ground.domain = gc::ProductionDomain::ground; ground.price = f(3);
    s.production->planets[0].offers = {space, ground};
    const gc::GalacticReplay input{s, 5, {
        {{1, gc::SeatId{1}, 1}, gc::ProductionCommand{1, 2, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0}},
        {{1, gc::SeatId{1}, 2}, gc::ProductionCommand{1, 1, gc::ProductionAction::buy, gc::ProductionDomain::space, 0}},
        {{2, gc::SeatId{2}, 1}, gc::LandFleet{11, 1}}}};
    const eawr::sim::InlineExecutor serial;
    auto reference = eawr::campaign::GameSession::from_replay(input).value();
    std::vector<std::string> hashes;
    for (int i = 0; i < 2; ++i) hashes.push_back(reference.step(serial).value().state_hash.get());
    hashes.push_back(reference.step(serial).value().state_hash.get());
    for (int i = 3; i < 5; ++i) hashes.push_back(reference.step(serial).value().state_hash.get());
    const auto identities = cp::game_identities(s);
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = eawr::campaign::GameSession::from_replay(input).value();
        for (int i = 0; i < 2; ++i) expect(game.step(pool).value().state_hash.get() == hashes[i], "pre-deadline worker parity");
        expect(game.galaxy().snapshot()->production()->planets[0].queues[0].size() == 1
            && game.galaxy().snapshot()->production()->planets[0].queues[1].size() == 1,
            "both live prepaid queues exist before deadline conquest");
        const auto saved = cp::save_game_checkpoint(game, identities).value();
        auto restored = cp::load_game_checkpoint(saved, identities, {}, pool).value();
        expect(cp::save_game_checkpoint(restored.session, identities).value() == saved, "all eight extension checkpoint is canonical");
        auto& resumed = restored.session;
        bool clamped_before_listener = false;
        resumed.set_control_effects_handler([&](const auto effects, const auto planets) {
            for (const auto& effect : effects) if (effect.owner_changed && effect.planet == 1) {
                // Read the live canonical ledger; published snapshots represent the last tick.
                const auto bytes = resumed.galaxy().canonical_state_bytes();
                const auto read = [&](std::size_t offset, std::size_t width) {
                    std::uint64_t value = 0;
                    for (std::size_t i = 0; i < width; ++i) value |= std::uint64_t{bytes.at(offset + i)} << (i * 8);
                    return value;
                };
                for (std::size_t offset = 16; offset < bytes.size();) {
                    const auto id = read(offset, 2), size = read(offset + 4, 8);
                    if (id == static_cast<std::uint16_t>(gc::StateSection::players)) {
                        const auto balance_offset = offset + 12 + 4 + s.players.size() * 12 + 4 + 4;
                        clamped_before_listener = planets[0].owner == 2
                            && read(balance_offset, 8) == static_cast<std::uint64_t>(f(40).raw())
                            && read(balance_offset + 8, 8) == static_cast<std::uint64_t>(f(40).raw());
                    }
                    offset += 12 + static_cast<std::size_t>(size);
                }
            }
            return eawr::core::Result<void>::success();
        });
        const auto tick = resumed.step(pool).value();
        expect(tick.state_hash.get() == hashes[2], "political/fiscal same-frame checkpoint parity");
        const auto& ledger = resumed.galaxy().snapshot()->player_economy()->players;
        expect(ledger[0].credit_cap == f(40) && ledger[0].credits == f(40), "losing account clamps at ownership commit");
        expect(ledger[1].credit_cap == f(80) && ledger[1].credits == f(80), "capture reward and fresh fiscal income obey the new ownership cap at deadline");
        expect(tick.galaxy_work.fiscal_cycles == 1 && clamped_before_listener, "one due payment and cap-clamped conquest listener");
        const auto& producer = resumed.galaxy().snapshot()->production()->planets[0];
        expect(producer.queues[0].empty() && producer.queues[1].empty() && producer.target_owner == 2,
            "WGM-74 / WGEP-56 stops both queues through live control inputs before production");
        expect(producer.starbase_owner == 0 && producer.space_level == 0,
            "uncontested landing clears production's live station prerequisite input");
        expect(std::count_if(tick.galaxy->events().begin(), tick.galaxy->events().end(), [](const auto& event) {
            return event.kind == gc::GalacticEventKind::production_cancelled;
        }) == 2, "bulk control stop notifies each entry once without direct refund");
        const auto paid_checkpoint = cp::save_game_checkpoint(resumed, identities).value();
        auto after_paid = cp::load_game_checkpoint(paid_checkpoint, identities, {}, pool).value();
        expect(cp::save_game_checkpoint(after_paid.session, identities).value() == paid_checkpoint,
            "paid ledger, cancelled production and control history share canonical checkpoint");
        while (after_paid.session.completed_tick() < 5) {
            const auto index = after_paid.session.completed_tick();
            after_paid.session.scramble_storage_for_testing();
            expect(after_paid.session.step(pool).value().state_hash.get() == hashes[index],
                "eight-extension continuation neither repeats payment nor completes cancelled work");
        }
    }
}
// #12096 (WGEP-131/132, WGP-104): what the live scoring script hears, in commit order, with the facts of that moment.
using ScoringNotice = gc::GalacticSession::ScoringNotice;
std::vector<ScoringNotice> listen_to_scoring(gc::GalacticSession& world, const std::function<void()>& act) {
    std::vector<ScoringNotice> heard;
    world.set_scoring_notice_handler([&heard](const ScoringNotice& notice) { heard.push_back(notice); });
    act();
    world.set_scoring_notice_handler({});
    return heard;
}
void scoring_notices(const gc::GalacticReplay& station_input) {
    using Kind = ScoringNotice::Kind;
    const eawr::sim::InlineExecutor executor;
    auto world = gc::GalacticSession::from_replay(station_input).value();
    const auto built = listen_to_scoring(world, [&] { (void)world.step(executor).value(); });
    expect(built.size() == 2 && built[0].kind == Kind::production_begin && built[1].kind == Kind::production_finished,
        "a star base is begun and finished; its ordinary construction is no level change (WGEP-136)");
    expect(built[1].planet == 1 && built[1].type == 1 && !built[1].object && built[1].planet_owner == 1,
        "a finished star base created no object");
    gc::ControlBattleReturn returned;
    returned.planet = 1; returned.invader = 2; returned.defender = 1; returned.winner = 2; returned.station_killer = 2;
    const auto lost = listen_to_scoring(world, [&] { expect(bool(world.apply_control_battle(returned)), "the space return applies"); });
    expect(lost.size() == 1 && lost[0].kind == Kind::starbase_changed && lost[0].old_type == 1 && !lost[0].type
        && lost[0].planet_owner == 1 && lost[0].killer == 2, "a lost star base is told once, with the owner that lost it and the invader");

    auto given_setup = setup(); given_setup.control->planets[1].retains_residual = true;
    auto given = gc::GalacticSession::create(given_setup).value();
    const auto gift = listen_to_scoring(given, [&] { expect(given.set_planet_faction(2, 2).value(), "the gift applies"); });
    expect(gift.size() == 1 && gift[0].kind == Kind::planet_changed && gift[0].planet == 2 && gift[0].old_owner == 3
        && gift[0].new_owner == 2 && gift[0].planet_owner == 2, "a planet given by a story is told like a captured one");
    const auto again = listen_to_scoring(given, [&] { (void)given.set_planet_faction(2, 2); });
    expect(again.empty(), "a planet that keeps its owner tells nothing");

    const auto deaths = listen_to_scoring(given, [&] {
        const std::array<eawr::sim::EntityId, 1> first{20}, second{21};
        const std::array killers{gc::BattleKiller{20, 2}};
        expect(given.apply_battle_losses(first, killers) && given.apply_battle_losses(second), "the losses apply");
    });
    expect(deaths.size() == 2 && deaths[0].kind == Kind::object_destroyed && deaths[0].object == 20 && deaths[0].type == 1
        && deaths[0].object_owner == 1 && deaths[0].killer == 2 && deaths[1].object == 21 && deaths[1].killer == 3,
        "a loss names its owner, type and killer, the neutral player without a final blow");
}
void station_production_presence() {
    auto s = setup(); s.player_economy.emplace(); s.fiscal.emplace();
    s.fiscal->credit_cap_per_planet = f(1000);
    for (const auto& player : s.players) {
        s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
        s.fiscal->players.push_back({player.player_id, true, f(1)});
    }
    for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
    enable_production(s);
    gc::ProductionOffer station; station.type = 1; station.domain = gc::ProductionDomain::space;
    station.kind = gc::ProductionKind::starbase; station.price = f(3); station.base_level = 1;
    station.affiliated = true; station.direct_build_allowed = true;
    s.production->planets[0].offers = {station};
    const gc::GalacticReplay input{s, 3, {{{0, gc::SeatId{1}, 1},
        gc::ProductionCommand{1, 1, gc::ProductionAction::buy, gc::ProductionDomain::space, 0}}}};
    const eawr::sim::InlineExecutor serial;
    auto reference = eawr::campaign::GameSession::from_replay(input).value();
    std::vector<std::string> hashes;
    for (int i = 0; i < 3; ++i) hashes.push_back(reference.step(serial).value().state_hash.get());
    const auto identities = cp::game_identities(s);
    scoring_notices(input);
    auto direct = gc::GalacticSession::from_replay(input).value();
    (void)direct.step(serial).value();
    gc::ControlBattleReturn space_return;
    space_return.planet = 1; space_return.invader = 2; space_return.defender = 1; space_return.winner = 2;
    expect(bool(direct.apply_control_battle(space_return)), "space return reconciles produced station presence");
    expect(direct.snapshot()->control()->planets[0].starbase.level == 0
        && direct.snapshot()->production()->planets[0].space_level == 0
        && direct.snapshot()->production()->planets[0].starbase_owner == 0,
        "WGM-57 space return refreshes production prerequisites before next command admission");
    {
        // #3958: the planet owner counterattacks (invader) into an orbit held by the defender; the station that fought
        // stands for the planet owner's own starbase, so its loss reduces that starbase rather than being skipped.
        auto counter = gc::GalacticSession::from_replay(input).value();
        (void)counter.step(serial).value();
        gc::ControlBattleReturn counter_return;
        counter_return.planet = 1; counter_return.invader = 1; counter_return.defender = 2; counter_return.winner = 2;
        counter_return.station_owner = 1;
        expect(bool(counter.apply_control_battle(counter_return)), "counterattack space return reconciles");
        expect(counter.snapshot()->control()->planets[0].starbase.level == 0
            && counter.snapshot()->production()->planets[0].starbase_owner == 0,
            "#3958 a destroyed station reduces the starbase of the owner it stood for, not the orbit holder's");
        auto kept = gc::GalacticSession::from_replay(input).value();
        (void)kept.step(serial).value();
        counter_return.station_owner = 0;
        expect(bool(kept.apply_control_battle(counter_return)) && kept.snapshot()->control()->planets[0].starbase.level == 1,
            "a return without a station owner falls back to the defender, which does not own this starbase");
    }
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = eawr::campaign::GameSession::from_replay(input).value();
        expect(game.step(pool).value().state_hash.get() == hashes[0], "station placement worker parity");
        expect(game.galaxy().snapshot()->control()->planets[0].starbase == gc::ControlBase{1, 1}
            && game.galaxy().snapshot()->production()->planets[0].space_level == 1,
            "completed starbase supplies the political military presence record");
        const auto saved = cp::save_game_checkpoint(game, identities).value();
        auto restored = cp::load_game_checkpoint(saved, identities, {}, pool).value();
        expect(cp::save_game_checkpoint(restored.session, identities).value() == saved, "station/control checkpoint canonical");
        for (int i = 1; i < 3; ++i) expect(restored.session.step(pool).value().state_hash.get() == hashes[i],
            "later control service retains produced station prerequisites after restore");
    }
}
void tactical_built_persistence() {
    const gc::TacticalBuiltStructure winner_a{701, {f(7), f(-2), f(9)}, 0, 1};
    const gc::TacticalBuiltStructure winner_b{702, {f(-8), f(4), f(1)}, 5, 1};
    const gc::TacticalBuiltStructure loser{703, {f(3), {}, f(2)}, 3, 2};
    const gc::TacticalBuiltStructure neutral{704, {{}, f(1), {}}, 2, 3};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto s = setup(); s.fleets[0].orbit = 2; s.planets[1].owner = 2;
        s.control->planets[1].ground_base = {};
        auto world = gc::GalacticSession::create(s).value();
        expect(!world.add_tactical_built_structure(2, winner_a, 2), "WGT-84 rejects unequal child/holder owners");
        auto bad = winner_a; bad.enable_level = 6;
        expect(!world.add_tactical_built_structure(2, bad, 1), "WGT-84 checks the sourced enable-level limit");
        for (const auto& record : {loser, winner_a, neutral, winner_b})
            expect(bool(world.add_tactical_built_structure(2, record, record.owner)), "typed persistence writer accepts authored record");
        expect(bool(world.remove_tactical_built_structure(2, loser.type, {loser.position.x, loser.position.y, f(-50)}))
            && world.snapshot()->control()->planets[1].built_structures.size() == 3, "typed removal matches type, X and Y and ignores the height");
        // WGT-84: a place holds one record, whatever the type, the owner and the height of the next one.
        const auto held = world.snapshot()->control()->planets[1].built_structures;
        const auto entries = world.native_effects().size();
        expect(bool(world.add_tactical_built_structure(2, {705, {winner_a.position.x, winner_a.position.y, f(-40)}, 1, 2}, 2))
            && world.snapshot()->control()->planets[1].built_structures == held && world.native_effects().size() == entries,
            "a second record at an occupied place is refused without an error or a journal entry");
        expect(bool(world.add_tactical_built_structure(2, loser, loser.owner)), "removed tactical build can be recorded again");
        expect(world.native_effects().size() == 6 && world.native_effects().back().kind == gc::NativeEffectKind::tactical_built,
            "accepted add/remove writers enter the ordered native journal; rejected writes do not");
        auto journaled_game = eawr::campaign::GameSession::from_replay(world.record()).value();
        expect(bool(journaled_game.finish_native_reconstruction(executor)), "built-in typed owner reconstructs barrier persistence writes");
        expect(journaled_game.galaxy().snapshot()->control()->planets[1].built_structures == world.snapshot()->control()->planets[1].built_structures,
            "native replay reconstructs the same ordered records without tactical callbacks");
        const auto writer_identities = cp::game_identities(s);
        auto writer_restored = cp::load_game_checkpoint(cp::save_game_checkpoint(journaled_game, writer_identities).value(),
            writer_identities, {}, executor).value();
        expect(writer_restored.session.galaxy().snapshot()->control()->planets[1].built_structures == world.snapshot()->control()->planets[1].built_structures,
            "fresh checkpoint reconstructs journaled add/remove at frontier zero");
        const auto records = world.snapshot()->control()->planets[1].built_structures;
        expect(records == std::vector<gc::TacticalBuiltStructure>{winner_a, neutral, winner_b, loser},
            "WGT-84 writer preserves type, pose, enable level, owner and insertion order");
        s.control->planets[1].built_structures = records;
        const auto encoded = gc::write_replay({s, 0, {}}).value();
        expect(gc::parse_replay(encoded).value().setup.control->planets[1].built_structures == records,
            "tactical build records round trip in the galaxy encoding");
        auto game = eawr::campaign::GameSession::create(s).value();
        const auto identities = cp::game_identities(s);
        auto restored = cp::load_game_checkpoint(cp::save_game_checkpoint(game, identities).value(), identities, {}, executor).value();
        expect(restored.session.galaxy().snapshot()->control()->planets[1].built_structures == records,
            "fresh checkpoint keeps mixed-owner tactical persistence before capture");
        for (auto* session : {&game, &restored.session})
            expect(bool(session->submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}})), "uncontested military capture submits");
        const auto captured = game.step(executor).value();
        expect(restored.session.step(executor).value().state_hash.get() == captured.state_hash.get(), "restored capture equals uninterrupted capture");
        expect(captured.galaxy->control()->planets[1].built_structures == std::vector<gc::TacticalBuiltStructure>{winner_a, winner_b},
            "WGM-187 reverse fixup removes all other owners without conversion and preserves winner values/order");
        auto defender = s; auto defense = gc::GalacticSession::create(defender).value();
        gc::ControlBattleReturn returned; returned.planet = 2; returned.invader = 1; returned.defender = 2;
        returned.winner = 2; returned.land = true;
        expect(bool(defense.apply_control_battle(returned)), "defender win applies ordinary land return");
        expect(defense.snapshot()->control()->planets[1].built_structures == std::vector<gc::TacticalBuiltStructure>{loser},
            "winner-only persistence also applies when the defender wins");
        auto automatic = gc::GalacticSession::create(s).value();
        eawr::campaign::AutoResolveOutcomeApplication application; application.planet = 2; application.planet_type = "ModPlanet";
        application.invader = 1; application.defender = 2; application.land = true; application.fix_land_structures = true;
        application.result.conflict = 90; application.result.winner = 1;
        eawr::campaign::AutoResolveOutcomeServices services;
        services.control = [](auto&, const auto&) { return eawr::core::Result<void>::success(); };
        expect(bool(eawr::campaign::apply_auto_resolve_outcome(automatic, application, services)), "auto-resolve consumes the explicit persistence fix flag");
        expect(automatic.snapshot()->control()->planets[1].built_structures == std::vector<gc::TacticalBuiltStructure>{winner_a, winner_b},
            "automatic return filters tactical records even with a supplied control seam");
        std::vector<std::string> hashes{captured.state_hash.get(), world.step(executor).value().state_hash.get(), defense.step(executor).value().state_hash.get()};
        if (reference.empty()) reference = hashes; else expect(reference == hashes, "tactical persistence is equal on 1/2/4/8 workers");
    }
}
void capture_structure_cleanup() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto s = setup(); s.fleets[0].orbit = 2; s.planets[1].owner = 2;
        s.control->planets[1].ground_base = {2, 1}; s.control->planets[1].starbase = {2, 1};
        s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
        for (const auto& player : s.players) {
            s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
            s.fiscal->players.push_back({player.player_id, true, f(1)});
        }
        for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
        enable_production(s);
        auto& producer = s.production->planets[1];
        producer.objects = {{40, 3, 2, f(20), gc::ProductionDomain::ground, gc::ProductionKind::structure},
            {41, 3, 1, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure},
            {42, 1, 1, f(10), gc::ProductionDomain::ground, gc::ProductionKind::unit}};
        s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, f(1), 0}},
            {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
            {{20, 1, 1, 2, 10, false, false}, {21, 2, 1, 2, 10, false, false}, {22, 1, 2, 3, 11, false, false},
             {40, 3, 2, 2, 2, false, false}, {41, 3, 1, 2, 2, false, false}, {42, 1, 1, 2, 2, false, false}}};
        qualify_census_roles(*s.census);
        auto world = gc::GalacticSession::create(s).value();
        std::vector<eawr::sim::EntityId> lost;
        world.set_native_actor_changes_handler([&](const auto& snapshot, const auto changes) {
            for (const auto& change : changes) if (change.kind == gc::GalacticSession::NativeActorChange::Kind::lost) {
                lost.push_back(change.actor);
                expect(snapshot.production()->planets[1].objects.size() == 1,
                    "WGM-188 loss listeners receive the committed special actor removal");
            }
            return eawr::core::Result<void>::success();
        });
        gc::ControlBattleReturn returned; returned.planet = 2; returned.invader = 1; returned.defender = 2;
        returned.winner = 1; returned.land = true; returned.surviving_invaders = {{21, 2, 1}};
        expect(bool(world.apply_control_battle(returned)), "land winner applies military cleanup");
        expect(lost == std::vector<eawr::sim::EntityId>{40, 41}
            && world.snapshot()->production()->planets[1].objects == std::vector<gc::ProductionObject>{producer.objects[2]},
            "WGM-188 clears ground and orbital specials of either owner without converting or deleting ordinary units");
        const auto tick = world.step(executor).value();
        expect(tick.snapshot->population()[0].used == f(2), "removed special releases owned population while other actors remain");
        std::vector<std::string> hashes{tick.state_hash.get()};
        // The ordinary uncontested invasion must use the same special removal.
        s.control->planets[1].ground_base = {};
        auto game = eawr::campaign::GameSession::create(s).value();
        expect(bool(game.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}})), "undefended capture submits");
        const auto captured = game.step(executor).value(); hashes.push_back(captured.state_hash.get());
        expect(captured.galaxy->production()->planets[1].objects.size() == 1, "uncontested landing removes real specials too");
        const auto identities = cp::game_identities(s);
        auto restored = cp::load_game_checkpoint(cp::save_game_checkpoint(game, identities).value(), identities, {}, executor).value();
        expect(restored.session.galaxy().snapshot()->production()->planets[1].objects.size() == 1,
            "checkpoint restore does not resurrect removed structures");
        const auto continued = game.step(executor).value(); hashes.push_back(continued.state_hash.get());
        expect(restored.session.step(executor).value().state_hash.get() == continued.state_hash.get(), "special cleanup restore continues equally");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "special removal is equal on 1/2/4/8 workers");
    }
}
// WAR-43: an auto-resolve space return that destroys the losing planet's base clears the planet's space special structures
// through the ordinary special removal; ground specials and ordinary units stay. A real battle return (WGM-57) clears only
// what died in the fight, so the same station loss leaves every structure.
void space_return_special_structures() {
    using eawr::testing::result_diagnostic::take;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (const bool auto_resolve : {true, false}) {
            auto s = setup(); s.planets[1].owner = 2;
            s.control->planets[1].ground_base = {2, 1}; s.control->planets[1].starbase = {2, 2};
            s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
            for (const auto& player : s.players) {
                s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
                s.fiscal->players.push_back({player.player_id, true, f(1)});
            }
            for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
            enable_production(s);
            s.production->planets[1].objects = {{40, 3, 2, f(20), gc::ProductionDomain::ground, gc::ProductionKind::structure},
                {41, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure},
                {42, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure},
                {43, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure},
                {44, 1, 2, f(10), gc::ProductionDomain::ground, gc::ProductionKind::unit}};
            s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, f(1), 0}},
                {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
                {{20, 1, 1, 1, 10, false, false}, {21, 2, 1, 1, 10, false, false}, {22, 1, 2, 3, 11, false, false},
                 {40, 3, 2, 2, 2, false, false}, {41, 3, 2, 2, 2, false, false}, {42, 3, 2, 2, 2, false, false},
                 {43, 3, 2, 2, 2, false, false}, {44, 1, 2, 2, 2, false, false}}};
            qualify_census_roles(*s.census);
            auto world = take(gc::GalacticSession::create(s));
            std::vector<eawr::sim::EntityId> lost;
            world.set_native_actor_changes_handler([&](const auto& snapshot, const auto changes) {
                for (const auto& change : changes) if (change.kind == gc::GalacticSession::NativeActorChange::Kind::lost) {
                    lost.push_back(change.actor);
                    expect(snapshot.production()->planets[1].objects.size() == 2,
                        "WGM-188 loss listeners receive the committed special actor removal");
                }
                return eawr::core::Result<void>::success();
            });
            const auto count = [&](gc::ProductionDomain domain, gc::ProductionKind kind) {
                std::size_t n{};
                for (const auto& object : world.snapshot()->production()->planets[1].objects)
                    if (object.kind == kind && object.domain == domain) ++n;
                return n;
            };
            expect(count(gc::ProductionDomain::space, gc::ProductionKind::structure) == 3, "fixture starts with three space structures");
            for (int round = 1; round <= 2; ++round) {
                gc::ControlBattleReturn returned; returned.planet = 2; returned.invader = 1; returned.defender = 2;
                returned.winner = 1; returned.land = false; returned.station_level = 0;
                returned.clear_space_structures = auto_resolve;
                expect(bool(world.apply_control_battle(returned)), "space return applies");
                expect(world.snapshot()->control()->planets[1].starbase.level == 0, "the destroyed station is gone in both return paths");
                expect(count(gc::ProductionDomain::space, gc::ProductionKind::structure) == (auto_resolve ? 0U : 3U),
                    auto_resolve ? "WAR-43 the lost auto-resolve clears every space structure of the planet (round " + std::to_string(round) + ")"
                                 : "WGM-57 a real battle return leaves structures that did not die in the fight (round " + std::to_string(round) + ")");
                expect(count(gc::ProductionDomain::ground, gc::ProductionKind::structure) == 1, "a space return leaves ground structures");
                expect(count(gc::ProductionDomain::ground, gc::ProductionKind::unit) == 1, "a space return leaves ordinary units");
            }
            expect(lost == (auto_resolve ? std::vector<eawr::sim::EntityId>{41, 42, 43} : std::vector<eawr::sim::EntityId>{}),
                "only the cleared structures are reported lost, once");
            // The flag never clears a planet whose station survived.
            if (auto_resolve) {
                auto kept = take(gc::GalacticSession::create(s));
                gc::ControlBattleReturn returned; returned.planet = 2; returned.invader = 1; returned.defender = 2;
                returned.winner = 2; returned.station_level = 1; returned.clear_space_structures = true;
                expect(bool(kept.apply_control_battle(returned)) && kept.snapshot()->control()->planets[1].starbase.level == 1
                    && kept.snapshot()->production()->planets[1].objects.size() == 5, "a surviving station keeps its structures");
            }
            hashes.push_back(take(world.step(executor)).state_hash.get());
        }
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "space structure clearing is equal on 1/2/4/8 workers");
    }
}
// WAR-43 / WAR-44 / WGM-202: a space auto-resolve that destroys the planet's base, from the solver's allocation through the
// planned outcome and the stock control return to the galaxy. Only a base that fell on the losing side takes the planet's
// space special structures with it, also when the station belongs to a third party, which fights for the defender.
void auto_resolve_return_special_structures() {
    using eawr::testing::result_diagnostic::take;
    namespace campaign = eawr::campaign;
    struct Case { const char* label; gc::PlayerId holder, winner; bool cleared; };
    const Case cases[] = {{"the defender's base, defender loses", 2, 1, true}, {"the defender's base, defender wins", 2, 2, false},
        {"a third party's base, defender loses", 3, 1, true}, {"a third party's base, defender wins", 3, 2, false}};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (const auto& row : cases) {
            auto s = setup(); s.planets[1].owner = 2;
            s.control->planets[1].ground_base = {2, 1}; s.control->planets[1].starbase = {row.holder, 1};
            s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
            for (const auto& player : s.players) {
                s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
                s.fiscal->players.push_back({player.player_id, true, f(1)});
            }
            for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
            enable_production(s);
            s.production->planets[1].objects = {{40, 3, 2, f(20), gc::ProductionDomain::ground, gc::ProductionKind::structure},
                {41, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure},
                {42, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure}};
            s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, f(1), 0}},
                {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
                {{20, 1, 1, 1, 10, false, false}, {21, 2, 1, 1, 10, false, false}, {22, 1, 2, 3, 11, false, false},
                 {40, 3, 2, 2, 2, false, false}, {41, 3, 2, 2, 2, false, false}, {42, 3, 2, 2, 2, false, false}}};
            qualify_census_roles(*s.census);
            auto world = take(gc::GalacticSession::create(s));

            campaign::ConflictRecord conflict; conflict.id = 5; conflict.planet = 2; conflict.invader = 1; conflict.defender = 2;
            conflict.layer = campaign::BattleLayer::space; conflict.station_owner = row.holder; conflict.station_level = 1;
            campaign::AutoResolveRoster roster; roster.planet.id = 2; roster.planet.base_type = "Base_1";
            roster.planet.owner = campaign::station_side(conflict);
            campaign::AutoResolveRoundOutcome outcome; outcome.winner = row.winner;
            campaign::AutoResolveAllocation base; base.id = 2; base.owner = roster.planet.owner; base.base_changed = base.base_destroyed = true;
            outcome.allocations.push_back(base);
            campaign::AutoResolveOutcomeInputs inputs; inputs.planet_type = "Planet";
            inputs.base_level = [](const auto type) { return eawr::core::Result<std::uint32_t>::success(type.empty() ? 0U : 1U); };
            auto application = take(campaign::plan_auto_resolve_outcome(conflict, roster, outcome, inputs));
            const auto losses = take(campaign::auto_resolve_structure_losses(application, &world.snapshot()->control()->planets[1],
                world.snapshot()->production()->planets[1].objects, [](gc::TypeId) { return std::optional<std::string>("Yard"); }));
            expect(losses.size() == (row.cleared ? 2U : 0U), std::string("WAR-43a the listed losses are the cleared structures: ") + row.label);
            application.structure_losses = losses;
            campaign::AutoResolveOutcomeServices services; services.control = campaign::apply_auto_resolve_control_return;
            expect(bool(campaign::apply_auto_resolve_outcome(world, application, services)), std::string("the outcome applies: ") + row.label);
            expect(world.snapshot()->control()->planets[1].starbase.level == 0, std::string("the destroyed base is gone: ") + row.label);
            std::size_t yards{}, ground{};
            for (const auto& object : world.snapshot()->production()->planets[1].objects) {
                if (object.domain == gc::ProductionDomain::space) ++yards;
                else ++ground;
            }
            expect(yards == (row.cleared ? 0U : 2U) && ground == 1, std::string("WAR-43 only the losing side's base takes the space structures: ") + row.label);
            hashes.push_back(take(world.step(executor)).state_hash.get());
        }
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "the auto-resolve return is equal on 1/2/4/8 workers");
    }
}
// #9990 / WGM-58: a retreat return that clears the planet's yards must not erase the scored death of a yard that died in the
// same battle. Retail removes the yard through the ordinary special removal (WGM-188) and its battle loss is the enemy's kill; the
// casualty commit that follows the control return therefore still records the death and tells the loss story for that yard,
// while the yards that did not die are cleared without a battle death.
void retreat_yard_death_still_scored() {
    using eawr::testing::result_diagnostic::take;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto s = setup(); s.planets[1].owner = 2;
        s.control->planets[1].ground_base = {2, 1}; s.control->planets[1].starbase = {2, 2};
        s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
        for (const auto& player : s.players) {
            s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
            s.fiscal->players.push_back({player.player_id, true, f(1)});
        }
        for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
        enable_production(s);
        s.production->planets[1].objects = {{40, 3, 2, f(20), gc::ProductionDomain::ground, gc::ProductionKind::structure},
            {41, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure},
            {42, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure},
            {43, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure},
            {44, 1, 2, f(10), gc::ProductionDomain::ground, gc::ProductionKind::unit}};
        s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, f(1), 0}},
            {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
            {{20, 1, 1, 1, 10, false, false}, {21, 2, 1, 1, 10, false, false}, {22, 1, 2, 3, 11, false, false},
             {40, 3, 2, 2, 2, false, false}, {41, 3, 2, 2, 2, false, false}, {42, 3, 2, 2, 2, false, false},
             {43, 3, 2, 2, 2, false, false}, {44, 1, 2, 2, 2, false, false}}};
        qualify_census_roles(*s.census);
        auto world = take(gc::GalacticSession::create(s));
        std::vector<eawr::sim::EntityId> told;
        world.set_loss_story_handler([&](const gc::GalacticSession::LossStoryNotice& notice) {
            told.push_back(notice.actor);
            return eawr::core::Result<void>::success();
        });
        const auto deaths_before = world.score_ledger().deaths;
        // The defender (player 2) retreats, its station ends at level 0, and yard 41 died in the fight to player 1.
        gc::ControlBattleReturn returned; returned.planet = 2; returned.invader = 1; returned.defender = 2;
        returned.winner = 1; returned.land = false; returned.station_level = 0; returned.clear_space_structures = true;
        returned.destroyed = {41};
        expect(bool(world.apply_control_battle(returned)), "retreat return applies");
        std::vector<eawr::sim::EntityId> remaining;
        for (const auto& object : world.snapshot()->production()->planets[1].objects)
            if (object.kind == gc::ProductionKind::structure && object.domain == gc::ProductionDomain::space) remaining.push_back(object.id);
        expect(remaining == std::vector<eawr::sim::EntityId>{41}, "the yards that did not die are cleared; the fallen one waits for the casualty commit");
        const std::vector<eawr::sim::EntityId> destroyed{41};
        const std::vector<gc::BattleKiller> killers{{41, 1}};
        expect(bool(world.apply_battle_losses(destroyed, killers)), "the casualty commit applies");
        const auto& deaths = world.score_ledger().deaths;
        expect(deaths != deaths_before && deaths.contains({2, 1, 3}) && deaths.at({2, 1, 3}) == 1,
            "WGM-188 the yard that died in the retreat battle is still the enemy's kill: owner 2, killer 1, type 3, once");
        expect(told == std::vector<eawr::sim::EntityId>{41}, "only the fallen yard tells the loss story");
        std::size_t spaces{};
        for (const auto& object : world.snapshot()->production()->planets[1].objects)
            if (object.kind == gc::ProductionKind::structure && object.domain == gc::ProductionDomain::space) ++spaces;
        expect(spaces == 0, "no space structure is left after the retreat return");
        const auto hash = take(world.step(executor)).state_hash.get();
        if (reference.empty()) reference = {hash}; else expect(reference == std::vector<std::string>{hash}, "the retreat clear with a fallen yard is equal on 1/2/4/8 workers");
    }
}
// WGP-98 / WAR-43a: a starbase shot down in a space battle is one campaign death of the station's type for its owner, credited to the
// final-blow player. A station that stands, is only reduced, or is given up by its own side scores nothing.
void destroyed_station_scored() {
    using eawr::testing::result_diagnostic::take;
    namespace campaign = eawr::campaign;
    struct Row { const char* label; std::uint32_t level; gc::PlayerId blow; bool scored; };
    const Row rows[] = {
        {"a station the enemy destroyed is scored", 0, 1, true},
        {"a reduced station is not", 1, 1, false},
        {"a station that went without a final blow is not", 0, 0, false},
        {"a station its own side blew up is not", 0, 2, false},
    };
    for (const auto& row : rows) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto s = setup(); s.planets[1].owner = 2; s.control->planets[1].starbase = {2, 2};
            s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
            for (const auto& player : s.players) {
                s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
                s.fiscal->players.push_back({player.player_id, true, f(1)});
            }
            for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
            enable_production(s);
            s.production->planets[1].space_level = 2;
            s.production->planets[1].starbase_owner = 2; s.production->planets[1].starbase_type = 3;
            auto world = take(gc::GalacticSession::create(s));
            campaign::ConflictRecord conflict; conflict.id = 5; conflict.planet = 2; conflict.invader = 1; conflict.defender = 2;
            conflict.layer = campaign::BattleLayer::space; conflict.station = 70; conflict.station_owner = 2; conflict.station_level = 2;
            campaign::BattleResult result; result.conflict = conflict.id; result.winner = 1;
            // The stand-in never survives the battle's own teardown, so its disposition says nothing about its fate.
            result.forces = {{conflict.station, campaign::ForceDisposition::destroy_after_tactical, row.blow}};
            const auto returned = campaign::build_control_battle_return(
                conflict, result, campaign::resolve_conflict_parties(nullptr, {.admitted = &conflict}), row.level, false);
            expect(bool(world.apply_control_battle(returned)), "the space return applies");
            const auto& deaths = world.score_ledger().deaths;
            expect(row.scored ? deaths.size() == 1 && deaths.contains({2, 1, 3}) && deaths.at({2, 1, 3}) == 1 : deaths.empty(), row.label);
            expect(bool(world.apply_control_battle(returned)) && world.score_ledger().deaths.size() == (row.scored ? 1U : 0U)
                && (!row.scored || world.score_ledger().deaths.at({2, 1, 3}) == 1), "the same loss is never scored twice");
            auto restored = take(gc::GalacticSession::create(s));
            take(restored.load_checkpoint_state(take(world.save_checkpoint_state())));
            expect(restored.score_ledger() == world.score_ledger(), "the station's death restores with the campaign");
            const std::vector<std::string> hashes{take(world.step(executor)).state_hash.get()};
            if (reference.empty()) reference = hashes; else expect(hashes == reference, "a scored station is equal on 1/2/4/8 workers");
        }
    }
}
// #12776: an automatic battle (two computer players always fight one) that the attacker loses and leaves: a base that the solver did
// not change, or only lowered (WAR-44), stays on the galaxy map with its owner, a third party's included.
void auto_resolve_attacker_retreat_keeps_base() {
    using eawr::testing::result_diagnostic::take;
    namespace campaign = eawr::campaign;
    struct Case { const char* label; gc::PlayerId holder; bool lowered; };
    const Case cases[] = {{"the defender's base, unchanged", 2, false}, {"the defender's base, lowered", 2, true},
        {"a third party's base, unchanged", 3, false}, {"a third party's base, lowered", 3, true}};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (const auto& row : cases) {
            auto s = setup(); s.planets[1].owner = 2;
            s.control->planets[1].starbase = {row.holder, 3};
            auto world = take(gc::GalacticSession::create(s));
            campaign::ConflictRecord conflict; conflict.id = 5; conflict.planet = 2; conflict.invader = 1; conflict.defender = 2;
            conflict.layer = campaign::BattleLayer::space; conflict.station_owner = row.holder; conflict.station_level = 3;
            campaign::AutoResolveRoster roster; roster.planet.id = 2; roster.planet.base_type = "Base_3";
            roster.planet.owner = campaign::station_side(conflict);
            campaign::AutoResolveRoundOutcome outcome; outcome.winner = 2; outcome.retreating_player = 1;
            campaign::AutoResolveAllocation base; base.id = 2; base.owner = roster.planet.owner;
            base.base_changed = row.lowered; base.retained_base_type = row.lowered ? "Base_2" : "Base_3";
            outcome.allocations.push_back(base);
            campaign::AutoResolveOutcomeInputs inputs; inputs.planet_type = "Planet";
            inputs.base_level = [](const auto type) { return eawr::core::Result<std::uint32_t>::success(type == "Base_2" ? 2U : 3U); };
            const auto application = take(campaign::plan_auto_resolve_outcome(conflict, roster, outcome, inputs));
            expect(application.result.retreat_player == std::optional<gc::PlayerId>{1}, std::string("the attacker retreats: ") + row.label);
            expect(bool(campaign::apply_auto_resolve_control_return(world, application)), std::string("the return applies: ") + row.label);
            expect(world.snapshot()->control()->planets[1].starbase == gc::ControlBase{row.holder, row.lowered ? 2U : 3U},
                std::string("the station stays on the galaxy map: ") + row.label);
            hashes.push_back(take(world.step(executor)).state_hash.get());
        }
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "the automatic retreat return is equal on 1/2/4/8 workers");
    }
}
// #10023 / WGM-58: the retreating owner of a standing starbase takes it and the planet's space special structures, at any
// station level, through its fleet at the planet; with no live fleet (only the station, or a fleet lost in the battle) the
// yards stay and the base follows what the battle returned. An attacker's retreat, a return with no retreat and a defender who does not own the base keep them. The
// return is built as both tactical return sites build it, applied to a saved and reloaded galaxy and to the original.
void retreat_living_station() {
    using eawr::testing::result_diagnostic::take;
    namespace campaign = eawr::campaign;
    enum class Case { defender, attacker, no_retreat, allied_base, station_only, fleet_lost };
    for (const auto which : {Case::defender, Case::attacker, Case::no_retreat, Case::allied_base, Case::station_only, Case::fleet_lost}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto s = setup(); s.planets[1].owner = 2;
            const gc::PlayerId holder = which == Case::allied_base ? 3 : 2;
            s.control->planets[1].ground_base = {2, 1}; s.control->planets[1].starbase = {holder, 3};
            s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
            for (const auto& player : s.players) {
                s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
                s.fiscal->players.push_back({player.player_id, true, f(1)});
            }
            for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
            enable_production(s);
            s.production->planets[1].objects = {{40, 3, 2, f(20), gc::ProductionDomain::ground, gc::ProductionKind::structure},
                {41, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure},
                {42, 3, 2, f(30), gc::ProductionDomain::space, gc::ProductionKind::structure}};
            s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, f(1), 0}},
                {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
                {{20, 1, 1, 1, 10, false, false}, {21, 2, 1, 1, 10, false, false}, {22, 1, 2, 3, 11, false, false},
                 {40, 3, 2, 2, 2, false, false}, {41, 3, 2, 2, 2, false, false}, {42, 3, 2, 2, 2, false, false}}};
            const auto add_fleet = [&](const gc::FleetId id, const gc::PlayerId owner, const eawr::sim::EntityId member) {
                s.fleets.push_back({id, owner, 2, {{member, 1}}});
                auto& objects = s.census->objects;
                const auto at = std::find_if(objects.begin(), objects.end(), [&](const auto& row) { return row.id > member; });
                objects.insert(at, {member, 1, owner, 2, id, false, false});
            };
            if (which != Case::station_only) add_fleet(12, 2, 23);
            if (which == Case::attacker) add_fleet(13, 1, 24);
            qualify_census_roles(*s.census);
            auto world = take(gc::GalacticSession::create(s));
            auto reloaded = take(gc::GalacticSession::create(s));
            take(reloaded.load_checkpoint_state(take(world.save_checkpoint_state())));

            campaign::ConflictRecord conflict; conflict.id = 5; conflict.planet = 2; conflict.invader = 1; conflict.defender = 2;
            conflict.layer = campaign::BattleLayer::space; conflict.station_owner = holder;
            campaign::BattleResult result; result.conflict = conflict.id; result.winner = 1;
            if (which == Case::attacker) { result.winner = 2; result.retreat_player = 1; }
            else if (which != Case::no_retreat) result.retreat_player = 2;
            // The retreat destroys the station of a side with no fleet (WR-52), so that battle returns level 0.
            const bool fleetless = which == Case::station_only || which == Case::fleet_lost;
            const std::vector<eawr::sim::EntityId> lost = which == Case::fleet_lost ? std::vector<eawr::sim::EntityId>{23}
                : std::vector<eawr::sim::EntityId>{};
            const bool fleet = campaign::holds_live_fleet(*world.snapshot(), conflict.planet, result.retreat_player, lost, {});
            expect(fleet == (which == Case::defender || which == Case::attacker || which == Case::allied_base),
                "only a surviving fleet of the retreating player at the planet counts");
            const auto returned = campaign::build_control_battle_return(
                conflict, result, campaign::resolve_conflict_parties(nullptr, {.admitted = &conflict}), fleetless ? 0 : 3, fleet);
            const bool leaves = which == Case::defender;
            const bool base_gone = leaves || fleetless;
            std::vector<std::string> hashes;
            for (auto* game : {&world, &reloaded}) {
                expect(bool(game->apply_control_battle(returned)), "the retreat return applies");
                const auto& presence = game->snapshot()->control()->planets[1];
                expect(presence.starbase.level == (base_gone ? 0U : 3U), base_gone
                    ? "the retreating owner's starbase is removed" : "a base whose owner does not leave stays");
                expect(presence.ground_base.level == 1, "a space retreat leaves the ground base");
                std::size_t yards{}, ground{};
                for (const auto& object : game->snapshot()->production()->planets[1].objects) {
                    if (object.domain == gc::ProductionDomain::space) ++yards;
                    else ++ground;
                }
                expect(yards == (leaves ? 0U : 2U) && ground == 1, "only the leaving base takes the space special structures");
                hashes.push_back(take(game->step(executor)).state_hash.get());
                auto again = take(gc::GalacticSession::create(s));
                take(again.load_checkpoint_state(take(game->save_checkpoint_state())));
                expect(take(again.step(executor)).state_hash.get() == take(game->step(executor)).state_hash.get(),
                    "a save after the retreat return continues equal");
            }
            expect(hashes[0] == hashes[1], "a galaxy saved and reloaded before the return ends equal");
            if (reference.empty()) reference = hashes; else expect(reference == hashes, "the retreat return is equal on 1/2/4/8 workers");
        }
    }
}
// WGM-70 / GFS-07: political categories follow the real production roster on
// the next admitted control service, including after restoring saved work.
void live_special_lifecycle() {
    using eawr::testing::result_diagnostic::take;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto s = setup();
        s.control->planets[0].ground_base = {};
        s.control->planets[0].starbase = {1, 1};
        s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
        for (const auto& player : s.players) {
            s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
            s.fiscal->players.push_back({player.player_id, true, f(1)});
        }
        for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
        enable_production(s);
        gc::ProductionOffer structure; structure.type = 3; structure.kind = gc::ProductionKind::structure;
        structure.domain = gc::ProductionDomain::ground; structure.price = structure.authored_price = f(3);
        structure.seconds = Fixed::from_ratio(1, 10).value();
        structure.affiliated = true; structure.direct_build_allowed = true;
        s.production->planets[0].offers = {structure};
        s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, {}, 0}},
            {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
            {{20, 1, 1, 1, 10, false, false}, {21, 2, 1, 1, 10, false, false}, {22, 1, 2, 3, 11, false, false}}};
        qualify_census_roles(*s.census);
        auto game = take(gc::GalacticSession::create(s));
        std::uint64_t sequence{};
        const auto command = [&](gc::CommandPayload payload) {
            return gc::GameCommand{{game.completed_tick(), gc::SeatId{1}, ++sequence}, std::move(payload)};
        };
        const auto target = [](const auto& session) {
            return session.snapshot()->control()->state[0].target;
        };
        const auto buy = gc::ProductionCommand{1, 3, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0};
        std::vector<std::string> hashes;
        take(game.submit(command(buy)));
        for (int i = 0; i < 12 && target(game) != f(2); ++i)
            hashes.push_back(take(game.step(executor)).state_hash.get());
        expect(game.snapshot()->production()->planets[0].objects.size() == 1 && target(game) == f(2),
            "ordinary production adds its nonzero special control on admitted planet service");
        const auto saved = take(game.save_checkpoint_state());
        auto restored = take(gc::GalacticSession::create(s));
        take(restored.load_checkpoint_state(saved));
        expect(take(restored.save_checkpoint_state()) == saved,
            "live special control restores through existing production and type records");
        const auto paired_step = [&] {
            const auto hash = take(game.step(executor)).state_hash.get();
            hashes.push_back(hash);
            expect(take(restored.step(executor)).state_hash.get() == hash,
                "special control lifecycle continues identically after restore");
        };
        const auto paired_command = [&](gc::CommandPayload payload) {
            const auto ordered = command(std::move(payload));
            take(game.submit(ordered)); take(restored.submit(ordered));
        };
        const auto id = game.snapshot()->production()->planets[0].objects.front().id;
        paired_command(gc::SellObject{1, id});
        for (int i = 0; i < 12 && target(game) != f(1); ++i) paired_step();
        expect(game.snapshot()->production()->planets[0].objects.empty() && target(game) == f(1),
            "selling the source removes its political contribution");
        paired_command(buy);
        for (int i = 0; i < 12 && target(game) != f(2); ++i) paired_step();
        expect(game.snapshot()->production()->planets[0].objects.size() == 1 && target(game) == f(2),
            "a later completed source contributes again after sale and restore");
        const std::array<eawr::sim::EntityId, 1> destroyed{
            game.snapshot()->production()->planets[0].objects.front().id};
        take(game.apply_battle_losses(destroyed, {}));
        take(restored.apply_battle_losses(destroyed, {}));
        for (int i = 0; i < 12 && target(game) != f(1); ++i) paired_step();
        expect(game.snapshot()->production()->planets[0].objects.empty() && target(game) == f(1),
            "removing a destroyed source removes its political contribution");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "live special categories are equal on 1/2/4/8 workers");
    }
}
// WGS-93 / WGM-188: a ground special that completes, sells or dies refreshes the planet's ground base level
// from its live special count (capped at 5); production offers follow the level.
void ground_structure_base_level() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto s = setup(); s.control->planets[0].ground_base = {}; // a freshly captured planet: capture zeroed the base
        s.control->planets[0].starbase = {1, 1}; // the station keeps the owner's political presence and production enabled
        s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
        for (const auto& player : s.players) {
            s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
            s.fiscal->players.push_back({player.player_id, true, f(1)});
        }
        for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
        enable_production(s);
        auto& producer = s.production->planets[0];
        producer.ground_slots = 6;
        gc::ProductionOffer company; company.type = 2; company.domain = gc::ProductionDomain::ground;
        company.price = company.authored_price = f(3); company.seconds = f(1000); company.required_ground_level = 1;
        company.affiliated = true; company.direct_build_allowed = true;
        auto structure = company; structure.type = 3; structure.kind = gc::ProductionKind::structure;
        structure.required_ground_level = 0; structure.seconds = Fixed::from_ratio(1, 10).value();
        producer.offers = {company, structure};
        s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, {}, 0}},
            {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
            {{20, 1, 1, 1, 10, false, false}, {21, 2, 1, 1, 10, false, false}, {22, 1, 2, 3, 11, false, false}}};
        qualify_census_roles(*s.census);
        auto world = eawr::testing::result_diagnostic::take(gc::GalacticSession::create(s));
        std::cout << "ground-base-level workers=" << workers << " created" << std::endl;
        std::uint64_t sequence = 0;
        const auto order = [&](gc::CommandPayload payload) {
            expect(bool(world.submit({{world.completed_tick(), gc::SeatId{1}, ++sequence}, std::move(payload)})), "ground level command submits");
        };
        const auto buy = [&](gc::TypeId type) {
            order(gc::ProductionCommand{1, type, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0});
        };
        const auto run = [&](std::vector<std::string>& hashes) { std::cout << "ground-base-level step " << world.completed_tick() << std::endl; hashes.push_back(eawr::testing::result_diagnostic::take(world.step(executor)).state_hash.get());
            for (const auto& event : world.snapshot()->events()) std::cout << "  event kind=" << static_cast<int>(event.kind)
                << " reason=" << static_cast<int>(event.reason) << " value=" << event.value << std::endl; };
        const auto level = [&] {
            const auto snapshot = world.snapshot();
            expect(snapshot->production()->planets[0].ground_level == static_cast<std::int64_t>(snapshot->control()->planets[0].ground_base.level),
                "production row and control row agree on the ground base level");
            return snapshot->control()->planets[0].ground_base;
        };
        const auto first_object = [&]() -> eawr::sim::EntityId {
            const auto& objects = world.snapshot()->production()->planets[0].objects;
            return objects.empty() ? eawr::sim::EntityId{} : objects.front().id;
        };
        const auto rejected = [&](gc::ProductionAdmission why) {
            const auto events = world.snapshot()->events();
            return std::any_of(events.begin(), events.end(), [&](const auto& event) {
                return event.kind == gc::GalacticEventKind::command_rejected && event.value == static_cast<std::uint64_t>(why);
            });
        };
        std::vector<std::string> hashes;
        expect(level() == gc::ControlBase{}, "captured planet starts at ground level 0");
        buy(2); run(hashes);
        expect(rejected(gc::ProductionAdmission::prerequisites) && world.snapshot()->production()->planets[0].queues[0].empty(),
            "level 0 does not offer a company that needs ground base level 1");
        buy(3);
        for (int i = 0; i < 12 && world.snapshot()->production()->planets[0].objects.empty(); ++i) run(hashes);
        expect(world.snapshot()->production()->planets[0].objects.size() == 1, "ground special completes");
        expect(level() == gc::ControlBase{1, 1}, "completed ground special raises the base to level 1 for the planet owner");
        buy(2); run(hashes);
        expect(!rejected(gc::ProductionAdmission::prerequisites) && world.snapshot()->production()->planets[0].queues[0].size() == 1,
            "the level-1 company is offered and queues");
        order(gc::ProductionCommand{1, 2, gc::ProductionAction::cancel_index, gc::ProductionDomain::ground, 0}); run(hashes);
        expect(world.snapshot()->production()->planets[0].queues[0].empty(), "the test company leaves the queue before the next special");
        buy(3);
        for (int i = 0; i < 12 && world.snapshot()->production()->planets[0].objects.size() < 2; ++i) run(hashes);
        expect(level() == gc::ControlBase{1, 2}, "second ground special makes level 2");
        buy(2); run(hashes);
        expect(world.snapshot()->production()->planets[0].queues[0].size() == 1, "a long company build waits in the ground queue");
        order(gc::SetGroundLayout{1, {{first_object(), 17}}}); run(hashes);
        expect(world.snapshot()->control()->planets[0].ground_layout.size() == 1, "ground special receives a marker before sale");
        order(gc::SellObject{1, first_object()}); run(hashes);
        expect(world.snapshot()->production()->planets[0].objects.size() == 1 && level() == gc::ControlBase{1, 1},
            "selling a ground special lowers the level by one");
        expect(world.snapshot()->control()->planets[0].ground_layout.empty(), "selling a ground special clears its marker");
        expect(world.snapshot()->production()->planets[0].queues[0].size() == 1, "level 1 still satisfies the queued company");
        const auto last = first_object();
        order(gc::SetGroundLayout{1, {{last, 18}}}); run(hashes);
        expect(world.snapshot()->control()->planets[0].ground_layout.size() == 1, "remaining ground special receives a marker");
        const std::array<eawr::sim::EntityId, 1> destroyed{last};
        expect(bool(world.apply_battle_losses(destroyed, {})), "a destroyed ground special applies");
        expect(world.snapshot()->control()->planets[0].ground_layout.empty(), "destroying a ground special clears its marker");
        expect(world.snapshot()->production()->planets[0].objects.empty() && level() == gc::ControlBase{},
            "losing the last ground special returns the base to level 0");
        run(hashes);
        expect(world.snapshot()->production()->planets[0].queues[0].empty(), "the queued company is cancelled once its level requirement is lost");
        buy(2); run(hashes);
        expect(rejected(gc::ProductionAdmission::prerequisites), "level 0 again withholds the company");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "ground base level changes are equal on 1/2/4/8 workers");
    }
    {
        // The count rule stops at 5, as start placement does.
        auto s = setup(); s.control->planets[0].ground_base = {1, 5};
        s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
        for (const auto& player : s.players) {
            s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
            s.fiscal->players.push_back({player.player_id, true, f(1)});
        }
        for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
        enable_production(s);
        auto& producer = s.production->planets[0];
        producer.ground_slots = 6;
        gc::ProductionOffer structure; structure.type = 3; structure.domain = gc::ProductionDomain::ground;
        structure.kind = gc::ProductionKind::structure; structure.price = structure.authored_price = f(3); structure.seconds = Fixed::from_ratio(1, 10).value();
        structure.affiliated = true; structure.direct_build_allowed = true;
        producer.offers = {structure};
        s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, {}, 0}},
            {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
            {{20, 1, 1, 1, 10, false, false}, {21, 2, 1, 1, 10, false, false}, {22, 1, 2, 3, 11, false, false}}};
        for (eawr::sim::EntityId id = 50; id < 55; ++id) {
            producer.objects.push_back({id, 3, 1, f(3), gc::ProductionDomain::ground, gc::ProductionKind::structure});
            s.census->objects.push_back({id, 3, 1, 1, 1, false, false});
        }
        qualify_census_roles(*s.census);
        auto world = eawr::testing::result_diagnostic::take(gc::GalacticSession::create(s));
        expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::ProductionCommand{1, 3, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0}})),
            "sixth special submits");
        eawr::platform::ThreadWorkerAdapter executor(1);
        for (int i = 0; i < 12 && world.snapshot()->production()->planets[0].objects.size() < 6; ++i) (void)eawr::testing::result_diagnostic::take(world.step(executor));
        expect(world.snapshot()->production()->planets[0].objects.size() == 6
            && world.snapshot()->control()->planets[0].ground_base == gc::ControlBase{1, 5}
            && world.snapshot()->production()->planets[0].ground_level == 5, "the level caps at 5");
    }
}
// WGM-188: a hostile uncontested landing clears the ground specials of an allied base owner; the base level follows.
void hostile_landing_refreshes_ground_base_level() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto s = setup(); s.fleets[0].orbit = 2; // planet 2 is owned by player 3, hostile to the invader (player 1)
        for (auto& relation : s.control->relations)
            if ((relation.player == 1 && relation.other == 2) || (relation.player == 2 && relation.other == 1)) relation.allied = true;
        s.control->planets[1].ground_base = {2, 2}; // an allied player's base with two live ground specials
        // An explicit political state keeps the planet with its hostile owner at the landing: the tick-zero derivation would
        // hand it to the allied base owner first.
        for (const auto& planet : s.planets) s.control->state.push_back(state(planet.id, planet.owner, 1));
        s.movement->types[1].transport = true;
        s.movement->contents = {{21, {{30, 1}}}}; // the hostile landing needs a company the transport can land
        s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
        for (const auto& player : s.players) {
            s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
            s.fiscal->players.push_back({player.player_id, true, f(1)});
        }
        for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
        enable_production(s);
        auto& producer = s.production->planets[1];
        producer.ground_level = 2;
        producer.objects = {{40, 3, 2, f(20), gc::ProductionDomain::ground, gc::ProductionKind::structure},
            {41, 3, 2, f(20), gc::ProductionDomain::ground, gc::ProductionKind::structure},
            {42, 1, 1, f(10), gc::ProductionDomain::ground, gc::ProductionKind::unit}};
        s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, f(1), 0}},
            {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
            {{20, 1, 1, 2, 10, false, false}, {21, 2, 1, 2, 10, false, false}, {22, 1, 2, 3, 11, false, false},
             {30, 1, 1, 2, 21, false, false}, {40, 3, 2, 2, 2, false, false}, {41, 3, 2, 2, 2, false, false}, {42, 1, 1, 2, 2, false, false}}};
        qualify_census_roles(*s.census);
        auto world = eawr::testing::result_diagnostic::take(gc::GalacticSession::create(s));
        expect(world.snapshot()->control()->planets[1].ground_base == gc::ControlBase{2, 2}, "the allied base starts at level 2");
        expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}})), "hostile uncontested landing submits");
        const auto stepped = eawr::testing::result_diagnostic::take(world.step(executor));
        for (const auto& event : world.snapshot()->events()) std::cout << "  hostile-landing event kind=" << static_cast<int>(event.kind)
            << " reason=" << static_cast<int>(event.reason) << " value=" << event.value << std::endl;
        { const auto probe = world.snapshot(); std::cout << "  hostile-landing state objects=" << probe->production()->planets[1].objects.size()
            << " base_owner=" << probe->control()->planets[1].ground_base.owner << " base_level=" << probe->control()->planets[1].ground_base.level
            << " row_level=" << probe->production()->planets[1].ground_level << " landed=" << probe->control()->planets[1].landed.size() << std::endl; }
        const auto snapshot = world.snapshot();
        expect(snapshot->production()->planets[1].objects == std::vector<gc::ProductionObject>{producer.objects[2]},
            "the landing cleared both ground specials and kept the unit");
        expect(snapshot->control()->planets[1].ground_base == gc::ControlBase{}
            && snapshot->production()->planets[1].ground_level == 0,
            "clearing the ground specials returns the ground base level to 0 on the control and production rows");
        std::vector<std::string> hashes{stepped.state_hash.get()};
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "hostile landing level refresh is equal on 1/2/4/8 workers");
    }
}
void first_capture_rewards() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto s = setup(); s.rules.fiscal_cycle_frames = 1000;
        s.fleets[0].orbit = 2; s.fleets[1].owner = 1; s.fleets[1].members = {{22, 2}};
        s.control->planets[2].type = s.control->planets[1].type;
        s.player_economy = gc::PlayerEconomySetup{{{1, f(10), f(400), 0, 5}, {2, {}, f(400), 0, 5}, {3, {}, f(400), 0, 5}}};
        s.fiscal = gc::FiscalSetup{f(400), {{1, true, f(2)}, {2, true, f(1)}, {3, false, f(1)}}, {{1, {}}, {2, {}}, {3, {}}}};
        auto world = gc::GalacticSession::create(s).value();
        std::size_t conquests = 0, windfalls = 0;
        world.set_control_effects_handler([&](const auto effects, const auto) {
            for (const auto& effect : effects) if (effect.owner_changed) ++conquests;
            expect(windfalls == 0, "WGM-75 conquest listeners precede first-capture award");
            return eawr::core::Result<void>::success();
        });
        world.set_credit_notification_handler([&](const auto& notice) {
            ++windfalls;
            expect(conquests == 2 && notice.kind == gc::GalacticSession::CreditNotification::Kind::windfall
                && notice.player == 1 && notice.credits == f(510) && notice.amount == f(500),
                "WGM-76 authored reward uses difficulty adjustment and delivers the actual AI windfall");
            return eawr::core::Result<void>::success();
        });
        expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}}))
            && bool(world.submit({{0, gc::SeatId{1}, 2}, gc::LandFleet{11, 3}})), "same-type captures submit");
        const auto captured = world.step(executor).value();
        expect(windfalls == 1 && captured.snapshot->player_economy()->players[0].credits == f(510),
            "one reward is paid for two simultaneously captured planets of the same type");
        std::vector<std::string> hashes{captured.state_hash.get()};
        const auto identities = cp::game_identities(s);
        auto game = eawr::campaign::GameSession::from_replay(world.record()).value();
        (void)game.step(executor).value();
        auto restored = cp::load_game_checkpoint(cp::save_game_checkpoint(game, identities).value(), identities, {}, executor).value();
        world.set_control_effects_handler({});
        for (int i = 0; i < 3; ++i) {
            const auto tick = world.step(executor).value(); hashes.push_back(tick.state_hash.get());
            (void)restored.session.step(executor).value();
            expect(restored.session.galaxy().state_sha256() == tick.state_hash.get(),
                "saved first-capture history prevents reward replay after load");
        }
        expect(windfalls == 1, "control continuation does not pay again");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "reward balances/history equal on 1/2/4/8 workers");
    }
}
void signed_capture_rewards() {
    struct Case { std::int64_t reward; std::int64_t credits; std::int64_t multiplier; std::int64_t expected; std::int64_t delta; const char* label; };
    // RGC-202: the account floors at 0, a negative amount skips the positive-only multiplier, the add never skips.
    const std::vector<Case> cases{
        {-100, 300, 1, 200, -100, "RGC-202 reward -100 on balance 300"},
        {-800, 300, 1, 0, -300, "RGC-202 reward -800 on balance 300 floors at zero"},
        {-800, 300, 2, 0, -300, "RGC-202 AI difficulty multiplier never scales a debit"},
        {-100, 300, 2, 200, -100, "RGC-202 reward -100 with multiplier 2 stays -100"},
        {-800, 0, 1, 0, 0, "RGC-202 reward -800 on balance 0 changes nothing but is still paid out"},
        {-1, 300, 1, 299, -1, "RGC-202 reward -1 removes one credit"},
        {0, 300, 1, 300, 0, "RGC-200 absent or zero reward"},
    };
    for (const auto& test : cases) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto s = setup(); s.rules.fiscal_cycle_frames = 1000;
            s.fleets[0].orbit = 2; s.fleets[1].owner = 1; s.fleets[1].members = {{22, 2}};
            s.control->planets[2].type = s.control->planets[1].type;
            for (const auto planet : {1U, 2U}) s.control->planets[planet].capture_reward = f(test.reward);
            s.player_economy = gc::PlayerEconomySetup{{{1, f(test.credits), f(400), 0, 5}, {2, {}, f(400), 0, 5}, {3, {}, f(400), 0, 5}}};
            s.fiscal = gc::FiscalSetup{f(400), {{1, true, f(test.multiplier)}, {2, true, f(1)}, {3, false, f(1)}}, {{1, {}}, {2, {}}, {3, {}}}};
            auto created = gc::GalacticSession::create(s);
            expect(bool(created), std::string("RGC-200 negative reward is accepted by create: ") + test.label);
            if (!created) return;
            auto world = std::move(created).value();
            std::size_t windfalls = 0; Fixed delta{}, credits{};
            world.set_credit_notification_handler([&](const auto& notice) {
                ++windfalls; delta = notice.amount; credits = notice.credits;
                return eawr::core::Result<void>::success();
            });
            expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}}))
                && bool(world.submit({{0, gc::SeatId{1}, 2}, gc::LandFleet{11, 3}})), "same-type signed captures submit");
            const auto captured = world.step(executor).value();
            expect(windfalls == 1, std::string("RGC-201 one history entry is consumed and paid once: ") + test.label);
            expect(delta == f(test.delta) && credits == f(test.expected)
                && captured.snapshot->player_economy()->players[0].credits == f(test.expected), test.label);
            std::vector<std::string> hashes{captured.state_hash.get()};
            // Checkpoint restore accepts the signed reward and the consumed history stops a second payout.
            const auto identities = cp::game_identities(s);
            auto game = eawr::campaign::GameSession::from_replay(world.record()).value();
            (void)game.step(executor).value();
            auto restored = cp::load_game_checkpoint(cp::save_game_checkpoint(game, identities).value(), identities, {}, executor).value();
            for (int i = 0; i < 2; ++i) {
                const auto tick = world.step(executor).value(); hashes.push_back(tick.state_hash.get());
                (void)restored.session.step(executor).value();
                expect(restored.session.galaxy().state_sha256() == tick.state_hash.get(),
                    std::string("RGC-200/201 restored signed reward state matches live: ") + test.label);
            }
            expect(windfalls == 1, "RGC-201 later ticks never pay the consumed type again");
            if (reference.empty()) reference = hashes; else expect(hashes == reference, "signed reward balances/history equal on 1/2/4/8 workers");
        }
    }
}
void native_capture_notices() {
    namespace st = gc::story;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto s = setup(); s.rules.fiscal_cycle_frames = 1000; s.fleets[0].orbit = 2;
        s.fleets[1].owner = 1; s.fleets[1].members = {{22, 2}};
        s.control->planets[2].type = s.control->planets[1].type;
        s.planets[0].owner = 3; s.control->planets[0].ground_base = {};
        s.fleets.push_back({12, 1, 1, {{23, 2}}});
        s.player_economy = gc::PlayerEconomySetup{{{1, f(10), f(1000), 0, 5}, {2, {}, f(1000), 0, 5}, {3, {}, f(1000), 0, 5}}};
        auto game = eawr::campaign::GameSession::create(s).value();
        game.set_story_identities({{2, "ModMoon"}, {3, "ModTwin"}}, {{1, "ModFaction"}});
        std::vector<std::string> delivered;
        game.set_story_notice_handler([&](const auto& notice) {
            expect(!notice.player, "WGM-192 conquest broadcasts without a winner filter");
            delivered.emplace_back(st::event_name(notice.payload));
            return eawr::core::Result<void>::success();
        });
        bool observer_called = false;
        game.set_control_effects_handler([&](const auto, const auto) {
            observer_called = true;
            expect(delivered == std::vector<std::string>{"STORY_CONQUER", "STORY_CONQUER_COUNT", "STORY_CONQUER", "STORY_CONQUER_COUNT"},
                "native conquer/count delivery composes with the external pre-reward observer");
            return eawr::core::Result<void>::success();
        });
        game.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}}).value();
        game.submit({{0, gc::SeatId{1}, 2}, gc::LandFleet{11, 3}}).value();
        const auto tick = game.step(executor).value();
        expect(observer_called && tick.story_notices.size() == 4 && tick.galaxy->player_economy()->players[0].credits == f(260),
            "each ownership callback publishes two notices, independently of one per-type reward");
        const auto& conquest = std::get<st::ConquestNotice>(tick.story_notices[0].payload);
        const auto& count = std::get<st::ConquestCountNotice>(tick.story_notices[1].payload);
        expect(conquest.planet == "ModMoon" && conquest.object == 2 && count.object == 2 && count.planet == conquest.planet,
            "authored planet name and original object identity survive both notice families");
        expect(tick.observer_story_notices(1).size() == 4 && tick.observer_story_notices(2).empty()
            && tick.observer_story_notices(0).empty(), "observer publication reveals ownership notices only to the involved owner");
        const auto identities = cp::game_identities(s);
        std::size_t restored_callbacks = 0;
        cp::GameLoadOptions options; options.script_requirement = eawr::campaign::ScriptRequirement::none;
        options.configure_session = [&](auto& restored_game) {
            restored_game.set_story_notice_handler([&](const auto&) {
                ++restored_callbacks; return eawr::core::Result<void>::success();
            });
            return eawr::core::Result<void>::success();
        };
        auto restored = cp::load_game_checkpoint(cp::save_game_checkpoint(game, identities).value(), identities, options, executor).value();
        expect(restored_callbacks == 0, "restore installer never receives historical conquest/count callbacks");
        game.set_control_effects_handler({});
        const auto next = game.step(executor).value();
        const auto resumed = restored.session.step(executor).value();
        expect(next.story_notices.empty() && resumed.story_notices.empty() && resumed.state_hash.get() == next.state_hash.get(),
            "fresh checkpoint continuation does not republish past conquest notices");
        for (auto* session : {&game, &restored.session})
            session->submit({{2, gc::SeatId{1}, 3}, gc::LandFleet{12, 1}}).value();
        const auto future = game.step(executor).value();
        const auto restored_future = restored.session.step(executor).value();
        expect(restored_callbacks == 2 && restored_future.story_notices.size() == 2
            && restored_future.state_hash.get() == future.state_hash.get(),
            "restored shared sink receives the next new conquest and count exactly once");
        const std::vector<std::string> hashes{tick.state_hash.get(), next.state_hash.get(), future.state_hash.get()};
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "notice publication preserves 1/2/4/8 worker hashes");
    }
}
// WST-42 ENABLE_INVASION: while the story disables invasion of a planet, a human's own landing order there is refused unless
// the planet is that player's; an AI's order and the invasion a reward or a script orders aren't. The flag is saved.
void story_disabled_invasion() {
    using Reason = gc::GalacticRejectReason;
    struct Case { const char* name; gc::PlayerId owner; bool disabled, ai, units, lands; };
    const Case cases[] = {
        {"a fleet, invasion disabled", 3, true, false, false, false},
        {"one unit, invasion disabled", 3, true, false, true, false},
        {"a fleet, invasion enabled", 3, false, false, false, true},
        {"one unit, invasion enabled", 3, false, false, true, true},
        {"a fleet on the player's own planet", 1, true, false, false, true},
        {"one unit on the player's own planet", 1, true, false, true, true},
        {"the AI's fleet, invasion disabled", 3, true, true, false, true},
    };
    for (const auto& item : cases) {
        const std::string label = std::string("ENABLE_INVASION, ") + item.name + ": ";
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto s = setup();
            s.fleets[0].orbit = 2; s.fleets[0].members = {{21, 2}, {31, 2}};
            if (item.ai) { s.fleets[0].orbit = 1; s.fleets[1].orbit = 2; s.fleets[1].members = {{22, 2}}; }
            s.planets[1].owner = item.owner; s.control->planets[1].ground_base = {};
            if (item.owner == 1) s.control->planets[1].ground_base = {1, 1}; // the first tick gives a planet to the owner of its base
            gc::ObserverSetup o; o.human_observers = {1}; o.solo_reference_human = 1; o.reveal_delay_seconds = f(1); o.automatic_reveal_range = f(1);
            o.players = {{1, false, false, 0, 0, {}}, {2, false, false, 0, 0, {}}, {3, false, false, 0, 0, {}}};
            for (const auto& p : s.planets) {
                o.planets.push_back({p.id, p.owner, p.owner, 0, 0, 0, 0, false, false, false, false, {}});
                o.planets.back().current_owner = o.planets.back().current_controller = p.owner;
            }
            o.types = {{1, false, false, false}, {2, false, false, false}, {3, false, false, false}};
            for (const auto& player : s.players) for (const auto& p : s.planets) o.records.push_back({player.player_id, p.id, false, 0, 0, 0, {}});
            s.observer = std::move(o);
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = gc::GalacticSession::create(s).value();
            const auto access = [&] { return world.snapshot()->planet_access()->planets[1]; };
            const auto generation = world.snapshot()->planet_access()->generation;
            const auto before = world.state_sha256();
            if (item.disabled) {
                expect(world.set_planet_invasion(2, false).value() && !world.set_planet_invasion(2, false).value() && access().invasion_disabled
                    && world.state_sha256() != before, label + "the flag is set once and is part of the state");
                expect(world.set_planet_access(2, true, true).value() && access().invasion_disabled && world.set_planet_access(2, false, {}).value()
                    && access().invasion_disabled, label + "the planet's access restriction and the flag do not touch each other");
            }
            expect(!world.set_planet_invasion(99, false), label + "an unknown planet is refused");
            if (!item.disabled) expect(world.snapshot()->planet_access()->generation == generation, label + "nothing changes");
            const gc::SeatId sender{item.ai ? 2U : 1U};
            const gc::FleetId fleet = item.ai ? 11 : 10;
            if (item.disabled && !item.ai && !item.units && item.owner == 3) {
                auto requested = gc::GalacticSession::create(s).value();
                (void)requested.set_planet_invasion(2, false).value();
                requested.enable_native_invasions(true); requested.enable_conflict_requests(true);
                const std::array<eawr::sim::EntityId, 1> transport{21};
                const auto queued = requested.queue_story_invasion(1, 2, transport);
                expect(queued && queued.value(), label + "the invasion a reward or a script orders joins the queue"
                    + (queued ? std::string{} : ": " + queued.error().message));
            }
            if (item.units) world.submit({{0, sender, 1}, gc::LandUnits{2, {21}}}).value();
            else world.submit({{0, sender, 1}, gc::LandFleet{fleet, 2}}).value();
            const auto tick = world.step(executor).value();
            const bool refused = std::any_of(tick.snapshot->events().begin(), tick.snapshot->events().end(), [&](const auto& event) {
                return event.kind == gc::GalacticEventKind::command_rejected && event.producer == sender && event.reason == Reason::movement_blocked;
            });
            const auto landed = tick.snapshot->control()->planets[1].landed.size();
            expect(refused != item.lands && landed == (!item.lands ? 0U : item.units || item.ai ? 1U : 2U),
                label + (item.lands ? "the forces land" : "the order is refused and the forces stay in orbit"));
            std::vector<std::string> hashes{world.state_sha256(), world.step(executor).value().state_hash.get()};
            if (reference.empty()) reference = hashes; else expect(reference == hashes, label + "equal on 1/2/4/8 workers");
            if (!item.disabled || workers != 1) continue;
            auto game = eawr::campaign::GameSession::create(s).value();
            auto saved_access = *game.galaxy().snapshot()->planet_access(); saved_access.planets[1].invasion_disabled = true;
            std::vector<std::uint8_t> encoded; gc::detail::encode_planet_access(encoded, saved_access);
            game.restore_planet_access(encoded).value();
            const auto identities = cp::game_identities(s);
            auto restored = cp::load_game_checkpoint(cp::save_game_checkpoint(game, identities).value(), identities, {}, executor).value();
            expect(*restored.session.galaxy().snapshot()->planet_access() == saved_access
                && restored.session.state_sha256() == game.state_sha256(), label + "a save keeps the flag");
            encoded.back() = 2;
            expect(!gc::detail::decode_planet_access(encoded), label + "a flag other than 0 and 1 is refused");
        }
    }
}
// #2918: LandFleet arrivals reach the observer's live landed_transports exactly like placement commits.
void landfleet_observer_roster() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto s = setup();
        s.fleets[0].orbit = 2; s.fleets[0].members = {{21, 2}, {31, 2}};
        s.planets[1].owner = 1;
        s.control->planets[1].ground_base = {};
        gc::ObserverSetup o; o.human_observers = {1}; o.solo_reference_human = 1; o.reveal_delay_seconds = f(1); o.automatic_reveal_range = f(1);
        o.players = {{1, false, false, 0, 0, {}}, {2, false, false, 0, 0, {}}, {3, false, false, 0, 0, {}}};
        for (const auto& p : s.planets) {
            o.planets.push_back({p.id, p.owner, p.owner, 0, 0, 0, 0, false, false, false, false, {}});
            o.planets.back().current_owner = o.planets.back().current_controller = p.owner;
        }
        o.types = {{1, false, false, false}, {2, false, false, false}, {3, false, false, false}};
        for (const auto& player : s.players) for (const auto& p : s.planets) o.records.push_back({player.player_id, p.id, false, 0, 0, 0, {}});
        s.observer = std::move(o);
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto created = gc::GalacticSession::create(s);
        if (!created) throw std::runtime_error(created.error().message);
        auto world = std::move(created).value();
        const auto roster = [&](const auto& snapshot) {
            std::vector<std::pair<eawr::sim::EntityId, gc::PlayerId>> ids;
            for (const auto& row : snapshot->observer()->planets) if (row.planet == 2)
                for (const auto& t : row.landed_transports) ids.emplace_back(t.id, t.owner);
            return ids;
        };
        expect(roster(world.snapshot()).empty(), "no surface roster before landing");
        expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}})), "company landing submits");
        const auto tick = world.step(executor).value();
        const auto landed = roster(tick.snapshot);
        expect(landed == std::vector<std::pair<eawr::sim::EntityId, gc::PlayerId>>{{21, 1}, {31, 1}},
            "LandFleet arrivals append to the observer roster in member order");
        const auto& control = tick.snapshot->control()->planets[1].landed;
        expect(control.size() == 2 && control[0].id == 21 && control[1].id == 31, "observer roster matches the live surface list");
        for (const auto& row : tick.snapshot->observations()) if (row.planet == 2) {
            const bool owner = row.player == 1;
            expect(row.knowledge.ground_contents == owner && row.knowledge.ground_count == owner,
                "observer content and count gates still filter non-owner players");
        }
        if (workers == 1) reference = {tick.state_hash.get()};
        else expect(reference == std::vector<std::string>{tick.state_hash.get()}, "landing roster state hash is equal on 1/2/4/8 workers");
    }
}
// #3189: a planet that changes hands reaches the observer's planet facts and the local player's observation.
template<class T> T capture_checked(eawr::core::Result<T> result) {
    return eawr::testing::result_diagnostic::take(std::move(result));
}
void capture_build_and_ground_views() {
    namespace campaign = eawr::campaign;
    namespace tactical = eawr::sim::tactical;
    namespace hud = eawr::viewer::galactic;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (const bool automatic : {false, true}) {
            std::cout << "capture-view workers=" << workers << " automatic=" << automatic << std::endl;
            auto s = setup(); s.rules.fiscal_cycle_frames = 10000;
            s.fleets[0].orbit = 2; s.fleets[0].members = {{21, 2}};
            s.fleets[1].orbit = 2; s.fleets[1].members = {{22, 2}};
            s.planets[1].owner = 2; s.control->planets[1].ground_base = {2, 1};
            s.control->planets[1].starbase = {2, 2}; s.control->change_seconds = f(1);
            s.player_economy = gc::PlayerEconomySetup{{{1, f(1000), f(10000), 0, 5},
                {2, f(1000), f(10000), 0, 5}, {3, {}, f(10000), 0, 5}}};
            s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(10000);
            for (const auto& player : s.players) s.fiscal->players.push_back({player.player_id, false, f(1)});
            for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, {}});
            enable_production(s);
            gc::ProductionOffer offer; offer.type = 3; offer.kind = gc::ProductionKind::structure;
            offer.domain = gc::ProductionDomain::ground; offer.price = offer.authored_price = f(5);
            offer.seconds = f(10); offer.direct_build_allowed = true;
            // Renamed mod originals: initial-owner flags deliberately disagree with the capturer.
            offer.affiliated = false;
            auto enemy = offer; enemy.type = 4; enemy.affiliated = true;
            auto shared = offer; shared.type = 5;
            s.production->technology_types = {{3, 0, false, false, {1}}, {4, 0, false, false, {2}},
                {5, 0, false, false, {1, 2}}};
            s.production->planets[1].offers = {offer, enemy, shared};
            s.production->planets[1].objects = {{40, 3, 2, f(5), gc::ProductionDomain::ground, gc::ProductionKind::structure}};
            gc::ObserverSetup o; o.human_observers = {1}; o.solo_reference_human = 1;
            o.players = {{1, false, false, 0}, {2, true, false, 0}, {3, true, false, 0}};
            o.types = {{1, false, false, false}, {2, false, false, false}, {3, false, false, false}};
            for (std::size_t index = 0; index < s.planets.size(); ++index) {
                const auto& p = s.planets[index]; gc::ObserverPlanet row;
                row.planet = p.id; row.allegiance = row.target_owner = row.current_owner = row.current_controller = p.owner;
                row.ground_owner = s.control->planets[index].ground_base.owner;
                row.ground_level = s.control->planets[index].ground_base.level;
                row.space_owner = s.control->planets[index].starbase.owner;
                row.space_level = s.control->planets[index].starbase.level;
                o.planets.push_back(row);
            }
            // Already discovered before capture, with no automatic planet spy to mask the missing refresh.
            for (const auto& player : s.players) for (const auto& p : s.planets) {
                gc::ObserverRecord row; row.player = player.player_id; row.planet = p.id; row.discovered = true;
                if (row.player == p.owner) row.mask = row.player == 1 ? gc::owner_intelligence : gc::all_intelligence;
                if (row.player == 2 && p.id == 2) row.sources.push_back({2, 17, "independent-mod-source",
                    gc::bit(gc::Intelligence::major_stealth), std::numeric_limits<std::uint64_t>::max()});
                o.records.push_back(row);
            }
            s.observer = o;
            auto game = capture_checked(campaign::GameSession::create(s));
            campaign::ConflictRecord conflict; conflict.id = game.galaxy().next_entity_id();
            conflict.planet = 2; conflict.invader = 1; conflict.defender = 2; conflict.layer = campaign::BattleLayer::land;
            conflict.forces = {{21, 2, 1, 10}, {22, 2, 2, 11}};
            conflict.seats = {{{1}, 1}, {{2}, 2}};
            conflict.tactical.content_identity = s.content_identity;
            conflict.tactical.first_free_entity_id = conflict.id + 20;
            conflict.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
            for (const auto& force : conflict.forces) {
                tactical::UnitState unit; unit.entity_id = force.id; unit.type_id = force.type; unit.owner = force.owner;
                conflict.tactical.units.push_back(unit);
            }
            tactical::TacticalContent content; tactical::DurabilityProfile durability;
            durability.type_id = 2; durability.max_hull = f(100); content.durability.profiles = {durability};
            content.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
            content.victory.contenders = content.victory.controlled_players = {1, 2};
            content.victory.humans = {1}; content.victory.relevant_types = {2}; content.victory.countdown_frames = 2;
            cp::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none;
            load.content = [content](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(content); };
            // BF-5: this fixture supplies its own synthetic land child, including on restore.
            load.configure_session = [resolve = load.content](auto& target) {
                campaign::GameSession::ConflictLayerServices land;
                land.content = resolve; land.script_requirement = campaign::ScriptRequirement::none;
                return target.install_conflict_layer(campaign::BattleLayer::land, std::move(land));
            };
            capture_checked(load.configure_session(game));
            load.auto_resolve_outcomes.control = [](auto& galaxy, const auto& application) {
                gc::ControlBattleReturn returned; returned.planet = application.planet;
                returned.invader = application.invader; returned.defender = application.defender;
                returned.winner = application.result.winner; returned.land = application.land;
                returned.destroyed = application.destroyed; returned.surviving_invaders = {{21, 2, 1}};
                return galaxy.apply_control_battle(returned);
            };
            if (automatic) {
                game.set_auto_resolve_outcome_services(load.auto_resolve_outcomes);
                // Exercise the journaled solver return, as auto_resolve_outcome_tests does.
                // Restore replays that trusted input rather than generating a second outcome.
                campaign::AutoResolveOutcomeApplication a; a.planet = conflict.planet;
                a.planet_type = "RenamedModPlanet"; a.invader = 1; a.defender = 2;
                a.land = true; a.fix_land_structures = true; a.land_invaders = {21};
                a.destroyed = {22}; a.result.conflict = conflict.id; a.result.winner = 1;
                a.result.forces = {{21, campaign::ForceDisposition::survived}, {22, campaign::ForceDisposition::destroyed}};
                capture_checked(game.stage_auto_resolve_outcome(a));
            } else {
                // M3 menu admission routes land to the solver; direct staging exercises the child return itself.
                capture_checked(game.stage_battle(conflict, content, eawr::campaign::ScriptRequirement::none)); (void)capture_checked(game.step(executor));
                tactical::TacticalReplay damage; damage.setup.players = conflict.tactical.players; damage.final_tick_count = 1;
                damage.commands.push_back({{0, 1, 1}, {22}, tactical::DamagePayload{f(1000)}});
                const auto bytes = capture_checked(tactical::write_replay(damage));
                const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
                const auto start = header + damage.setup.players.size() * 24 + 4;
                game.submit({{2, {1}, 1}, gc::TacticalLayerCommand{conflict.id, bytes[start + 20],
                    {bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end()}}}).value();
            }
            bool returned{};
            std::uint64_t return_tick{}, owner_tick{}, offer_tick{};
            while (game.completed_tick() < 60) {
                const auto tick = capture_checked(game.step(executor)); hashes.push_back(tick.state_hash.get());
                if (!returned && tick.result && tick.result->winner == 1) { returned = true; return_tick = game.completed_tick(); }
                if (!returned || tick.galaxy->planets()[1].owner != 1) continue;
                if (!owner_tick) owner_tick = game.completed_tick();
                const auto offers = tick.galaxy->production_offers();
                if (std::any_of(offers.begin(), offers.end(), [](const auto& row) {
                        return row.player == 1 && row.planet == 2 && row.admission == gc::ProductionAdmission::allowed;
                    })) { offer_tick = game.completed_tick(); break; }
            }
            std::cout << "capture-view return_tick=" << return_tick << " owner_tick=" << owner_tick
                      << " offer_tick=" << offer_tick << std::endl;
            // WGEP-20: offered on the first serviced frame that owns the planet, while control is still below 1.
            expect(offer_tick && offer_tick == owner_tick, "a captured planet offers its buildings on its first owned frame");
            expect(game.galaxy().snapshot()->control()->state[1].current < f(1), "the captured planet's control is still climbing");
            expect(returned, automatic ? "automatic land victory returns" : "tactical land child victory returns");
            const auto verify = [&](const auto& snapshot) {
                const auto observations = snapshot.observations();
                const auto& observation = *std::find_if(observations.begin(), observations.end(),
                    [](const auto& row) { return row.player == 1 && row.planet == 2; });
                expect(snapshot.planets()[1].owner == 1 && observation.known_owner == 1U, "capture changes actual and observed owner");
                expect(observation.knowledge.production && observation.knowledge.ground_contents && observation.knowledge.ground_count,
                    "pre-fix symptom: new owner mask lacks production/ground contents despite owned colour after capture");
                const auto& planet = snapshot.production()->planets[1];
                expect(planet.target_owner == 1 && planet.ground_slots == 3 && planet.objects.empty(),
                    "capture clears defender structures and retains authored build slots for the invader");
                std::vector<gc::TypeId> current;
                for (const auto& row : snapshot.production_offers()) if (row.player == 1 && row.planet == 2) {
                    if (row.current) current.push_back(row.type);
                    if (row.type == 4) expect(row.admission == gc::ProductionAdmission::unavailable,
                        "previous owner's structure is unavailable despite its cached affiliated flag");
                }
                expect(current == std::vector<gc::TypeId>{3, 5},
                    "captured planet offers the capturer's exclusive and shared mod types");
                expect(snapshot.control()->planets[1].landed == std::vector<gc::SurfaceForce>{{21, 2, 1}}
                    && snapshot.observer()->planets[1].landed_transports.front().owner == 1,
                    "surviving invading transport keeps identity and owner on the captured surface");
                expect(std::none_of(snapshot.fleets().begin(), snapshot.fleets().end(), [](const auto& fleet) {
                    return std::any_of(fleet.members.begin(), fleet.members.end(), [](const auto& member) { return member.id == 21; });
                }), "landed invading transport leaves its orbital fleet exactly once");
                auto facts = hud::observed_hud_facts(observation, &snapshot.observer()->planets[1], &planet, 1, {});
                if (observation.knowledge.production) {
                    facts.ground_queue.emplace(); facts.maximum_queue = snapshot.production()->maximum_human_queue;
                    for (const auto& row : snapshot.production_offers()) if (row.player == 1 && row.planet == 2 && row.current) {
                        hud::ProductionChoice choice; choice.type = "RenamedModStructure"; choice.type_id = row.type;
                        choice.current = row.admission == gc::ProductionAdmission::allowed; facts.choices.push_back(choice);
                    }
                }
                const auto view = hud::planet_hud_view(&facts, false, 0, 5);
                expect(facts.ground_capacity == 3 && view.accepts_queue && view.choices.size() == 2
                    && view.choices[0].enabled && view.choices[1].enabled,
                    "pre-fix symptom: captured planet HUD has no enabled build offer even though simulation retains slots");
                const auto& old = snapshot.observer()->records[4];
                expect(!(old.mask & gc::bit(gc::Intelligence::production)) && old.sources.size() == 1
                    && (old.mask & gc::bit(gc::Intelligence::major_stealth)), "losing owner drops default permissions and keeps independent source");
            };
            verify(*game.galaxy().snapshot());
            const auto identities = cp::game_identities(s);
            const auto saved = capture_checked(cp::save_game_checkpoint(game, identities));
            auto restored = capture_checked(cp::load_game_checkpoint(saved, identities, load, executor));
            expect(restored.session.state_sha256() == game.state_sha256(), "captured views save/load with canonical equality");
            verify(*restored.session.galaxy().snapshot());
            // Pausing on that frame keeps the list: the offers stay and a paused purchase below is admitted.
            const gc::GameCommand pause{{game.completed_tick(), {1}, 9}, gc::PauseGalaxy{}};
            game.submit(pause).value(); restored.session.submit(pause).value();
            hashes.push_back(capture_checked(game.step(executor)).state_hash.get());
            expect(capture_checked(restored.session.step(executor)).state_hash.get() == hashes.back(), "paused capture continues equally");
            verify(*game.galaxy().snapshot());
            const gc::GameCommand foreign{{game.completed_tick(), {1}, 10},
                gc::ProductionCommand{2, 4, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0}};
            game.submit(foreign).value(); restored.session.submit(foreign).value();
            const auto continued = capture_checked(game.step(executor)); hashes.push_back(continued.state_hash.get());
            expect(game.galaxy().snapshot()->production()->planets[1].queues[0].empty(),
                "injected purchase cannot queue a previous-owner structure after capture");
            expect(capture_checked(restored.session.step(executor)).state_hash.get() == continued.state_hash.get(), "captured save continues equally");
            const gc::GameCommand own{{game.completed_tick(), {1}, 11},
                gc::ProductionCommand{2, 3, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0}};
            game.submit(own).value(); restored.session.submit(own).value();
            const auto purchased = capture_checked(game.step(executor)); hashes.push_back(purchased.state_hash.get());
            expect(capture_checked(restored.session.step(executor)).state_hash.get() == purchased.state_hash.get(),
                "restored capturer purchase agrees");
            const auto& queue = game.galaxy().snapshot()->production()->planets[1].queues[0];
            expect(queue.size() == 1 && queue.front().type == 3 && queue.front().builder == 1,
                "capturer can queue its structure despite the cached initial-owner refusal");
        }
        if (reference.empty()) reference = hashes; else expect(reference == hashes, "both capture routes and restore agree on 1/2/4/8 workers");
    }
}
void captured_planet_observer_facts() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto s = setup();
        s.fleets[0].orbit = 2; s.planets[1].owner = 2; s.control->planets[1].ground_base = {2, 1};
        s.control->planets[1].starbase = {2, 2};
        gc::ObserverSetup o; o.human_observers = {1}; o.solo_reference_human = 1; o.reveal_delay_seconds = f(1); o.automatic_reveal_range = f(1);
        o.players = {{1, false, false, 0, 0, {}}, {2, false, false, 0, 0, {}}, {3, false, false, 0, 0, {}}};
        for (const auto& p : s.planets) {
            o.planets.push_back({p.id, p.owner, p.owner, 0, 0, 0, 0, false, false, false, false, {}});
            o.planets.back().current_owner = o.planets.back().current_controller = p.owner;
        }
        o.planets[1].ground_owner = 2; o.planets[1].ground_level = 1; o.planets[1].space_owner = 2; o.planets[1].space_level = 2;
        o.types = {{1, false, false, false}, {2, false, false, false}, {3, false, false, false}};
        for (const auto& player : s.players) for (const auto& p : s.planets) o.records.push_back({player.player_id, p.id, true, 0, 0, 0, {}});
        s.observer = std::move(o);
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto created = gc::GalacticSession::create(s);
        if (!created) throw std::runtime_error(created.error().message);
        auto world = std::move(created).value();
        const auto facts = [&]() { return world.snapshot()->observer()->planets[1]; };
        expect(facts().current_owner == 2 && facts().allegiance == 2 && facts().ground_level == 1 && facts().space_level == 2,
            "the defender holds the planet before the invasion");
        gc::ControlBattleReturn result; result.planet = 2; result.invader = 1; result.defender = 2; result.winner = 1;
        result.land = true; result.surviving_invaders = {{21, 2, 1}};
        expect(bool(world.apply_control_battle(result)), "the land return supplies its surviving transport");
        expect(facts().ground_level == 0 && facts().ground_owner == 0 && facts().space_level == 0 && facts().space_owner == 0
            && facts().current_owner == 2, "the return clears the observed bases at once and leaves ownership to the control service");
        const auto tick = world.step(executor).value();
        expect(tick.snapshot->planets()[1].owner == 1, "the control service hands the planet to the invader");
        expect(facts().current_owner == 1 && facts().allegiance == 1 && facts().target_owner == 1 && facts().current_controller == 1,
            "the observer's planet facts follow the ownership flip");
        const auto observations = tick.snapshot->observations();
        const auto observed = std::find_if(observations.begin(), observations.end(),
            [](const auto& row) { return row.player == 1 && row.planet == 2; });
        expect(observed != observations.end(), "the captured planet has a local-player observation");
        if (observed != observations.end())
            expect(observed->knowledge.ownership && observed->known_owner == 1U,
                "the local player's observation knows the captured planet is theirs");
        if (workers == 1) reference = {tick.state_hash.get()};
        else expect(reference == std::vector<std::string>{tick.state_hash.get()}, "captured-planet observer state is equal on 1/2/4/8 workers");
    }
}
// #2970: every surface add publishes to the observer roster and every surface removal un-publishes from it.
gc::GalacticSetup native_control_fixture() {
    auto config = setup(); config.planets[1].owner = 1;
    config.movement->types[1].transport = true;
    config.fleets[0].orbit = 2; config.fleets[0].members = {{20, 1}, {21, 2}, {31, 2}};
    config.fleets[1].members = {{22, 2}}; config.control->planets[1].ground_base = {1, 1};
    config.player_economy.emplace(); config.fiscal.emplace(); config.fiscal->credit_cap_per_planet = f(1000);
    config.census.emplace(); config.census->types = {{1, f(1), 0}, {2, {}, 0}, {3, f(1), 0}};
    for (const auto& player : config.players) {
        config.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
        config.fiscal->players.push_back({player.player_id, true, f(1)});
        config.census->players.push_back({player.player_id, 100, true, {}});
    }
    for (const auto& planet : config.planets) config.fiscal->planets.push_back({planet.id, f(1)});
    enable_production(config);
    config.control->planets[1].landed = {{50, 2, 2}, {51, 2, 1}, {52, 2, 3}};
    for (const auto& force : config.control->planets[1].landed) {
        gc::CensusObject actor; actor.id = force.id; actor.original_type = actor.current_type = force.type;
        actor.owner = force.owner; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::transport;
        config.census->objects.push_back(actor); config.movement->contents.push_back({actor.id, {}});
    }
    for (const auto& fleet : config.fleets) for (const auto& member : fleet.members) {
        gc::CensusObject actor; actor.id = member.id; actor.original_type = actor.current_type = member.type;
        actor.owner = fleet.owner; actor.planet = fleet.orbit; actor.container = fleet.id;
        actor.combat_role = member.type == 2 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
        config.census->objects.push_back(actor);
        if (member.type == 2) config.movement->contents.push_back({member.id, {}});
    }
    std::sort(config.census->objects.begin(), config.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    std::sort(config.movement->contents.begin(), config.movement->contents.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
    gc::ObserverSetup observer; observer.human_observers = {1}; observer.solo_reference_human = 1; observer.reveal_delay_seconds = f(1); observer.automatic_reveal_range = f(1);
    observer.players = {{1, false, false, 0, 0, {}}, {2, false, false, 0, 0, {}}, {3, false, false, 0, 0, {}}};
    for (const auto& planet : config.planets) {
        observer.planets.push_back({planet.id, planet.owner, planet.owner, 0, 0, 0, 0, false, false, false, false, {}});
        observer.planets.back().current_owner = observer.planets.back().current_controller = planet.owner;
        for (const auto& surface : config.control->planets) if (surface.planet == planet.id)
            for (const auto& force : surface.landed) observer.planets.back().landed_transports.push_back({force.id, force.owner, false, false});
    }
    observer.types = {{1, false, false, false}, {2, false, false, false}, {3, false, false, false}};
    for (const auto& player : config.players) for (const auto& planet : config.planets)
        observer.records.push_back({player.player_id, planet.id, false, 0, 0, 0, {}});
    config.observer = std::move(observer);
    return config;
}
void native_action_barrier_control() {
    const auto require = [](const auto& result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto same = [](const auto& a, const auto& b) { return a.admitted == b.admitted && a.object == b.object && a.reason == b.reason; };
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto config = native_control_fixture();
        auto staged_result = gc::GalacticSession::create(config); auto direct_result = gc::GalacticSession::create(config);
        require(staged_result); require(direct_result);
        auto staged = std::move(staged_result).value(); auto direct = std::move(direct_result).value();
        staged.enable_native_invasions(true); direct.enable_native_invasions(true);
        const auto initial = staged.canonical_state_bytes(); const auto record = staged.record();
        const std::array<gc::PlayerId, 2> players{1, 2};
        auto opened = staged.begin_native_barrier(players, 256); require(opened); auto barrier = std::move(opened).value();
        require(barrier->select_player(1));
        const auto check = [&] {
            expect(staged.snapshot()->canonical_bytes() == direct.snapshot()->canonical_bytes(), "native control read publication matches the live oracle");
            expect(staged.canonical_state_bytes() == initial && staged.record() == record, "native control decisions leave the galaxy and journal unchanged before commit");
        };
        auto left = staged.land_native_transports(1, 10); auto right = direct.land_native_transports(1, 10);
        require(left); require(right); expect(same(left.value(), right.value()) && left.value().admitted, "staged fleet landing has the live receipt"); check();
        left = staged.launch_native_transport(1, 31, 10); right = direct.launch_native_transport(1, 31, 10);
        require(left); require(right); expect(same(left.value(), right.value()) && left.value().admitted, "staged launch has the live receipt"); check();
        left = staged.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false);
        right = direct.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false);
        require(left); require(right); expect(same(left.value(), right.value()), "staged detachment has the live receipt"); check();
        const auto gate = staged.native_transport_landing_available(1, 2); const auto oracle_gate = direct.native_transport_landing_available(1, 2);
        require(gate); require(oracle_gate); expect(gate.value() == oracle_gate.value(), "landing availability reads the current staged surface");
        auto landed = staged.land_native_transport(1, 31, 2); auto oracle_landed = direct.land_native_transport(1, 31, 2);
        require(landed); require(oracle_landed);
        expect(same(landed.value().event, oracle_landed.value().event) && landed.value().linked == oracle_landed.value().linked && landed.value().linked,
            "direct actor landing keeps its event and actual-link result"); check();
        left = staged.launch_native_transport(1, 31, 10); right = direct.launch_native_transport(1, 31, 10);
        require(left); require(right); expect(same(left.value(), right.value()), "relaunch reads the staged actor link"); check();
        auto invasion = staged.admit_native_invasion(1, 10); auto oracle_invasion = direct.admit_native_invasion(1, 10);
        require(invasion); require(oracle_invasion); expect(invasion.value() == oracle_invasion.value() && invasion.value().admitted,
            "same-owner invasion completion reserves the same retained identity"); check();
        const auto completed = invasion.value().request; const auto frozen = staged.snapshot();
        require(barrier->select_player(2));
        left = staged.admit_native_fleet(2, gc::SetFleetOrbitSlot{11, 1}, false);
        right = direct.admit_native_fleet(2, gc::SetFleetOrbitSlot{11, 1}, false);
        require(left); require(right); expect(same(left.value(), right.value()), "higher player inherits the lower player frontier"); check();
        invasion = staged.admit_native_invasion(2, 11); oracle_invasion = direct.admit_native_invasion(2, 11);
        require(invasion); require(oracle_invasion); expect(invasion.value() == oracle_invasion.value() && invasion.value().queued,
            "queued invasion records stay private with the exact ordered identity");
        const auto pending = invasion.value().request;
        expect(staged.pending_native_invasion() && direct.pending_native_invasion()
            && *staged.pending_native_invasion() == *direct.pending_native_invasion(), "pending invasion reader sees staged records");
        require(staged.retire_native_invasion(pending)); require(direct.retire_native_invasion(pending));
        expect(staged.native_invasion(pending) && *staged.native_invasion(pending) == *direct.native_invasion(pending),
            "retiring a pending reader keeps its queued transport inventory"); check();
        for (unsigned transaction = 0; transaction < 40; ++transaction) {
            auto empty = staged.begin_native_actions(1); auto oracle_empty = direct.begin_native_actions(1);
            require(empty); require(oracle_empty);
            require(staged.commit_native_actions(empty.value())); require(direct.commit_native_actions(oracle_empty.value()));
        }
        expect(barrier->work().read_checkpoints > 0 && staged.pending_native_invasion()
            && *staged.pending_native_invasion() == *direct.pending_native_invasion(),
            "sparse checkpoints retain the earliest queue entry and released reader state");
        require(barrier->begin_tail());
        left = staged.admit_native_fleet(1, gc::SetFleetOrbitSlot{10, 2}, false);
        right = direct.admit_native_fleet(1, gc::SetFleetOrbitSlot{10, 2}, false);
        require(left); require(right); expect(same(left.value(), right.value()), "serial tail accepts an earlier player's deferred command"); check();
        require(staged.retire_native_invasion(completed)); require(direct.retire_native_invasion(completed));
        expect(!staged.native_invasion(completed) && !direct.native_invasion(completed), "completed invasion reader disappears at release");
        for (unsigned transaction = 0; transaction < 40; ++transaction) {
            auto empty = staged.begin_native_actions(1); auto oracle_empty = direct.begin_native_actions(1);
            require(empty); require(oracle_empty);
            require(staged.commit_native_actions(empty.value())); require(direct.commit_native_actions(oracle_empty.value()));
        }
        expect(!staged.native_invasion(completed) && staged.pending_native_invasion()
            && *staged.pending_native_invasion() == *direct.pending_native_invasion(),
            "later checkpoints preserve invasion tombstones and the pending transport inventory");
        expect(frozen->canonical_bytes() != staged.snapshot()->canonical_bytes(), "tail updates do not mutate the frozen player publication");
        require(barrier->commit()); barrier.reset();
        expect(staged.canonical_state_bytes() == direct.canonical_state_bytes() && staged.record() == direct.record()
            && staged.snapshot()->canonical_bytes() == direct.snapshot()->canonical_bytes(), "ordered control commit matches live state, publication and replay bytes");
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 12; ++tick) {
            auto actual = staged.step(executor); auto oracle = direct.step(executor); require(actual); require(oracle);
            expect(actual.value().state_sha256 == oracle.value().state_sha256, "native control continuation matches the live oracle");
            hashes.push_back(actual.value().state_sha256);
        }
        if (workers == 1) reference = hashes; else expect(reference == hashes, "native control barrier continuation is equal at 1/2/4/8 workers");
    }
}

void native_control_reconciliation() {
    using Shadow = gc::GalacticSession::NativeActionShadow;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto capture = [&](gc::GalacticSession& world, auto first, auto action) {
        std::vector<Shadow::IntentRecord> intents;
        auto root = take(world.begin_native_actions(1, 32));
        auto own = take(root.fork_player(1, first, 32, {},
            [&](auto, auto intent) { intents.push_back(std::move(intent)); }));
        action(own);
        return intents;
    };
    auto landed = take(gc::GalacticSession::create(native_control_fixture()));
    auto oracle = take(gc::GalacticSession::create(native_control_fixture()));
    auto intents = capture(landed, landed.next_entity_id(), [&](auto& own) {
        expect(take(own.land_transports(1, 10, false)).admitted, "frozen fleet landing admits");
    });
    expect(intents.size() == 1, "fleet landing retains one typed control intent");
    if (intents.size() != 1) return;
    const auto actual = take(landed.readmit_native_control(intents.front()));
    const auto direct = take(oracle.land_native_transports(1, 10));
    expect(actual.event.admitted == direct.admitted && actual.event.object == direct.object
        && landed.canonical_state_bytes() == oracle.canonical_state_bytes() && landed.record() == oracle.record(),
        "canonical fleet landing publishes the live state and actual journal exactly once");

    auto conflicted = take(gc::GalacticSession::create(native_control_fixture()));
    const auto provisional = conflicted.next_entity_id() + gc::galactic_max_objects;
    intents = capture(conflicted, provisional, [&](auto& own) {
        const auto launch = take(own.launch_transport(1, 51, 0, false));
        expect(launch.admitted && launch.object == provisional, "frozen launch uses its assigned handle");
    });
    expect(take(conflicted.launch_native_transport(1, 51, 10)).admitted, "earlier admission consumes the surface actor");
    const auto before_events = conflicted.snapshot()->events().size();
    const auto before_effects = conflicted.record().native_effects.size();
    const auto refused = take(conflicted.readmit_native_control(intents.front()));
    expect(!refused.event.admitted && conflicted.next_entity_id() == provisional + 1
        && conflicted.snapshot()->events().size() == before_events
        && conflicted.record().native_effects.size() == before_effects + 1
        && conflicted.record().native_effects.back().kind == gc::NativeEffectKind::identity_reservation,
        "late launch refusal burns its dead handle without speculative events or journal admission");

    auto relink = take(gc::GalacticSession::create(native_control_fixture()));
    expect(take(relink.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false)).admitted,
        "actor landing fixture detaches its transport");
    intents = capture(relink, relink.next_entity_id(), [&](auto& own) {
        const auto projected = take(own.land_transport(1, 31, 2, false, 3));
        expect(projected.event.admitted && projected.linked, "private actor landing observes its frozen surface count");
    });
    expect(take(relink.land_native_transport(1, 31, 2)).linked, "earlier admission consumes the detached link");
    const auto revised = take(relink.readmit_native_control(intents.front()));
    expect(revised.event.admitted && !revised.linked,
        "canonical actor landing reads the current surface count and retains the actual link result");
    const eawr::sim::InlineExecutor executor;
    for (const auto* world : {&landed, &conflicted, &relink}) {
        auto replayed = take(gc::GalacticSession::from_replay(world->record()));
        if (auto replay = replayed.replay_native_barrier(executor); !replay) throw std::runtime_error(replay.error().message);
        expect(replayed.canonical_state_bytes() == world->canonical_state_bytes(),
            "reconciled control effects and reserved gaps reconstruct identically");
    }
}

void native_invasion_cash_reconciliation() {
    using Shadow = gc::GalacticSession::NativeActionShadow;
    namespace ga = eawr::script::foc::galactic_ai;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    auto config = native_control_fixture(); config.control->planets[1].ground_base.owner = 2;
    const auto capture = [&](gc::GalacticSession& world, auto action) {
        std::vector<Shadow::IntentRecord> intents;
        auto root = take(world.begin_native_actions(1, 32));
        auto own = take(root.fork_player(1, root.next_entity_id(), 32,
            root.next_native_invasion_id() + gc::galactic_max_objects,
            [&](auto, auto intent) { intents.push_back(std::move(intent)); }));
        action(own);
        return intents;
    };
    auto accepted = take(gc::GalacticSession::create(config)); accepted.enable_native_invasions(true);
    auto oracle = take(gc::GalacticSession::create(config)); oracle.enable_native_invasions(true);
    const std::array<eawr::sim::EntityId, 1> transports{31};
    const auto invade = [&](auto& own) {
        expect(take(own.admit_invasion(1, 10, transports, false)).admitted, "frozen invasion retains its selected transport");
    };
    const auto intents = capture(accepted, invade);
    expect(intents.size() == 1, "invasion emits one typed admission intent"); if (intents.size() != 1) return;
    const auto first = intents.front().first_invasion;
    const auto admission = take(accepted.readmit_native_invasion(intents.front()));
    require(oracle.reserve_native_frontiers(oracle.next_entity_id(), oracle.next_entity_id(), oracle.next_native_invasion_id(), first));
    const auto direct = take(oracle.admit_native_invasion(1, 10, transports, false));
    expect(admission == direct && admission.queued && accepted.canonical_state_bytes() == oracle.canonical_state_bytes()
        && accepted.record() == oracle.record(), "canonical invasion retains its reserved handle and actual-only journal");
    const auto before = accepted.canonical_state_bytes();
    expect(!accepted.readmit_native_invasion(intents.front()) && accepted.canonical_state_bytes() == before,
        "an allocated invasion intent cannot replay over its consumed frontier");
    auto reserved = take(gc::GalacticSession::create(config)); reserved.enable_native_invasions(true);
    const auto reserved_intents = capture(reserved, invade);
    const auto reserved_end = reserved_intents.front().next_invasion + 17;
    require(reserved.reserve_native_frontiers(reserved.next_entity_id(), reserved.next_entity_id(),
        reserved.next_native_invasion_id(), reserved_end));
    const auto reserved_admission = take(reserved.readmit_native_invasion(reserved_intents.front(), true));
    expect(reserved_admission.admitted && reserved_admission.request == reserved_intents.front().first_invasion
        && reserved.next_native_invasion_id() == reserved_end,
        "reserved invasion readmission restores the live frontier after using the lane handle");
    const auto reserved_bytes = reserved.canonical_state_bytes();
    expect(!reserved.readmit_native_invasion(reserved_intents.front(), true) && reserved.canonical_state_bytes() == reserved_bytes,
        "reserved invasion readmission rejects a handle already in use");
    auto malformed_reserved = reserved_intents.front();
    malformed_reserved.next_invasion += 2;
    const auto effects_before_bad_reserved = reserved.record().native_effects.size();
    expect(!reserved.readmit_native_invasion(malformed_reserved, true)
        && reserved.canonical_state_bytes() == reserved_bytes
        && reserved.record().native_effects.size() == effects_before_bad_reserved,
        "a malformed reserved invasion is rejected before rewinding or journaling");
    auto release = intents.front();
    release.first_invasion = release.next_invasion = accepted.next_native_invasion_id();
    release.request = Shadow::InvasionRequest{true, 0, 0, {}, false, {}, admission.request};
    expect(take(accepted.readmit_native_invasion_release(release)) && accepted.native_invasion(admission.request)->reader_released,
        "canonical reader release updates the actual queued invasion");

    auto conflicted = take(gc::GalacticSession::create(config)); conflicted.enable_native_invasions(true);
    const auto refused_intents = capture(conflicted, invade);
    expect(take(conflicted.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false)).admitted,
        "earlier canonical action removes the frozen invasion selection");
    const auto effects = conflicted.record().native_effects.size();
    const auto refused = take(conflicted.readmit_native_invasion(refused_intents.front()));
    expect(!refused.admitted && !conflicted.native_invasion(first) && conflicted.next_native_invasion_id() == first + 1
        && conflicted.record().native_effects.size() == effects + 1
        && conflicted.record().native_effects.back().kind == gc::NativeEffectKind::identity_reservation,
        "late invasion refusal burns its retained reader handle without a speculative invasion effect");
    release.first_invasion = release.next_invasion = conflicted.next_native_invasion_id();
    expect(!take(conflicted.readmit_native_invasion_release(release)), "releasing a refused speculative reader is a retained refusal");

    auto reserved_refusal = take(gc::GalacticSession::create(config)); reserved_refusal.enable_native_invasions(true);
    const auto reserved_refusal_intents = capture(reserved_refusal, invade);
    const auto refusal_end = reserved_refusal_intents.front().next_invasion + 17;
    require(reserved_refusal.reserve_native_frontiers(reserved_refusal.next_entity_id(), reserved_refusal.next_entity_id(),
        reserved_refusal.next_native_invasion_id(), refusal_end));
    expect(take(reserved_refusal.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false)).admitted,
        "a live action invalidates the reserved invasion");
    const auto late_refusal = take(reserved_refusal.readmit_native_invasion(reserved_refusal_intents.front(), true));
    expect(!late_refusal.admitted && reserved_refusal.next_native_invasion_id() == refusal_end,
        "a refused reserved invasion also restores the live frontier");

    auto cash = take(gc::GalacticSession::create(config));
    const auto cash_intents = capture(cash, [&](auto& own) {
        expect(take(own.add_credits(1, f(500), f(1))) == f(500), "private cash sees the frozen account cap");
    });
    expect(cash_intents.size() == 1, "cash emits one typed non-allocating intent"); if (cash_intents.size() != 1) return;
    const auto earlier = take(cash.add_credits(1, f(10000), f(1)));
    require(cash.append_native_effect(gc::NativeEffectKind::cash, ga::economic_replay::cash(1, f(10000), f(1), earlier)));
    unsigned notifications{}; Fixed notified;
    cash.set_credit_notification_handler([&](const auto& notice) {
        ++notifications; notified = notice.amount;
        return eawr::core::Result<void>::success();
    });
    const auto delta = take(cash.readmit_native_cash(cash_intents.front()));
    expect(delta == Fixed{} && notifications == 1 && notified == delta,
        "canonical cash recomputes its capped actual delta and notifies funding exactly once");
    require(cash.append_native_effect(gc::NativeEffectKind::cash, ga::economic_replay::cash(1, f(500), f(1), delta)));
    const eawr::sim::InlineExecutor executor;
    for (const auto* world : {&accepted, &reserved, &conflicted, &reserved_refusal, &cash}) {
        auto replayed = take(gc::GalacticSession::from_replay(world->record()));
        ga::NativeActions::bind_economic_replay_owners(replayed);
        require(replayed.replay_native_barrier(executor));
        expect(replayed.canonical_state_bytes() == world->canonical_state_bytes(),
            "actual invasion/cash outcomes and reserved gaps reconstruct identically");
    }
}
gc::GalacticSetup native_force_fixture() {
    auto config = native_control_fixture();
    config.production->nested_creation.emplace(); auto& nested = *config.production->nested_creation;
    nested.fleet_type = 1;
    for (const auto id : {1U, 2U, 3U}) {
        gc::NestedCreationType type; type.type = id; type.combat_role = gc::ActorCombatRole::ordinary;
        nested.types.push_back(type);
    }
    for (const auto& relation : config.control->relations) nested.relations.push_back({relation.player, relation.other, !relation.allied});
    return config;
}
void native_view_reuse_is_exact() {
    // V1: the admission paths reuse the already built publication instead of rebuilding unchanged rows. The published bytes
    // at every step must equal the earlier always-rebuild behaviour; a skipped publication reset (negative control) must differ.
    using Shadow = gc::GalacticSession::NativeActionShadow;
    using Mode = Shadow::ViewReuse;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const eawr::sim::InlineExecutor executor;
    const auto no_mark = [](const auto&) { return eawr::core::Result<gc::GalacticSession::NativeProductionPayment>::success({}); };
    using Trace = std::vector<std::vector<std::uint8_t>>;
    const auto run = [&](Mode mode) {
        Shadow::set_view_reuse_for_test(mode);
        Trace trace;
        const auto open = [&](gc::GalacticSession& world, auto first) {
            auto root = take(world.begin_native_actions(1, 32));
            return take(root.fork_player(1, first, 32, {}, {}));
        };
        const auto mark = [&](Shadow& own) { trace.push_back(own.snapshot()->canonical_bytes()); };
        { // fleet landing, launch, actor landing
            auto world = take(gc::GalacticSession::create(native_control_fixture()));
            auto own = open(world, world.next_entity_id()); mark(own);
            take(own.land_transports(1, 10, false)); mark(own);
        }
        {
            auto world = take(gc::GalacticSession::create(native_control_fixture()));
            auto own = open(world, world.next_entity_id() + gc::galactic_max_objects);
            take(own.launch_transport(1, 51, 0, false)); mark(own);
        }
        {
            auto world = take(gc::GalacticSession::create(native_control_fixture()));
            take(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}, false));
            auto own = open(world, world.next_entity_id());
            take(own.land_transport(1, 31, 2, false, 3)); mark(own);
        }
        { // invasion
            auto config = native_control_fixture(); config.control->planets[1].ground_base.owner = 2;
            auto world = take(gc::GalacticSession::create(config)); world.enable_native_invasions(true);
            auto root = take(world.begin_native_actions(1, 32));
            auto own = take(root.fork_player(1, root.next_entity_id(), 32, root.next_native_invasion_id() + gc::galactic_max_objects, {}));
            const std::array<eawr::sim::EntityId, 1> transports{31};
            take(own.admit_invasion(1, 10, transports, false)); mark(own);
        }
        { // production waves (two admissions: the second sees the first's population projection)
            auto config = native_control_fixture();
            config.production->players[0].human = false; config.production->players[0].pay_as_you_go = true;
            config.seats[0].kind = gc::SeatKind::ai; config.seats[0].human_side_id = 0;
            config.production->maximum_human_queue = 4;
            gc::ProductionOffer offer; offer.type = 1; offer.domain = gc::ProductionDomain::space;
            offer.population = f(1); offer.price = f(4); offer.seconds = f(10); offer.affiliated = true; offer.direct_build_allowed = true;
            config.production->planets[1].offers = {offer};
            const gc::GalacticSession::NativeProductionRequest request{1, 2, 1, f(4)};
            auto world = take(gc::GalacticSession::create(config));
            auto own = open(world, world.next_entity_id() + gc::galactic_max_objects);
            for (int i = 0; i < 2; ++i) { take(own.admit_production(request, executor, no_mark)); mark(own); }
        }
        { // force placement
            const auto config = native_force_fixture();
            const gc::GalacticSession::NativeProductionRequest input{1, 2, 1, {}};
            auto world = take(gc::GalacticSession::create(config));
            auto own = open(world, world.next_entity_id() + gc::galactic_max_objects);
            take(own.create_force(input, [&](const auto& view, auto first) {
                Placement result; result.next_id = first + 1; result.special_control = view.presence.special_control;
                result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
                gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
                actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
                result.originals.push_back(actor);
                return eawr::core::Result<Placement>::success(std::move(result));
            }, executor)); mark(own);
        }
        { // A fleet and nested payload exercise the subtree reader and its blocker publication.
            auto config = native_force_fixture();
            config.production->fleet_blockers.emplace();
            const gc::GalacticSession::NativeProductionRequest input{1, 2, 1, {}};
            auto world = take(gc::GalacticSession::create(config));
            auto own = open(world, world.next_entity_id() + gc::galactic_max_objects);
            const auto first = own.next_entity_id();
            take(own.create_force(input, [&](const auto& view, auto id) {
                Placement result; result.next_id = id + 3; result.special_control = view.presence.special_control;
                result.fleets.push_back({id, 1, 2, {{id + 1, 2}}});
                result.contents.push_back({id + 1, {{id + 2, 3}}});
                for (unsigned i = 0; i < 3; ++i) {
                    gc::CensusObject actor; actor.id = id + i; actor.original_type = actor.current_type = i + 1;
                    actor.owner = 1; actor.planet = 2; actor.container = i == 0 ? 2 : id + i - 1;
                    actor.combat_role = i == 1 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
                    result.originals.push_back(actor);
                }
                return eawr::core::Result<Placement>::success(std::move(result));
            }, executor));
            const auto snapshot = own.snapshot();
            for (unsigned i = 0; i < 3; ++i) {
                const auto rows = snapshot->actor_records();
                const auto it = std::find_if(rows.begin(), rows.end(), [first, i](const auto& row) { return row.id == first + i; });
                expect(it != rows.end() && it->container == (i == 0 ? 2 : first + i - 1),
                    "every placed original is published in the player actor column");
            }
            const auto& blockers = *snapshot->production()->fleet_blockers;
            expect(std::any_of(blockers.begin(), blockers.end(), [first](const auto& row) { return row.fleet == first; }),
                "placed fleet publishes its combat blocker");
            mark(own);
        }
        Shadow::set_view_reuse_for_test(Mode::reuse);
        return trace;
    };
    try {
        const auto reused = run(Mode::reuse), rebuilt = run(Mode::rebuild), stale = run(Mode::stale);
        const auto corrupt = run(Mode::corrupt_blocker);
        expect(!reused.empty() && reused == rebuilt, "view reuse publishes the same bytes as rebuilding at every admission");
        expect(stale != rebuilt, "negative control: a skipped publication reset changes the published bytes");
        expect(corrupt.back() != rebuilt.back(), "negative control: a wrong fleet blocker changes the placement bytes");
    } catch (...) { Shadow::set_view_reuse_for_test(Mode::reuse); throw; }
}
// RGC-91 / #10783: every Spawn_Unit creation raises the construction notice, a star base included, so a story event that
// waits on it fires. Both notices reach every plot and the owner filter reads the planet's owner, not the spawner; the
// journal replays them. The creation runs through the stock placement on renamed types.
void world_script_construction_story_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace ga = eawr::script::foc::galactic_ai;
    namespace st = gc::story;
    using Notice = gc::GalacticSession::ConstructStoryNotice;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto inputs = std::make_shared<campaign::StartingForceInputs>();
    const auto add = [&](gc::TypeId id, const char* name, const char* behavior) {
        eawr::units::GalacticType type; type.name = name; type.behavior = {behavior}; type.political_control = f(0);
        inputs->types.types.push_back(type); inputs->bindings.push_back({id, name});
        inputs->runtime_types.push_back({id, false, false, {}});
    };
    add(1, "Mod_Fleet", "FLEET"); add(2, "Mod_Base", "DUMMY_GROUND_STRUCTURE"); add(3, "Mod_Outpost", "DUMMY_STAR_BASE");
    inputs->types.types[2].base_level = 1; inputs->fleet_type = 1; inputs->squadron_type = 1;
    for (gc::PlayerId a : {1U, 2U, 3U}) for (gc::PlayerId b : {1U, 2U, 3U})
        inputs->relations.push_back({a, b, a != b && a != 3 && b != 3});

    auto game = take(campaign::GameSession::create(native_force_fixture()));
    game.set_story_identities({{2, "ModMoon"}}, {{1, "ModFaction"}}, {{2, "Mod_Base"}, {3, "Mod_Outpost"}});
    const auto event = [](const char* name, const char* type, std::array<std::vector<std::string>, 3> params) {
        st::EventDef e; e.name = name; e.type = type;
        for (std::size_t i = 0; i < params.size(); ++i) e.params[i] = params[i];
        e.reward_type = "CREDITS"; e.reward_params[0] = {"1"};
        return e;
    };
    st::SubPlotDef own; own.name = "Own.xml"; own.owner = 1;
    own.events = {event("BUILT", "STORY_CONSTRUCT", {{{"Mod_Base"}, {"1"}, {}}}),
        event("FRIEND", "STORY_CONSTRUCT", {{{"Mod_Base"}, {}, {"FILTER_FRIENDLY_ONLY"}}}),
        event("OUTPOST", "STORY_CONSTRUCT", {{{"Mod_Outpost"}, {}, {}}}),
        event("LEVEL", "STORY_CONSTRUCT_LEVEL", {{{"ModMoon"}, {"1"}, {"SPACE"}}})};
    st::SubPlotDef other; other.name = "Other.xml"; other.owner = 2;
    other.events = {event("LEVEL", "STORY_CONSTRUCT_LEVEL", {{{"ModMoon"}, {"1"}, {"SPACE"}}})};
    require(game.install_story({}, {{1, "own.xml"}, {2, "other.xml"}}, {own, other}));
    const auto* story = game.story_engine();

    // The test drives the hosted world the story is installed on, as a story script's immediate host does.
    auto& world = const_cast<gc::GalacticSession&>(game.galaxy());
    campaign::GalacticWorldImmediateRules rules;
    rules.placement = [inputs](const ga::ActionRequest& request, const auto& view, auto first) {
        return campaign::stock_native_force_shadow_builder(inputs, {request.player, request.target, request.type, {}})(view, first);
    };
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    const auth::Value spawner{auth::Handle{eawr::script::foc::handle_player, 2}};
    const auth::Value planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
    const auto spawn = [&](gc::TypeId type) {
        auto batch = take(host->capture());
        take(batch->apply("galactic.spawn_unit", {spawner, planet, auth::Value{auth::Handle{eawr::script::foc::handle_type, type}}}));
        require(host->publish(std::move(batch)));
    };
    expect(!story->triggered("Own.xml", "BUILT"), "negative control: nothing is constructed before the spawn");
    spawn(2);
    expect(story->triggered("Own.xml", "BUILT"), "#10783: a story event waiting on STORY_CONSTRUCT fires for a Spawn_Unit creation");
    expect(story->triggered("Own.xml", "FRIEND"), "RGC-91: the owner filter reads the planet's owner, not the spawner");
    expect(!story->triggered("Own.xml", "OUTPOST") && !story->triggered("Own.xml", "LEVEL"), "a structure is no base level");
    spawn(3);
    expect(story->triggered("Own.xml", "OUTPOST"), "RGC-91: a spawned star base, which returns no object, is announced too");
    expect(story->triggered("Own.xml", "LEVEL") && story->triggered("Other.xml", "LEVEL"),
        "RGC-91: the base level notice reaches every plot");

    auto replay = take(gc::GalacticSession::from_replay(world.record()));
    std::vector<std::pair<Notice::Kind, gc::TypeId>> heard;
    replay.set_construct_story_handler([&](const Notice& n) {
        heard.emplace_back(n.kind, n.type);
        return eawr::core::Result<void>::success();
    });
    ga::NativeActions::bind_economic_replay_owners(replay, [inputs](const ga::ActionRequest& request, const auto& snapshot, auto first) {
        return campaign::stock_native_force_builder(inputs, {request.player, request.target, request.type, {}})(snapshot, first);
    });
    const eawr::sim::InlineExecutor executor;
    require(replay.replay_native_barrier(executor));
    expect(heard == std::vector<std::pair<Notice::Kind, gc::TypeId>>{{Notice::Kind::built, 2}, {Notice::Kind::built, 3},
            {Notice::Kind::base_level, 3}} && replay.canonical_state_bytes() == world.canonical_state_bytes(),
        "a replayed Spawn_Unit raises the same notices and the same world");

    // GOL-24: a population script chooses defenses from a perception immediately after spawning a base.
    // Exercise the real placement and Lua host with an unchanged snapshot throughout that call.
    const auto root = std::filesystem::temp_directory_path() / ("eawr-story-base-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "scripts" / "story");
    std::filesystem::create_directories(root / "xml" / "ai" / "perceptualequations");
    std::ofstream(root / "xml" / "ai" / "perceptualequations" / "probe.xml")
        << "<Equations>\n<Current> Variable_Target.StarbaseLevelUnnormalized </Current>\n"
           "<Defenses> Function_Current.Evaluate + 10 </Defenses>\n"
           "<Maximum> Variable_Target.MaxStarbaseLevelUnnormalized </Maximum>\n</Equations>\n";
    std::ofstream(root / "scripts" / "story" / "Bases.lua") << R"LUA(
function main()
    local p, other, owner = FindPlanet("Moon"), FindPlanet("Other"), Find_Player("Copper")
    local before = EvaluatePerception("Current", owner, p)
    local result = Spawn_Unit(Find_Object_Type("Mod_Outpost"), p, owner)
    Repeated = EvaluatePerception("Current", owner, p) == 3
    local after = EvaluatePerception("Defenses", owner, p)
    if after == 13 then Spawn_Unit(Find_Object_Type("Mod_Base"), p, owner) end
    Perceived = after == 13
    Observed = p.Get_Starbase_Level() == 3
    Unchanged = before == 0 and result == nil and EvaluatePerception("Maximum", owner, p) == 5
        and EvaluatePerception("Current", owner, other) == 0
end
)LUA";
    eawr::vfs::MountSpec mount; mount.layer_id = "story-base"; mount.data_root = root;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector{mount}));
    st::SubPlotDef plot; plot.name = "Bases.xml"; plot.owner = 1; plot.script = "Bases";
    const auto content = take(campaign::GalacticStoryScripts::load(files, std::vector{plot}));
    campaign::GalacticStoryPlayers players;
    players.factions = {"Copper"}; players.players = {{1, "Copper", "Normal"}};
    players.planets = {{"Moon", 2}, {"Other", 1}}; players.types = {{"Mod_Base", 2}, {"Mod_Outpost", 3}};
    players.perception = take(campaign::GalacticObjectPerception::load(files));
    const auto general = std::make_shared<const campaign::GalacticScriptWorld>(eawr::script::foc::ai::GalacticPerceptionSetup{});
    auto level_three = std::make_shared<campaign::StartingForceInputs>(*inputs);
    level_three->types.types[1].behavior = {"DUMMY_ORBITAL_STRUCTURE"};
    level_three->types.types[2].base_level = 3;
    std::vector<std::uint8_t> reference;
    for (const bool with_general : {false, true}) for (const auto workers : {1U, 2U, 4U, 8U}) {
        players.script_world = with_general ? general : nullptr;
        const eawr::platform::ThreadWorkerAdapter workers_used(workers);
        auto probe = take(gc::GalacticSession::create(native_force_fixture()));
        const auto snapshot = probe.snapshot();
        auth::SessionConfig config; config.galactic_clock = true;
        auto scripts = take(campaign::create_galactic_story_scheduler(*content, config, false, players, [snapshot] { return snapshot; }));
        campaign::GalacticWorldImmediateRules staged;
        campaign::add_galactic_owner_rule(staged);
        staged.placement = [level_three](const ga::ActionRequest& request, const auto& view, auto first) {
            return campaign::stock_native_force_shadow_builder(level_three, {request.player, request.target, request.type, {}})(view, first);
        };
        require(scripts.set_immediate_effect_host(campaign::make_galactic_world_immediate_host(probe, std::move(staged), 32), 4));
        std::vector<std::string> notes;
        require(campaign::start_galactic_story_scripts(scripts, *content, notes));
        auth::ServiceOptions options; options.time_tick = 1;
        const auto report = take(scripts.service(workers_used, options));
        const auto flag = [&](const char* name) {
            const auto value = take(scripts.read_global(content->find("Bases.xml")->instance, name));
            const auto* set = value ? std::get_if<bool>(&value->data) : nullptr;
            return set && *set;
        };
        expect(report.diagnostics.size() == 1 && report.diagnostics.front().code == auth::codes::script_warning,
            "a starbase still reports the empty actor result");
        expect(flag("Repeated"), "the same perception query reads the new level within the call");
        expect(flag("Perceived"), "a nested story equation sees the staged base level");
        expect(flag("Observed"), "Get_Starbase_Level sees the staged base level");
        expect(flag("Unchanged"), "other sites, the authored maximum and the nil spawn result are unchanged");
        const auto published = probe.snapshot();
        const auto& site = published->production()->planets[1];
        expect(snapshot->production()->planets[1].space_level == 0 && site.space_level == 3,
            "only publication replaces the completed level");
        expect(site.objects.size() == 1 && site.objects.front().type == 2 && site.objects.front().domain == gc::ProductionDomain::space,
            "the level-dependent defense was placed in orbit");
        auto fresh = take(probe.begin_native_actions(32));
        expect(!fresh.script_starbase_level(2), "a fresh batch uses the completed base");
        auto reassigned = fresh;
        require(reassigned.stage_script_planet_owner(2, 2, gc::NativeEffectKind::story_reward, {}, {}));
        expect(reassigned.script_starbase_level(2) == 0 && !fresh.script_starbase_level(2),
            "an owner change clears the staged level without affecting another batch");
        const auto bytes = probe.canonical_state_bytes();
        if (reference.empty()) reference = bytes;
        expect(reference == bytes, "story starbase placement agrees across worker counts");
    }
    std::filesystem::remove_all(root);
}
// #6378: the world-side immediate host of the world scripts. A batch stages Spawn_Unit, Prevent_AI_Usage, Set_Prefer_Ground and
// Give_Money on a native shadow of the world; nothing reaches the AI before it publishes; at publication the births and the
// AI-usage writes go out as one actor notification in call order and the windfall as a credit notice; a discarded batch leaves
// nothing; the journal replays it; the caller's own verbs run on the same batch (the #6385 seam); equal on 1/2/4/8 workers.
void world_script_despawn_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    std::vector<gc::GalacticSession::NativeActorChange> delivered;
    world.set_native_actor_changes_handler([&](const auto&, auto changes) {
        delivered.insert(delivered.end(), changes.begin(), changes.end());
        return eawr::core::Result<void>::success();
    });
    campaign::GalacticWorldImmediateRules rules;
    rules.credit_multipliers.emplace(1, f(1));
    rules.ai_players.insert(1);
    campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    auth::SessionConfig config; config.galactic_clock = true;
    auth::ModuleManifest modules;
    require(modules.add("Rollback.lua", R"LUA(
function main()
    Object().Despawn()
    error('rollback')
end
Create_Thread('main')
)LUA"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
    require(campaign::register_galactic_object_bindings(scripts, {}));
    require(scripts.register_binding("Object", [](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 20}}});
    }));
    require(scripts.set_immediate_effect_host(host, 1));
    require(scripts.create_instance(7, "Rollback.lua"));
    auth::ServiceOptions options; options.time_tick = 1;
    const auto report = take(scripts.service(executor, options));
    expect(!report.diagnostics.empty() && delivered.empty()
        && std::any_of(world.snapshot()->actor_records().begin(), world.snapshot()->actor_records().end(),
            [](const auto& actor) { return actor.id == 20; }),
        "a fault after Despawn discards the private removal without an AI loss notification");
    // #9552: the galactic host keeps engine calls made before a Lua error in the same resume.
    {
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        std::vector<gc::GalacticSession::NativeActorChange> delivered;
        world.set_native_actor_changes_handler([&](const auto&, auto changes) {
            delivered.insert(delivered.end(), changes.begin(), changes.end());
            return eawr::core::Result<void>::success();
        });
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        rules.ai_players.insert(1);
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        auth::SessionConfig config; config.galactic_clock = true; config.retire_on_lua_error = false; config.preserve_output_on_lua_error = true;
        auth::ModuleManifest modules;
        require(modules.add("Kept.lua", R"LUA(
    function main()
        Object().Despawn()
        error('kept')
    end
    Create_Thread('main')
    )LUA"));
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
        require(campaign::register_galactic_object_bindings(scripts, {}));
        require(scripts.register_binding("Object", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 20}}});
        }));
        require(scripts.set_immediate_effect_host(host, 1));
        require(scripts.create_instance(7, "Kept.lua"));
        auth::ServiceOptions options; options.time_tick = 1;
        const auto report = take(scripts.service(executor, options));
        expect(!report.diagnostics.empty() && std::none_of(world.snapshot()->actor_records().begin(), world.snapshot()->actor_records().end(),
                [](const auto& actor) { return actor.id == 20; }),
            "#9552: under the galactic host policy a Lua error after Despawn keeps the removal, as the original applies it at call time");
    }
    auto invalid = take(host->capture());
    const auth::Value player{auth::Handle{eawr::script::foc::handle_player, 1}};
    require(invalid->apply("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(50))}));
    const auth::Value missing{auth::Handle{eawr::script::foc::handle_game_object, 999999}};
    expect(!invalid->apply("galactic.object_despawn", {missing}), "an unknown actor is refused during batch validation");
    invalid.reset();
    expect(world.snapshot()->player_economy()->players.front().credits == f(100) && delivered.empty(),
        "a discarded batch with an invalid removal does not pay staged credits");
    const auto before_batch = take(world.save_checkpoint_state());
    auto batch = take(host->capture());
    const auto deaths_before = world.score_ledger().deaths;
    const auth::Value object{auth::Handle{eawr::script::foc::handle_game_object, 20}};
    const auto prevented = take(batch->apply("galactic.story_prevent_ai_usage", {object, auth::Value{true}}));
    expect(prevented.size() == 1 && std::get<bool>(prevented.front().data),
        "the AI-usage write is staged before the same actor is despawned");
    require(batch->apply("galactic.object_despawn", {object}));
    require(batch->apply("galactic.object_despawn", {object}));
    const auto valid = take(batch->query("galactic.object_valid", {object}));
    expect(valid.size() == 1 && !std::get<bool>(valid.front().data) && delivered.empty(),
        "a staged despawn is visible only in the private batch");
    expect(take(world.save_checkpoint_state()) == before_batch, "a checkpoint during an uncommitted batch contains only the prior world");
    require(host->publish(std::move(batch)));
    expect(std::none_of(world.snapshot()->actor_records().begin(), world.snapshot()->actor_records().end(),
            [](const auto& actor) { return actor.id == 20; })
        && std::any_of(delivered.begin(), delivered.end(), [](const auto& row) {
            return row.actor == 20 && row.kind == gc::GalacticSession::NativeActorChange::Kind::lost;
        }) && world.score_ledger().deaths == deaths_before,
        "a published despawn removes the actor before notifying the AI without scoring a battle death");
    expect(std::none_of(delivered.begin(), delivered.end(), [](const auto& row) {
        return row.actor == 20 && row.prevent_ai_usage.has_value();
    }), "an AI-usage write for a later despawn is dropped without a partial publication");
    auto replay = take(gc::GalacticSession::from_replay(world.record()));
    require(replay.replay_native_barrier(executor));
    expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), "script despawn replays to the same world");

    auto projected_world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticWorldImmediateRules projected_rules;
    bool placement_saw_removal = false;
    projected_rules.placement = [&](const auto&, const auto& view, auto first) {
        placement_saw_removal = std::none_of(view.orbit.begin(), view.orbit.end(), [](const auto& fleet) {
            return std::any_of(fleet.members.begin(), fleet.members.end(), [](const auto& member) { return member.id == 20; });
        });
        gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
        result.special_control = view.presence.special_control;
        result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
        result.originals.push_back(actor);
        return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
    };
    campaign::add_galactic_object_world_rules(projected_rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto projected_host = campaign::make_galactic_world_immediate_host(projected_world, std::move(projected_rules), 32);
    auto projected_batch = take(projected_host->capture());
    require(projected_batch->apply("galactic.object_despawn", {object}));
    const auth::Value projected_planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
    const auth::Value projected_type{auth::Handle{eawr::script::foc::handle_type, 1}};
    take(projected_batch->apply("galactic.spawn_unit", {player, projected_planet, projected_type}));
    expect(placement_saw_removal, "a later same-batch creation sees the earlier removal in its orbital placement inputs");
    require(projected_host->publish(std::move(projected_batch)));
    auto projected_replay = take(gc::GalacticSession::from_replay(projected_world.record()));
    eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(projected_replay,
        [](const auto&, const auto& snapshot, auto first) {
            gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
            result.special_control = snapshot.control()->planets[1].special_control;
            result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
            gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
            actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
            result.originals.push_back(actor);
            return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
        });
    require(projected_replay.replay_native_barrier(executor));
    expect(projected_replay.canonical_state_bytes() == projected_world.canonical_state_bytes(),
        "a creation after scripted removal replays in the same order");

    auto birth_world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticWorldImmediateRules birth_rules;
    birth_rules.placement = [](const auto&, const auto& view, auto first) {
        gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
        result.special_control = view.presence.special_control;
        result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
        result.originals.push_back(actor);
        return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
    };
    campaign::add_galactic_object_world_rules(birth_rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto birth_host = campaign::make_galactic_world_immediate_host(birth_world, std::move(birth_rules), 32);
    auto birth_batch = take(birth_host->capture());
    const auth::Value planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
    const auth::Value type{auth::Handle{eawr::script::foc::handle_type, 1}};
    const auto made = take(birth_batch->apply("galactic.spawn_unit", {player, planet, type}));
    const auto created = std::get<std::vector<auth::Value>>(made.front().data).front();
    // GOL-09 (#10714): the batch knows the whole object at once: owner, planet, container, current and original type.
    const auto facts = take(birth_batch->query("galactic.story_object_facts", {created}));
    std::vector<std::uint64_t> numbers;
    for (const auto& value : facts) numbers.push_back(std::get<auth::Handle>(value.data).id);
    expect(numbers == std::vector<std::uint64_t>{1, 2, 2, 1, 1}, "a unit created in this batch answers its facts before publication");
    require(birth_batch->apply("galactic.object_despawn", {created}));
    expect(take(birth_batch->query("galactic.story_object_facts", {created})).empty(), "a despawned birth has no facts");
    const auto created_id = std::get<auth::Handle>(created.data).id;
    expect(std::none_of(birth_world.snapshot()->actor_records().begin(), birth_world.snapshot()->actor_records().end(),
        [&](const auto& actor) { return actor.id == created_id; }), "an in-flight birth is not published mid-batch");
    require(birth_host->publish(std::move(birth_batch)));
    expect(std::none_of(birth_world.snapshot()->actor_records().begin(), birth_world.snapshot()->actor_records().end(),
        [&](const auto& actor) { return actor.id == created_id; }), "a same-batch birth can be despawned without leaving an actor");
    auto birth_replay = take(gc::GalacticSession::from_replay(birth_world.record()));
    eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(birth_replay,
        [](const auto&, const auto& snapshot, auto first) {
            gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
            result.special_control = snapshot.control()->planets[1].special_control;
            result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
            gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
            actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
            result.originals.push_back(actor);
            return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
        });
    require(birth_replay.replay_native_barrier(executor));
    expect(birth_replay.canonical_state_bytes() == birth_world.canonical_state_bytes(),
        "a same-batch creation and despawn replay in order");
}

// SSU-06 (#8793): the story's Find_First_Object sees what its own step has spawned and no longer what it has despawned, as a mod's
// popup spawns a unit and looks it up in the same step.
void world_script_first_object_sees_own_spawn() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticWorldImmediateRules rules;
    rules.placement = [](const auto&, const auto& view, auto first) {
        gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
        result.special_control = view.presence.special_control;
        result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
        result.originals.push_back(actor);
        return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
    };
    campaign::add_galactic_despawn_rule(rules);
    campaign::GalacticStoryPlayers players;
    players.types = {{"Spawned", 1}, {"Standing", 2}};
    campaign::add_galactic_story_find_all_rule(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(
        take(campaign::make_galactic_object_query_catalog(eawr::units::UnitTables{}, players.types))));
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    auth::SessionConfig config; config.galactic_clock = true;
    auth::ModuleManifest modules;
    require(modules.add("Find.lua", R"LUA(
function main()
    local standing = Find_First_Object('Standing')
    if not standing then error('no world object') end
    local before = Find_First_Object('Spawned')
    local count = table.getn(All('Spawned'))
    local made = Spawn()
    if made == before then error('not a new object') end
    if Find_First_Object('spawned') ~= made then error('own spawn not found') end
    local listed = All('Spawned')
    if table.getn(listed) ~= count + 1 or listed[1] ~= made then error('own spawn not listed first') end
    if Find_First_Object('Standing') ~= standing then error('world object lost') end
    Remove(made)
    if Find_First_Object('Spawned') ~= before then error('despawned object found') end
end
Create_Thread('main')
)LUA"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
    require(auth::register_galactic_first_object(scripts, {{"Spawned", 1}, {"Standing", 2}}, {},
        [&world] { return world.snapshot(); }));
    require(scripts.register_binding("Spawn", [](auth::BindingContext& context, const auth::ValueList&) {
        auto made = context.apply_immediate("galactic.spawn_unit", {auth::Value{auth::Handle{eawr::script::foc::handle_player, 1}},
            auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 2}},
            auth::Value{auth::Handle{eawr::script::foc::handle_type, 1}}});
        if (!made) return made;
        return eawr::core::Result<auth::ValueList>::success({std::get<std::vector<auth::Value>>(made.value().front().data).front()});
    }));
    require(scripts.register_binding("All", [](auth::BindingContext& context, const auth::ValueList& arguments) {
        return context.query_immediate("galactic.object_find_all", arguments);
    }));
    require(scripts.register_binding("Remove", [](auth::BindingContext& context, const auth::ValueList& arguments) {
        return context.apply_immediate("galactic.object_despawn", arguments);
    }));
    require(scripts.set_immediate_effect_host(host, 1));
    require(scripts.create_instance(7, "Find.lua"));
    auth::ServiceOptions options; options.time_tick = 1;
    const auto report = take(scripts.service(executor, options));
    expect(report.diagnostics.empty(), "a step's own spawn is found at once"
        + (report.diagnostics.empty() ? std::string{} : ": " + report.diagnostics.front().message));
}

// WGCH-223 (#8793): a story script's galactic Activate_Ability deploys each ship of a fleet in orbit (of the named type),
// journals one deploy per ship and replays from the journal; a unit that is not at a planet is a script error.
void world_script_activate_ability() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticWorldImmediateRules rules;
    campaign::add_galactic_activate_ability_rule(rules);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    const auto object = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}; };
    std::size_t ships = 0, of_type = 0;
    gc::TypeId type{};
    for (const auto& fleet : world.snapshot()->fleets()) if (fleet.id == 10)
        for (const auto& member : fleet.members) {
            ++ships;
            for (const auto& actor : world.snapshot()->actor_records()) if (actor.id == member.id) {
                if (!type) type = actor.original_type;
                if (actor.original_type == type) ++of_type;
            }
        }
    expect(ships > 0 && of_type > 0, "the fixture fleet has ships");
    const auto deploys = [&] {
        std::size_t count = 0;
        for (const auto& effect : world.record().native_effects) if (effect.kind == gc::NativeEffectKind::script_deploy) ++count;
        return count;
    };
    auto batch = take(host->capture());
    const auto nowhere = take(batch->apply("galactic.story_activate_ability", {object(999999)}));
    expect(nowhere.size() == 1 && std::get_if<std::string>(&nowhere[0].data), "an object that is nowhere is answered with a warning");
    // GA-06: the contested-space flag on an object without a destruction ability keeps and journals nothing.
    take(batch->apply("galactic.story_contested_check", {object(10), auth::Value{false}}));
    take(batch->apply("galactic.story_activate_ability", {object(10)}));
    take(batch->apply("galactic.story_activate_ability",
        {object(10), auth::Value{auth::Handle{eawr::script::foc::handle_type, type}}}));
    require(host->publish(std::move(batch)));
    expect(deploys() == ships + of_type, "one journaled deploy for each ship, and for each ship of the named type");
    auto replayed = take(gc::GalacticSession::from_replay(world.record()));
    require(replayed.replay_native_barrier(executor));
    expect(replayed.canonical_state_bytes() == world.canonical_state_bytes(), "the script deploys replay from the journal");
}

// IB1: Find_All_Objects_Of_Type reads an index of the published world. Its answer is the full view's (every world actor without
// what the batch removed, plus what it created, newest first) after spawns, despawns and an owner change of the same step, and
// after publication; it pays for the rows it visited, on every worker count.
void world_script_find_all_index_matches_full_view() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    using Placement = gc::GalacticSession::NativeForcePlacement;
    const auto handle = [](std::uint32_t kind, std::uint64_t id) { return auth::Value{auth::Handle{kind, id}}; };
    const auto object = [&](std::uint64_t id) { return handle(eawr::script::foc::handle_game_object, id); };
    const auto type = [&](std::uint64_t id) { return handle(eawr::script::foc::handle_type, id); };
    const auto side = [&](std::uint64_t id) { return handle(eawr::script::foc::handle_player, id); };
    const auto ids = [](const auth::ValueList& answer) {
        std::vector<std::uint64_t> found;
        for (const auto& row : std::get<std::vector<auth::Value>>(answer.front().data))
            found.push_back(std::get<auth::Handle>(row.data).id);
        return found;
    };
    std::vector<std::vector<std::uint64_t>> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        const auto catalog = std::make_shared<const campaign::GalacticObjectQueryCatalog>(take(campaign::make_galactic_object_query_catalog(
            eawr::units::UnitTables{}, std::vector<std::pair<std::string, gc::TypeId>>{{"One", 1}, {"Two", 2}, {"Three", 3}})));
        campaign::GalacticWorldImmediateRules rules;
        rules.placement = [](const auto& request, const auto& view, auto first) {
            Placement result; result.next_id = first + 1;
            result.special_control = view.presence.special_control;
            result.structures.push_back({first, 1, request.player, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
            gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
            actor.owner = request.player; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
            result.originals.push_back(actor);
            return eawr::core::Result<Placement>::success(std::move(result));
        };
        campaign::add_galactic_object_world_rules(rules, catalog, executor);
        campaign::add_galactic_owner_rule(rules);
        // The full view, built the slow way, for comparison.
        rules.queries.emplace("test.full_view", [catalog, &executor](const campaign::GalacticWorldBatch& batch, const auth::ValueList& args) {
            std::map<eawr::sim::EntityId, gc::CensusObject> view;
            const auto snapshot = batch.world().snapshot();
            for (const auto& actor : snapshot->actor_records())
                if (!batch.shadow().script_removed(actor.id)) view.emplace(actor.id, actor);
            for (const auto& change : batch.shadow().actor_changes())
                if (!batch.shadow().script_removed(change.actor))
                    if (const auto* actor = batch.shadow().created_object(change.actor)) view.insert_or_assign(actor->id, *actor);
            std::vector<gc::CensusObject> actors;
            for (const auto& [id, actor] : view) actors.push_back(actor);
            return campaign::query_galactic_object_view("galactic.object_find_all", args, actors, *catalog, executor);
        });
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        const std::vector<auth::ValueList> filters{{type(1)}, {type(2)}, {type(3)}, {side(1)}, {side(2)}, {side(3)},
            {type(1), side(1)}, {type(1), side(2)}, {side(2), type(2)}};
        std::vector<std::vector<std::uint64_t>> answers;
        const auto check = [&](auto& batch, const char* when) {
            for (const auto& filter : filters) {
                const auto indexed = ids(take(batch->query("galactic.object_find_all", filter)));
                const auto visited = batch->take_query_work();
                expect(indexed == ids(take(batch->query("test.full_view", filter))),
                    (std::string("IB1 the indexed answer is the full view's ") + when).c_str());
                expect(visited <= (1 + world.snapshot()->actor_records().size() + 16) * auth::host_record_visit_units,
                    "IB1 the query pays for the rows it visited, not for a copy of the world");
                answers.push_back(indexed);
                // IB4: Find_First_Object reads the same view: the newest of the type, or nothing.
                if (filter.size() == 1 && std::get<auth::Handle>(filter.front().data).kind == eawr::script::foc::handle_type) {
                    const auto first = take(batch->query("galactic.first_object_of_type", filter));
                    expect(indexed.empty() ? first.empty()
                               : first.size() == 1 && std::get<auth::Handle>(first.front().data).id == indexed.front(),
                        (std::string("IB4 the first object of a type is the newest of the full view ") + when).c_str());
                    static_cast<void>(batch->take_query_work());
                }
            }
        };
        auto step = take(host->capture());
        check(step, "before any write");
        const auto made = take(step->apply("galactic.spawn_unit", {side(1), object(2), type(1)}));
        const auto born = std::get<auth::Handle>(std::get<std::vector<auth::Value>>(made.front().data).front().data).id;
        const auto listed = ids(take(step->query("galactic.object_find_all", {type(1)})));
        expect(!listed.empty() && listed.front() == born, "IB1 this step's spawn is listed first");
        check(step, "after a spawn");
        take(step->apply("galactic.object_despawn", {object(20)}));
        check(step, "after a despawn");
        take(step->apply("galactic.story_change_owner", {object(2), side(2)}));
        check(step, "after an owner change");
        {   // IB5: what a find-all kept of this batch is not shared with a copy that writes, nor lost to the copy
            auto copy = step->clone();
            take(copy->apply("galactic.spawn_unit", {side(1), object(2), type(1)}));
            check(copy, "in a copy that spawned");
            take(copy->apply("galactic.object_despawn", {object(21)}));
            check(copy, "in a copy that despawned");
            check(step, "in the batch the copy came from");
        }
        take(step->apply("galactic.spawn_unit", {side(2), object(2), type(1)}));
        take(step->apply("galactic.object_despawn", {object(born)}));
        check(step, "after a spawn and the first spawn's despawn");
        require(host->publish(std::move(step)));
        auto next = take(host->capture());
        check(next, "after publication");
        if (reference.empty()) reference = std::move(answers);
        else expect(answers == reference, "IB1 the answers are the same on 1, 2, 4 and 8 workers");
    }
}

// #9050: a Lua binding error names the script and line. RS-01, L-61: an invalid object query is a script error that answers nil;
// the thread runs on, a later Lua operation on that nil faults it rather than crashing the host, and the script then ends.
void world_script_error_names_script_and_line() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticWorldImmediateRules rules;
    rules.credit_multipliers.emplace(1, f(1));
    rules.ai_players.insert(1);
    campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    auth::SessionConfig config; config.galactic_clock = true; config.retire_on_lua_error = false;
    auth::ModuleManifest modules;
    require(modules.add("Orbital_Standin.lua", R"LUA(
function main()
    Find_Object_Type(nil)
end
Create_Thread('main')
)LUA"));
    require(modules.add("Missing_Dummy.lua", R"LUA(
function main()
    local stand_in = Find_All_Objects_Of_Type(nil)
    if stand_in ~= nil then error('invalid filter must answer nil') end
    for _, unit in pairs(stand_in) do end
end
Create_Thread('main')
)LUA"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
    require(campaign::register_galactic_object_bindings(scripts, {}));
    require(scripts.set_immediate_effect_host(host, 2));
    require(scripts.create_instance(7, "Orbital_Standin.lua"));
    auth::ServiceOptions options; options.time_tick = 1;
    const auto report = take(scripts.service(executor, options));
    expect(report.diagnostics.size() == 1 && report.diagnostics.front().message.find("ORBITAL_STANDIN.LUA:3") != std::string::npos,
        "a hard binding error identifies the script and call line");
    require(scripts.create_instance(8, "Missing_Dummy.lua"));
    options.time_tick = 2;
    const auto missing = take(scripts.service(executor, options));
    const auto reported = std::count_if(missing.diagnostics.begin(), missing.diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.code == auth::codes::invalid_request
            && diagnostic.message.find("FindAllObjectsOfType -- unknown filter parameter 1.") != std::string::npos;
    });
    const auto failure = std::count_if(missing.diagnostics.begin(), missing.diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.code != auth::codes::invalid_request && diagnostic.message.find("MISSING_DUMMY.LUA:5") != std::string::npos;
    });
    const auto& removed = missing.removed_instances;
    expect(reported == 1 && failure == 1 && scripts.retired_instances().empty()
            && std::find(removed.begin(), removed.end(), 8) != removed.end(),
        "an invalid filter is a script error that answers nil; the pairs call after it ends the thread, and the script ends (L-61)");
}

// #6704: a scripted Despawn runs the same removal commit as a battle casualty, at any barrier. Whatever it removes must leave
// no row behind that still names the actor (a landed surface force, the observer's reference to it, the planet's landed count,
// a fleet member), and the journal replay and a checkpoint round trip must land on the same bytes, on 1/2/4/8 workers.
void script_despawn_leaves_no_dangling_rows() {
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto dangling = [](const gc::GalacticSession& world) {
        std::vector<std::string> found;
        const auto snapshot = world.snapshot();
        std::set<eawr::sim::EntityId> live;
        for (const auto& actor : snapshot->actor_records()) live.insert(actor.id);
        if (const auto* control = snapshot->control()) for (const auto& planet : control->planets) {
            for (const auto& force : planet.landed) if (!live.contains(force.id))
                found.push_back("landed " + std::to_string(force.id) + " on planet " + std::to_string(planet.planet));
            for (const auto& entry : planet.ground_layout) if (!live.contains(entry.object))
                found.push_back("ground layout " + std::to_string(entry.object));
        }
        const auto observer = snapshot->observer();
        if (observer) for (const auto& planet : observer->planets)
            for (const auto& transport : planet.landed_transports) if (!live.contains(transport.id))
                found.push_back("observer landed " + std::to_string(transport.id));
        const auto production = snapshot->production();
        if (production) if (const auto* control = snapshot->control())
            for (const auto& planet : production->planets) {
                const auto at = std::find_if(control->planets.begin(), control->planets.end(),
                    [&](const auto& row) { return row.planet == planet.planet; });
                if (at != control->planets.end() && planet.landed_transports != static_cast<std::int64_t>(at->landed.size()))
                    found.push_back("landed count of planet " + std::to_string(planet.planet));
            }
        for (const auto& fleet : snapshot->fleets()) for (const auto& member : fleet.members) if (!live.contains(member.id))
            found.push_back("fleet " + std::to_string(fleet.id) + " member " + std::to_string(member.id));
        return found;
    };
    struct Case { const char* name; eawr::sim::EntityId actor; };
    // 51: a landed transport of player 1 on planet 2 (the surface force row); 20: a member of a fleet in orbit; 22: the only member
    // of fleet 11 (the fleet leaves with it).
    const std::array<Case, 3> cases{{{"landed surface force", 51}, {"fleet member", 20}, {"last fleet member", 22}}};
    // The removal at the start of the match and after a completed tick (scripts run in the world service of a completed tick).
    for (const auto& scenario : cases) for (const unsigned steps : {0U, 1U}) {
        std::vector<std::uint8_t> reference_state;
        std::optional<gc::GalacticReplay> reference_record;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = take(gc::GalacticSession::create(native_control_fixture()));
            for (unsigned step = 0; step < steps; ++step) static_cast<void>(take(world.step(executor)));
            const auto& records = world.snapshot()->actor_records();
            if (steps && std::none_of(records.begin(), records.end(), [&](const auto& actor) { return actor.id == scenario.actor; })) {
                // The first tick's services already retired this fixture actor; the start-of-match case above covers it.
                std::cout << "#6704 note: " << scenario.name << " is gone after " << steps << " tick(s); not despawned" << std::endl;
                break;
            }
            require(world.despawn_script_object(scenario.actor));
            const auto message = [&](const char* what) {
                return std::string("#6704 ") + scenario.name + " after " + std::to_string(steps) + " tick(s): " + what;
            };
            expect(std::none_of(world.snapshot()->actor_records().begin(), world.snapshot()->actor_records().end(),
                [&](const auto& actor) { return actor.id == scenario.actor; }), message("the actor is gone"));
            const auto left = dangling(world);
            expect(left.empty(), message(left.empty() ? "no row names the removed actor" : ("a row still names it: " + left.front()).c_str()));
            auto replay = take(gc::GalacticSession::from_replay(world.record()));
            for (unsigned step = 0; step < steps; ++step) static_cast<void>(take(replay.step(executor)));
            require(replay.replay_native_barrier(executor));
            expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), message("the journal replays to the same world"));
            expect(dangling(replay).empty(), message("the replayed world has no dangling row either"));
            const auto saved = take(world.save_checkpoint_state());
            // A direct restore adopts the recording the session was built from as its applied journal.
            auto restored = take(gc::GalacticSession::from_replay(world.record()));
            require(restored.load_checkpoint_state(saved));
            expect(restored.canonical_state_bytes() == world.canonical_state_bytes(), message("a checkpoint round trip lands on the same bytes"));
            if (reference_state.empty()) { reference_state = world.canonical_state_bytes(); reference_record.emplace(world.record()); }
            expect(world.canonical_state_bytes() == reference_state && world.record() == *reference_record,
                message("the world and its journal are equal on 1/2/4/8 workers"));
        }
    }
}

    // Fleet 10 holds ships 20 (type 1) and transports 21, 31 (type 2); fleet 11 holds transport 22. Each transport's cargo is
    // added here: 61 and 62 in 21, 63 in 22 (the only member of fleet 11); type 1 is the dummy's type.
    // The transports' original type is the company type 3 (transport type 2, content type 1), as the creation path records it;
    // with `company` false it is the plain transport type 2, which is not a company.
gc::GalacticSetup emptied_company_fixture(bool company, bool nested = false, bool dead_row = false) {
        auto config = native_force_fixture();
        for (auto& row : config.production->nested_creation->types) {
            if (row.type == 2) row.role = gc::NestedCreationRole::transport;
            if (row.type == 3) { row.role = gc::NestedCreationRole::company; row.transport = 2; row.members = {1}; }
        }
        for (auto& row : config.census->types) if (row.type == 3) { row.company = true; row.transport = 2; row.members = {1, 2}; }
        if (company) for (auto& actor : config.census->objects) if (actor.id == 21 || actor.id == 22) actor.original_type = 3;
        const auto add = [&](eawr::sim::EntityId id, eawr::sim::EntityId container) {
            gc::CensusObject actor; actor.id = id; actor.original_type = actor.current_type = 1; actor.owner = 1; actor.planet = 2;
            actor.container = container; actor.combat_role = gc::ActorCombatRole::ordinary;
            config.census->objects.push_back(actor);
            for (auto& row : config.movement->contents) if (row.container == container) row.children.push_back({id, 1});
        };
        add(61, 21); add(62, 21); add(63, 22);
        std::sort(config.census->objects.begin(), config.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        if (nested) {
            // A company landing craft 64 inside transport 21, carrying dummy 65 (the contents row of 21 lists it as a type-2 child).
            gc::CensusObject inner; inner.id = 64; inner.original_type = 3; inner.current_type = 2; inner.owner = 1; inner.planet = 2;
            inner.container = 21; inner.combat_role = gc::ActorCombatRole::transport;
            gc::CensusObject dummy = inner; dummy.id = 65; dummy.original_type = dummy.current_type = 1; dummy.container = 64;
            dummy.combat_role = gc::ActorCombatRole::ordinary;
            config.census->objects.push_back(inner); config.census->objects.push_back(dummy);
            for (auto& row : config.movement->contents) if (row.container == 21) row.children.push_back({64, 2});
            config.movement->contents.push_back({64, {{65, 1}}});
            std::sort(config.census->objects.begin(), config.census->objects.end(), [](const auto& x, const auto& y) { return x.id < y.id; });
            std::sort(config.movement->contents.begin(), config.movement->contents.end(), [](const auto& x, const auto& y) { return x.container < y.container; });
        }
        if (dead_row) {
            // A destroyed row 66 that still names transport 21 as its container (not in the live contents).
            gc::CensusObject gone; gone.id = 66; gone.original_type = gone.current_type = 1; gone.owner = 1; gone.planet = 2;
            gone.container = 21; gone.combat_role = gc::ActorCombatRole::ordinary; gone.dead = true;
            config.census->objects.push_back(gone);
            std::sort(config.census->objects.begin(), config.census->objects.end(), [](const auto& x, const auto& y) { return x.id < y.id; });
        }
        return config;
}

// #8552: a company's dummy despawned by its script leaves its transport empty; retail destroys an emptied transport, and the
// planet's space panel would list the leftover as the company type (the Governors' Palace icon). The emptied company transport
// leaves with its last content and takes its outer fleet when nothing else is in it; a transport that still carries something,
// a container that is not a company transport, and a journal written before the rule are untouched.
void script_despawn_removes_emptied_company_transport() {
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto fixture = [](bool company) { return emptied_company_fixture(company); };
    const auto has = [](const gc::GalacticSession& world, eawr::sim::EntityId id) {
        const auto records = world.snapshot()->actor_records();
        return std::any_of(records.begin(), records.end(), [&](const auto& actor) { return actor.id == id; });
    };
    const auto in_fleet = [](const gc::GalacticSession& world, eawr::sim::EntityId id) {
        for (const auto& fleet : world.snapshot()->fleets())
            for (const auto& member : fleet.members) if (member.id == id) return true;
        return false;
    };
    const auto fleet_exists = [](const gc::GalacticSession& world, gc::FleetId id) {
        const auto fleets = world.snapshot()->fleets();
        return std::any_of(fleets.begin(), fleets.end(), [&](const auto& fleet) { return fleet.id == id; });
    };
    std::vector<std::uint8_t> reference_state;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(fixture(true)));
        expect(has(world, 21) && has(world, 61) && has(world, 62), "#8552 fixture: the transport carries two dummies");
        // The first dummy: the transport still carries the second.
        require(world.despawn_script_object(61));
        expect(!has(world, 61) && has(world, 21) && in_fleet(world, 21), "#8552 a transport that still carries something stays");
        // The last dummy: the emptied company transport goes, its fleet keeps the other members.
        require(world.despawn_script_object(62));
        expect(!has(world, 62) && !has(world, 21) && !in_fleet(world, 21), "#8552 the emptied company transport leaves with its last content");
        expect(has(world, 20) && has(world, 31) && fleet_exists(world, 10), "#8552 the fleet keeps its other members");
        // The only member: the fleet leaves with the transport, so the orbit lists nothing.
        require(world.despawn_script_object(63));
        expect(!has(world, 22) && !fleet_exists(world, 11), "#8552 an emptied company transport that was its fleet's only member takes the fleet");
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), "#8552 the journal replays to the same world");
        const auto saved = take(world.save_checkpoint_state());
        auto restored = take(gc::GalacticSession::from_replay(world.record()));
        require(restored.load_checkpoint_state(saved));
        expect(restored.canonical_state_bytes() == world.canonical_state_bytes(), "#8552 a checkpoint round trip lands on the same bytes");
        if (reference_state.empty()) reference_state = world.canonical_state_bytes();
        expect(world.canonical_state_bytes() == reference_state, "#8552 the world is equal on 1/2/4/8 workers");
    }
    {
        // A container that is not a company transport keeps its retail behaviour (nothing removes it).
        eawr::platform::ThreadWorkerAdapter executor(1);
        auto world = take(gc::GalacticSession::create(fixture(false)));
        require(world.despawn_script_object(61)); require(world.despawn_script_object(62));
        expect(has(world, 21) && in_fleet(world, 21), "#8552 only a company transport is removed when emptied");
    }
    {
        // A journal written before the rule (the eight-byte entry) replays without it: such a save keeps reconstructing the
        // world it saved, shell included.
        eawr::platform::ThreadWorkerAdapter executor(1);
        auto world = take(gc::GalacticSession::create(fixture(true)));
        require(world.despawn_script_object(61)); require(world.despawn_script_object(62));
        auto record = world.record();
        std::size_t legacy = 0;
        for (auto& effect : record.native_effects) if (effect.kind == gc::NativeEffectKind::object_despawn && effect.payload.size() == 9) {
            effect.payload.resize(8); ++legacy;
        }
        expect(legacy == 2, "#8552 each journaled despawn carries the rule flag");
        auto old_replay = take(gc::GalacticSession::from_replay(record));
        require(old_replay.replay_native_barrier(executor));
        expect(has(old_replay, 21) && !has(old_replay, 62), "#8552 an eight-byte journal entry replays the earlier removal (shell stays)");
    }
}

// #8552: the game path of the same rule. A script's Despawn stages in the shadow (stage_script_removal), is validated by the
// commit overlay and lands in the commit; the three must agree on which actors leave. The private batch view (object_valid) shows
// the emptied transports as gone before the publish, and the published world matches it, for the nested case in either order,
// with an AI actor-change filter that drops the removed rows' notifications, on 1/2/4/8 workers.
void script_batch_despawn_removes_emptied_company_transports() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    struct Order { const char* name; std::vector<eawr::sim::EntityId> steps; bool inner_goes, outer_goes; };
    // 21 carries 61, 62 and the inner company transport 64 (carrying 65).
    const std::array<Order, 4> orders{{
        {"inner dummy only: inner transport leaves, the outer keeps its dummies", {65}, true, false},
        {"inner dummy first, then both outer dummies: both transports leave", {65, 61, 62}, true, true},
        {"outer dummies first, then the inner dummy: both transports leave", {61, 62, 65}, true, true},
        {"one outer dummy and the inner dummy: the outer keeps the other", {61, 65}, true, false},
    }};
    std::vector<std::uint8_t> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto& order : orders) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(emptied_company_fixture(true, true)));
        std::vector<gc::GalacticSession::NativeActorChange> delivered;
        world.set_native_actor_changes_handler([&](const auto&, auto changes) {
            delivered.insert(delivered.end(), changes.begin(), changes.end());
            return eawr::core::Result<void>::success();
        });
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        rules.ai_players.insert(1);
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        auto batch = take(host->capture());
        const auto handle = [](eawr::sim::EntityId id) { return auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}; };
        const auto valid = [&](eawr::sim::EntityId id) {
            const auto rows = take(batch->query("galactic.object_valid", {handle(id)}));
            return rows.size() == 1 && std::get<bool>(rows.front().data);
        };
        for (const auto id : order.steps) require(batch->apply("galactic.object_despawn", {handle(id)}));
        const std::string name = std::string("#8552 batch: ") + order.name + " (" + std::to_string(workers) + " workers)";
        expect(valid(64) == !order.inner_goes && valid(21) == !order.outer_goes && valid(22),
            (name + ": the private view agrees with the rule").c_str());
        require(host->publish(std::move(batch)));
        const auto present = [&](eawr::sim::EntityId id) {
            const auto records = world.snapshot()->actor_records();
            return std::any_of(records.begin(), records.end(), [&](const auto& actor) { return actor.id == id; });
        };
        expect(present(64) == !order.inner_goes && present(21) == !order.outer_goes && present(22) && present(31),
            (name + ": the published world agrees with the private view").c_str());
        expect(present(20) && present(31), (name + ": the rest of the fleet stays").c_str());
        // The AI is told about the removed transports, and never about a kept one.
        const auto lost = [&](eawr::sim::EntityId id) {
            return std::any_of(delivered.begin(), delivered.end(), [&](const auto& row) {
                return row.actor == id && row.kind == gc::GalacticSession::NativeActorChange::Kind::lost; });
        };
        expect(lost(64) == order.inner_goes && lost(21) == order.outer_goes, (name + ": loss notices match the removals").c_str());
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), (name + ": the journal replays to the same world").c_str());
        if (&order == &orders[1]) {
            if (reference.empty()) reference = world.canonical_state_bytes();
            expect(world.canonical_state_bytes() == reference, (name + ": equal on 1/2/4/8 workers").c_str());
        }
    }
}

// (legacy #8552) A dead row inside a company transport is not contents: the transport still leaves with its last live content,
// and the dead row leaves with it, so no actor row keeps a container naming a removed actor. Same on the batch path (shadow,
// overlay, commit) and the replayer path, on 1/2/4/8 workers.
void script_despawn_takes_dead_rows_of_emptied_transport() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto present = [](const gc::GalacticSession& world, eawr::sim::EntityId id) {
        const auto records = world.snapshot()->actor_records();
        return std::any_of(records.begin(), records.end(), [&](const auto& actor) { return actor.id == id; });
    };
    // A row whose container is a removed transport (21) is the dangling case this guards.
    const auto names_removed = [&](const gc::GalacticSession& world) {
        const auto records = world.snapshot()->actor_records();
        return std::any_of(records.begin(), records.end(), [](const auto& actor) { return actor.container == 21; });
    };
    std::vector<std::uint8_t> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(emptied_company_fixture(true, false, true)));
        expect(present(world, 66), "(legacy #8552) dead-row fixture: the dead row names transport 21");
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        rules.ai_players.insert(1);
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        auto batch = take(host->capture());
        const auto handle = [](eawr::sim::EntityId id) { return auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}; };
        require(batch->apply("galactic.object_despawn", {handle(61)}));
        require(batch->apply("galactic.object_despawn", {handle(62)}));
        const auto valid = take(batch->query("galactic.object_valid", {handle(21)}));
        expect(valid.size() == 1 && !std::get<bool>(valid.front().data),
            "(legacy #8552) the private view: a dead row does not keep the emptied transport");
        require(host->publish(std::move(batch)));
        expect(!present(world, 21) && !present(world, 66) && !names_removed(world),
            "(legacy #8552) batch: the emptied transport and its dead row leave; no row names the removed container");
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), "(legacy #8552) batch: the journal replays to the same world");
        if (reference.empty()) reference = world.canonical_state_bytes();
        expect(world.canonical_state_bytes() == reference, "(legacy #8552) batch: equal on 1/2/4/8 workers");
        auto direct = take(gc::GalacticSession::create(emptied_company_fixture(true, false, true)));
        require(direct.despawn_script_object(61)); require(direct.despawn_script_object(62));
        expect(!present(direct, 21) && !present(direct, 66) && !names_removed(direct),
            "(legacy #8552) replayer path: the emptied transport and its dead row leave");
    }
}

// The commit of a removal batch is all-or-nothing: a journal that cannot take the batch's entries in order is refused before
// the first credit, force or removal reaches the world, and the session stays playable.
void world_script_despawn_is_atomic() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    std::vector<gc::GalacticSession::NativeActorChange> delivered;
    world.set_native_actor_changes_handler([&](const auto&, auto changes) {
        delivered.insert(delivered.end(), changes.begin(), changes.end());
        return eawr::core::Result<void>::success();
    });
    campaign::GalacticWorldImmediateRules rules;
    rules.credit_multipliers.emplace(1, f(1));
    rules.ai_players.insert(1);
    campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    // The journal's last entry is a world-service one at the current tick: a barrier-phase entry would rewind it, the
    // same class of failure as a full journal or an oversized payload, which the apply step used to hit mid-batch.
    require(world.append_native_effect(gc::NativeEffectKind::cash, {}, gc::NativeEffectPhase::world_service));
    const auto before = take(world.save_checkpoint_state());
    const auto journal_before = world.native_effects().size();
    const auth::Value player{auth::Handle{eawr::script::foc::handle_player, 1}};
    const auth::Value object{auth::Handle{eawr::script::foc::handle_game_object, 20}};
    auto batch = take(host->capture());
    require(batch->apply("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(50))}));
    require(batch->apply("galactic.object_despawn", {object}));
    expect(!host->publish(std::move(batch)), "a removal batch the journal cannot take is refused at publication");
    expect(take(world.save_checkpoint_state()) == before && world.native_effects().size() == journal_before
        && world.snapshot()->player_economy()->players.front().credits == f(100) && delivered.empty()
        && std::any_of(world.snapshot()->actor_records().begin(), world.snapshot()->actor_records().end(),
            [](const auto& actor) { return actor.id == 20; }),
        "a refused removal batch leaves credits, actors, journal and notifications untouched");
    // The refusal is a diagnostic, not a failed match: an equivalent batch on a clean journal still publishes.
    auto fresh = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticWorldImmediateRules fresh_rules;
    fresh_rules.credit_multipliers.emplace(1, f(1));
    campaign::add_galactic_object_world_rules(fresh_rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto fresh_host = campaign::make_galactic_world_immediate_host(fresh, std::move(fresh_rules), 32);
    auto accepted = take(fresh_host->capture());
    require(accepted->apply("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(50))}));
    require(accepted->apply("galactic.object_despawn", {object}));
    require(accepted->apply("galactic.object_despawn", {object}));
    require(fresh_host->publish(std::move(accepted)));
    const auto despawns = std::count_if(fresh.native_effects().begin(), fresh.native_effects().end(),
        [](const auto& effect) { return effect.kind == gc::NativeEffectKind::object_despawn; });
    expect(despawns == 1 && std::none_of(fresh.snapshot()->actor_records().begin(), fresh.snapshot()->actor_records().end(),
            [](const auto& actor) { return actor.id == 20; }),
        "a duplicate despawn of one actor in a batch is journaled and applied once");
}

// The one result a force step reads from constructed state is a placed fleet's combat-skip facts. A fleet that names a
// payload the placement never built used to fail inside the apply loop, after the earlier steps of the batch had landed.
// It is now refused before the first mutation: no credit, actor, fleet, control, production, journal or AI notification of
// the batch reaches the world, the session is not poisoned, and a clean batch still publishes afterwards.
void world_script_force_failure_is_atomic() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto config = native_force_fixture();
    config.production->fleet_blockers.emplace();
    auto world = take(gc::GalacticSession::create(config));
    std::vector<gc::GalacticSession::NativeActorChange> delivered;
    world.set_native_actor_changes_handler([&](const auto&, auto changes) {
        delivered.insert(delivered.end(), changes.begin(), changes.end());
        return eawr::core::Result<void>::success();
    });
    bool broken = true;
    campaign::GalacticWorldImmediateRules rules;
    rules.credit_multipliers.emplace(1, f(1));
    rules.ai_players.insert(1);
    rules.placement = [&](const auto&, const auto& view, auto first) {
        Placement result; result.next_id = first + 2; result.special_control = view.presence.special_control;
        result.fleets.push_back({first, 1, 2, {{first + 1, 2}}});
        // A transport carries a payload table; the broken placement omits it, so the combat-skip read has no breakdown.
        if (!broken) result.contents.push_back({first + 1, {}});
        for (unsigned i = 0; i < 2; ++i) {
            gc::CensusObject actor; actor.id = first + i; actor.original_type = actor.current_type = i + 1;
            actor.owner = 1; actor.planet = 2; actor.container = i == 0 ? 2 : first;
            actor.combat_role = i == 1 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
            result.originals.push_back(actor);
        }
        return eawr::core::Result<Placement>::success(std::move(result));
    };
    campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    const auth::Value player{auth::Handle{eawr::script::foc::handle_player, 1}};
    const auth::Value planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
    const auth::Value type{auth::Handle{eawr::script::foc::handle_type, 2}};
    const auth::Value object{auth::Handle{eawr::script::foc::handle_game_object, 20}};
    const auto before = take(world.save_checkpoint_state());
    const auto before_canonical = world.canonical_state_bytes();
    const auto journal_before = world.native_effects().size();
    const auto next_before = world.next_entity_id();
    const auto fleets_before = world.snapshot()->fleets().size();
    auto batch = take(host->capture());
    require(batch->apply("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(50))}));
    take(batch->apply("galactic.spawn_unit", {player, planet, type}));
    require(batch->apply("galactic.object_despawn", {object}));
    // The batch passed staging and the world's own validation of every earlier step: only the force's read of its
    // fleet breakdown fails, and it is the apply step that reads it.
    const auto refused = host->publish(std::move(batch));
    expect(!refused && refused.error().message.find("actor_payload_unavailable") != std::string::npos,
        "a force whose fleet breakdown cannot be read is refused at publication with the combat-skip diagnostic");
    const auto rows = world.snapshot()->actor_records();
    expect(take(world.save_checkpoint_state()) == before && world.canonical_state_bytes() == before_canonical
        && world.native_effects().size() == journal_before && world.next_entity_id() == next_before
        && world.snapshot()->fleets().size() == fleets_before
        && world.snapshot()->player_economy()->players.front().credits == f(100) && delivered.empty()
        && std::any_of(rows.begin(), rows.end(), [](const auto& actor) { return actor.id == 20; })
        && std::none_of(rows.begin(), rows.end(), [&](const auto& actor) { return actor.id >= next_before; }),
        "a refused force batch leaves credits, fleets, registry, control, production, actors, journal and notifications untouched");
    // The refusal is a diagnostic: the session is not marked failed and an equivalent well-formed batch publishes.
    broken = false;
    auto retry = take(host->capture());
    require(retry->apply("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(50))}));
    take(retry->apply("galactic.spawn_unit", {player, planet, type}));
    require(retry->apply("galactic.object_despawn", {object}));
    require(host->publish(std::move(retry)));
    const auto after = world.snapshot()->actor_records();
    expect(world.snapshot()->player_economy()->players.front().credits == f(150)
        && std::none_of(after.begin(), after.end(), [](const auto& actor) { return actor.id == 20; })
        && world.snapshot()->fleets().size() == fleets_before + 1,
        "a refused force batch does not poison the session: the corrected batch applies in full");
}

// A full command journal ends a script's action, not the match: the world host refuses the action that would not fit, as an
// ordinary error for the calling script, and the session carries on. A batch whose entries no longer fit when it is
// published (the room changed after the actions were admitted) is refused before the first step, so it leaves no half
// publication and does not mark the session failed.
// WST-57: a story script's fleet Move_To and Invade through the story batch's verbs. Planets 1, 2 and 3 lie in a row (1 and 3 are
// not neighbours); player 1's fleet 10 waits at 1, and player 2's fleet 11 at 3, where player 1 has a potential conflict.
void world_script_fleet_move_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto object = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}; };
    const auto fixture = [] {
        auto config = native_force_fixture();
        config.fleets[0].orbit = 1;
        for (auto& actor : config.census->objects) if (actor.container == 10) actor.planet = 1;
        for (auto& record : config.observer->records) if (record.player == 1) record.discovered = true;
        for (auto& row : config.movement->access) if (row.player == 1 && row.planet == 3) row.potential_conflict = true;
        return config;
    };
    const auto fleet = [](const gc::GalacticSession& world, gc::FleetId id) -> std::optional<gc::Fleet> {
        for (const auto& row : world.snapshot()->fleets()) if (row.id == id) return row;
        return std::nullopt;
    };
    const auto conflict_at = [](const gc::GalacticSession& world, gc::FleetId id, gc::PlanetId planet) {
        const auto events = world.snapshot()->events();
        return std::any_of(events.begin(), events.end(), [&](const auto& event) {
            return event.kind == gc::GalacticEventKind::movement_conflict && event.subject == id && event.value == planet;
        });
    };
    bool pending{};
    const auto make_host = [&](gc::GalacticSession& world) {
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        campaign::add_galactic_despawn_rule(rules);
        campaign::add_galactic_fleet_move_rules(rules, [&pending] { return pending; });
        return campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    };
    // One story service: the verb on a fresh batch, published when it answers.
    const auto call = [&](auto& host, std::string_view verb, const auth::ValueList& args) {
        auto batch = take(host->capture());
        auto answer = batch->apply(verb, args);
        if (answer) require(host->publish(std::move(batch)));
        return answer;
    };
    const auto finished = [](const auth::ValueList& values) {
        const auto* flag = values.empty() ? nullptr : std::get_if<bool>(&values.front().data);
        return flag && *flag;
    };
    const auto warning = [](const auth::ValueList& values) {
        const auto* text = values.size() == 4 ? std::get_if<std::string>(&values[1].data) : nullptr;
        return text ? *text : std::string();
    };
    const auto faults = [](const auto& answer, std::string_view text) {
        return !answer && answer.error().message.find(text) != std::string::npos;
    };

    {   // The debug build's argument faults; a dead object answers nothing.
        auto world = take(gc::GalacticSession::create(fixture()));
        auto host = make_host(world);
        expect(faults(call(host, "galactic.story_move", {object(10)}), "Move_To -- invalid number of parameters.  Expected 1, got 0.")
            && faults(call(host, "galactic.story_move", {object(10), object(3), object(2)}), "Expected 1, got 2.")
            && faults(call(host, "galactic.story_move", {object(10), object(20)}), "Move_To -- invalid type for parameter 1.  Expected planet.")
            && faults(call(host, "galactic.story_move", {object(20), object(3)}), "Move_To -- this function is only valid on fleets.")
            && faults(call(host, "galactic.story_invade", {object(20)}), "Invade -- this function is only valid on fleets."),
            "WST-57 Move_To and Invade fault like the debug build on a bad argument count, a non-planet or a non-fleet");
        const auto before = world.canonical_state_bytes();
        expect(take(call(host, "galactic.story_move", {object(999), object(3)})).empty()
            && take(call(host, "galactic.story_invade", {object(999)})).empty() && world.canonical_state_bytes() == before,
            "WST-57 a dead object's Move_To and Invade answer nothing and order nothing");
        // Already at the destination: finished at set-up, no move order. The block re-enters the orbit once, without an enemy there
        // too (WST-132): the fleet goes to the end of the orbit list and the story hears of the link (WST-31).
        const auto journaled = world.native_effects().size();
        const auto here = take(call(host, "galactic.story_move", {object(10), object(1)}));
        const auto* handle = here.size() == 1 ? std::get_if<auth::Handle>(&here[0].data) : nullptr;
        expect(handle && handle->kind == campaign::handle_story_movement && handle->id == 10 && handle->aux == 0
            && finished(take(call(host, "galactic.story_move_poll", {here[0]}))) && fleet(world, 10)->orbit == 1 && !fleet(world, 10)->motion.transit,
            "WST-57 a fleet at its destination answers a finished block and moves nowhere");
        expect(world.native_effects().size() == journaled + 1 && world.native_effects().back().kind == gc::NativeEffectKind::orbit_recheck,
            "WST-132 a block that finishes at its destination re-enters the orbit once, without an enemy there too");
        // WST-133: an AI target stands for its planet; one that names no planet is refused like any non-planet.
        const auto aim = [](std::uint64_t id) { return auth::Value{auth::Handle{campaign::handle_story_ai_target, id}}; };
        {
            auto aimed_world = take(gc::GalacticSession::create(fixture()));
            auto aimed_host = make_host(aimed_world);
            const auto aimed = take(call(aimed_host, "galactic.story_move", {object(10), aim(3)}));
            const auto* aimed_block = aimed.size() == 1 ? std::get_if<auth::Handle>(&aimed[0].data) : nullptr;
            const auto leaving = fleet(aimed_world, 10);
            expect(aimed_block && aimed_block->kind == campaign::handle_story_movement && aimed_block->aux == 3
                && leaving && leaving->motion.transit && leaving->motion.transit->path == std::vector<gc::PlanetId>{1, 2},
                "WST-131 Move_To takes an AI target and orders the same first hop as for its planet");
            expect(faults(call(aimed_host, "galactic.story_move", {object(10), aim(20)}), "Move_To -- invalid type for parameter 1.  Expected planet."),
                "WST-131 an AI target that names no planet is a bad destination");
        }
        // No path: planet 3 undiscovered by the human mover.
        auto hidden = fixture();
        for (auto& record : hidden.observer->records) if (record.player == 1 && record.planet == 3) record.discovered = false;
        auto unseen = take(gc::GalacticSession::create(hidden));
        auto unseen_host = make_host(unseen);
        const auto lost = take(call(unseen_host, "galactic.story_move", {object(10), object(3)}));
        const auto* from = lost.size() == 4 ? std::get_if<auth::Handle>(&lost[2].data) : nullptr;
        const auto* to = lost.size() == 4 ? std::get_if<auth::Handle>(&lost[3].data) : nullptr;
        expect(warning(lost) == "no_path" && from && from->id == 1 && to && to->id == 3 && std::get<auth::Handle>(lost[0].data).aux == 0
            && !fleet(unseen, 10)->motion.transit,
            "WST-57 no path to the destination finishes the block at set-up with the debug build's warning and orders nothing");
    }

    {   // A fleet spawned earlier in the same step departs: its squadron's fighters are known to the hop's departure.
        using Placement = gc::GalacticSession::NativeForcePlacement;
        auto config = fixture();
        for (auto& row : config.movement->types) if (row.type == 3) row.squadron = true;
        auto world = take(gc::GalacticSession::create(config));
        const eawr::sim::InlineExecutor executor;
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        rules.placement = [](const auto&, const auto& view, auto first) {
            Placement result; result.next_id = first + 3; result.special_control = view.presence.special_control;
            result.fleets.push_back({first, 1, 1, {{first + 1, 3}}});
            result.contents.push_back({first + 1, {{first + 2, 1}}});
            for (unsigned i = 0; i < 3; ++i) {
                gc::CensusObject actor; actor.id = first + i; actor.original_type = actor.current_type = i == 1 ? 3 : 1;
                actor.owner = 1; actor.planet = 1; actor.container = i == 0 ? 1 : first + i - 1;
                actor.combat_role = gc::ActorCombatRole::ordinary;
                result.originals.push_back(actor);
            }
            return eawr::core::Result<Placement>::success(std::move(result));
        };
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        campaign::add_galactic_fleet_move_rules(rules, [] { return false; });
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        const auto first = world.next_entity_id();
        auto batch = take(host->capture());
        take(batch->apply("galactic.spawn_unit", {auth::Value{auth::Handle{eawr::script::foc::handle_player, 1}}, object(1),
            auth::Value{auth::Handle{eawr::script::foc::handle_type, 3}}}));
        const auto point = take(batch->query("galactic.story_fleet_position", {object(first)}));
        const auto coordinate = [&](std::size_t index) {
            return take(eawr::script::numeric::to_fixed(std::get<eawr::script::numeric::LuaNumber>(point.at(index).data)));
        };
        expect(point.size() == 3 && coordinate(0) == f(18) && coordinate(1) == f(10) && coordinate(2) == f(0)
            && take(batch->query("galactic.story_fleet_position", {object(first + 1)})).empty(),
            "a same-step story distance read sees the spawned fleet offset only on the shell");
        // GA-06: the batch knows where the new fleet, its member and an older object are; a dead object is nowhere.
        const auto place = [&](std::uint64_t id) -> std::int64_t {
            const auto answer = take(batch->query("galactic.story_object_planet", {object(id)}));
            const auto* where = answer.size() == 2 ? std::get_if<auth::Handle>(&answer[1].data) : nullptr;
            return answer.empty() ? -1 : where ? static_cast<std::int64_t>(where->id) : 0;
        };
        expect(place(first) == 1 && place(first + 1) == 1 && place(first + 2) == 1 && place(20) == 1 && place(999) == -1,
            "GA-06 the story batch answers the planet of an object spawned earlier in the same step");
        const auto moved = take(batch->apply("galactic.story_move", {object(first), object(3)}));
        expect(place(first) == 0, "GA-06 a fleet that left in the same step is at no planet");
        const auto* handle = moved.size() == 1 ? std::get_if<auth::Handle>(&moved[0].data) : nullptr;
        require(host->publish(std::move(batch)));
        const auto at = fleet(world, first);
        expect(handle && handle->aux == 3 && at && at->motion.transit && at->motion.transit->path == std::vector<gc::PlanetId>{1, 2},
            "WST-131 a fleet spawned earlier in the same step, a squadron in it, departs on its first hop");
    }

    std::vector<std::uint8_t> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        pending = false;
        auto world = take(gc::GalacticSession::create(fixture()));
        auto host = make_host(world);
        const auto moved = take(call(host, "galactic.story_move", {object(10), object(3)}));
        const auto* handle = moved.size() == 1 ? std::get_if<auth::Handle>(&moved[0].data) : nullptr;
        expect(handle && handle->kind == campaign::handle_story_movement && handle->id == 10 && handle->aux == 3,
            "WST-57 Move_To answers a block naming the fleet and its destination, without a warning");
        const auto block = moved.at(0);
        auto at = fleet(world, 10);
        expect(at && at->motion.transit && at->motion.transit->path == std::vector<gc::PlanetId>{1, 2},
            "WST-57 Move_To orders the first hop only, to the neighbour on the path");
        {
            const auto snapshot = world.snapshot();
            const auto position = [&](gc::PlanetId id) {
                for (const auto& planet : snapshot->planets()) if (planet.id == id) return planet.position;
                return eawr::sim::math::Vec3{};
            };
            expect(at && at->motion.transit && at->motion.position == position(1) && at->motion.transit->desired == position(2),
                "WGM-218 the block's hop leaves from the source planet's position and aims at the target planet's");
        }
        expect(world.native_effects().size() == 1 && world.native_effects().back().kind == gc::NativeEffectKind::fleet,
            "WST-57 the hop is journaled as one ordinary fleet entry");
        // Polls while the hop flies hold the block and order nothing.
        unsigned ticks{};
        while (fleet(world, 10)->motion.transit && ticks < 2000) {
            expect(!finished(take(call(host, "galactic.story_move_poll", {block}))), "WST-57 the block holds while its hop flies");
            require(world.step(executor)); ++ticks;
        }
        at = fleet(world, 10);
        expect(at && at->orbit == 2 && !at->motion.transit && world.native_effects().size() == 1,
            "WST-57 the fleet arrives at the first hop and nothing else was ordered on the way");
        // A battle pending anywhere holds the block at the hop; a save taken then resumes the hops.
        pending = true;
        expect(!finished(take(call(host, "galactic.story_move_poll", {block}))) && !fleet(world, 10)->motion.transit,
            "WST-57 a pending battle holds the block: the next hop waits");
        require(world.step(executor));
        expect(!finished(take(call(host, "galactic.story_move_poll", {block}))) && !fleet(world, 10)->motion.transit,
            "WST-57 the block keeps holding while the battle is pending");
        const auto saved = take(world.save_checkpoint_state());
        auto restored = take(gc::GalacticSession::from_replay(world.record()));
        require(restored.load_checkpoint_state(saved));
        auto restored_host = make_host(restored);
        pending = false;
        const auto run_out = [&](gc::GalacticSession& owner, auto& owner_host) {
            std::vector<std::vector<gc::PlanetId>> legs;
            bool arrived_in_conflict{};
            for (unsigned tick = 0; tick < 2000; ++tick) {
                const auto answer = take(call(owner_host, "galactic.story_move_poll", {block}));
                if (finished(answer)) break;
                if (const auto now = fleet(owner, 10); now && now->motion.transit && (legs.empty() || legs.back() != now->motion.transit->path))
                    legs.push_back(now->motion.transit->path);
                require(owner.step(executor));
                arrived_in_conflict = arrived_in_conflict || conflict_at(owner, 10, 3);
            }
            return std::pair{legs, arrived_in_conflict};
        };
        const auto [legs, arrived_in_conflict] = run_out(world, host);
        expect(legs == std::vector<std::vector<gc::PlanetId>>{{2, 3}} && fleet(world, 10)->orbit == 3,
            "WST-57 the battle over, the block orders the next hop and reaches the destination");
        expect(arrived_in_conflict, "WST-57 arriving at the destination with an enemy in orbit starts the space conflict");
        expect(!world.native_effects().empty() && world.native_effects().back().kind == gc::NativeEffectKind::orbit_recheck && conflict_at(world, 10, 3),
            "WST-57 the finished block re-enters the orbit: the journaled orbit test raises the battle there again");
        const auto [restored_legs, restored_conflict] = run_out(restored, restored_host);
        expect(restored_legs == legs && restored_conflict && restored.canonical_state_bytes() == world.canonical_state_bytes(),
            "WST-57 a save taken mid-flight resumes the same hops to the same world");
        {
            auto batch = take(host->capture());
            const auto answered = take(batch->query("galactic.story_move_fleet", {block}));
            const auto* result = answered.size() == 1 ? std::get_if<auth::Handle>(&answered[0].data) : nullptr;
            expect(result && result->kind == eawr::script::foc::handle_game_object && result->id == 10, "WST-57 the block's Result is the fleet");
        }
        if (reference.empty()) reference = world.canonical_state_bytes();
        else expect(world.canonical_state_bytes() == reference, "WST-57 the hops are equal on 1/2/4/8 workers");
    }

    {   // The fleet destroyed mid-flight ends the block, and its Result is nothing.
        auto world = take(gc::GalacticSession::create(fixture()));
        auto host = make_host(world);
        const auto block = take(call(host, "galactic.story_move", {object(10), object(3)})).at(0);
        const eawr::sim::InlineExecutor executor;
        require(world.step(executor));
        for (const auto member : {20U, 21U, 31U}) take(call(host, "galactic.object_despawn", {object(member)}));
        auto batch = take(host->capture());
        expect(!fleet(world, 10) && finished(take(batch->apply("galactic.story_move_poll", {block})))
            && take(batch->query("galactic.story_move_fleet", {block})).empty(),
            "WST-57 a destroyed fleet finishes its block, whose Result is nothing");
    }

    {   // WST-132: an orbital retreat finishes the block, whose Result is then nothing; a later Move_To is a new block.
        pending = false;
        auto world = take(gc::GalacticSession::create(fixture()));
        auto host = make_host(world);
        const eawr::sim::InlineExecutor executor;
        const auto block = take(call(host, "galactic.story_move", {object(10), object(3)})).at(0);
        for (unsigned tick = 0; fleet(world, 10)->motion.transit && tick < 2000; ++tick) require(world.step(executor));
        pending = true;
        expect(fleet(world, 10)->orbit == 2 && !finished(take(call(host, "galactic.story_move_poll", {block}))),
            "WST-132 the block holds at its first hop while a battle is pending");
        require(world.apply_retreat_return(1, 2, 1, false, std::vector<gc::FleetId>{10}));
        pending = false;
        const auto effects = world.native_effects().size();
        expect(fleet(world, 10)->retreats == 1 && fleet(world, 10)->motion.transit
            && fleet(world, 10)->motion.transit->path == std::vector<gc::PlanetId>{2, 1},
            "WST-132 the retreat sends the fleet away and counts it");
        const auto result = [&](const auth::Value& of) {
            auto batch = take(host->capture());
            return take(batch->query("galactic.story_move_fleet", {of}));
        };
        expect(finished(take(call(host, "galactic.story_move_poll", {block}))) && result(block).empty(),
            "WST-132 a retreat finishes the block at its next service, and its Result is nothing");
        for (unsigned tick = 0; fleet(world, 10)->motion.transit && tick < 2000; ++tick) require(world.step(executor));
        expect(finished(take(call(host, "galactic.story_move_poll", {block}))) && fleet(world, 10)->orbit == 1
            && world.native_effects().size() == effects,
            "WST-132 the finished block orders nothing: the fleet stays where it retreated to");
        const auto again = take(call(host, "galactic.story_move", {object(10), object(3)}));
        const auto* handle = again.size() == 1 ? std::get_if<auth::Handle>(&again[0].data) : nullptr;
        expect(handle && handle->aux == (3U | 1U << 24) && fleet(world, 10)->motion.transit
            && fleet(world, 10)->motion.transit->path == std::vector<gc::PlanetId>{1, 2},
            "WST-132 a Move_To after the retreat begins with the new count and orders its first hop");
        expect(!finished(take(call(host, "galactic.story_move_poll", {again.at(0)}))) && !result(again.at(0)).empty(),
            "WST-132 the new block holds while its hop flies, and its Result is the fleet");
        const auto saved = take(world.save_checkpoint_state());
        auto restored = take(gc::GalacticSession::from_replay(world.record()));
        require(restored.load_checkpoint_state(saved));
        expect(fleet(restored, 10) && fleet(restored, 10)->retreats == 1 && restored.canonical_state_bytes() == world.canonical_state_bytes(),
            "WST-132 the retreat count is saved with the fleet");
        for (unsigned tick = 0; fleet(world, 10)->motion.transit && tick < 2000; ++tick) require(world.step(executor));
        pending = true;
        expect(!finished(take(call(host, "galactic.story_move_poll", {again.at(0)}))), "WST-132 the new block holds at its hop");
        // WGM-99: with nowhere to go the fleet stays, and the retreat still ends the block.
        require(world.apply_retreat_return(1, 2, 2, false, std::vector<gc::FleetId>{10}));
        pending = false;
        expect(fleet(world, 10)->retreats == 2 && fleet(world, 10)->orbit == 2 && !fleet(world, 10)->motion.transit
            && finished(take(call(host, "galactic.story_move_poll", {again.at(0)}))) && !fleet(world, 10)->motion.transit,
            "WST-132 a retreat that cannot leave still finishes the block, which orders nothing");
    }

    {   // Invade answers what its order needs, the planet and all the fleet's transports; the debug build's warnings otherwise.
        auto world = take(gc::GalacticSession::create(fixture()));
        auto host = make_host(world);
        const auto own = take(call(host, "galactic.story_invade", {object(10)}));
        expect(own.size() == 1 && std::get<std::string>(own[0].data).find("not an enemy") != std::string::npos,
            "WST-57 Invade at the owner's own planet is the debug build's warning");
        auto enemy = fixture(); enemy.fleets[0].orbit = 3;
        for (auto& actor : enemy.census->objects) if (actor.container == 10) actor.planet = 3;
        auto hostile = take(gc::GalacticSession::create(enemy));
        auto hostile_host = make_host(hostile);
        const auto ordered = take(call(hostile_host, "galactic.story_invade", {object(10)}));
        const auto handle = [](const auth::Value& value) {
            const auto* at = std::get_if<auth::Handle>(&value.data);
            return at ? at->id : std::uint64_t{};
        };
        const auto* listed = ordered.size() == 2 ? std::get_if<std::vector<auth::Value>>(&ordered[1].data) : nullptr;
        expect(listed && listed->size() == 2 && handle(ordered[0]) == 3 && handle(listed->at(0)) == 21 && handle(listed->at(1)) == 31
            && hostile.native_effects().empty() && !hostile.pending_native_invasion(),
            "WST-57 Invade names its planet and the fleet's transports; the batch itself lands nothing");
        {   // Its journal entry is written by the ordered commit after the batch: the batch holds the room for it.
            const auto full = [](const auto& result) { return !result && result.error().message.find("journal is full") != std::string::npos; };
            auto listed_types = enemy; listed_types.production->technology_types = {{3, 0, false, false, {1}}};
            auto bounded = take(gc::GalacticSession::create(listed_types));
            auto bounded_host = make_host(bounded);
            bounded.set_command_journal_bound(1);
            auto batch = take(bounded_host->capture());
            expect(take(batch->apply("galactic.story_invade", {object(10)})).size() == 2, "WST-57 an Invade is admitted while the journal has room for it");
            auto copy = batch->clone();
            expect(full(batch->apply("galactic.story_invade", {object(10)})) && full(copy->apply("galactic.story_invade", {object(10)})),
                "WST-57 an Invade reserves its journal entry before the next action, in a copy of the batch too");
            require(bounded_host->publish(std::move(batch)));
            auto next = take(bounded_host->capture());
            expect(full(next->apply("galactic.story_invade", {object(10)})) && bounded.native_effects().empty(),
                "WST-57 the entry stays reserved after the batch until the landing is written");
            gc::GalacticSession::TechnologyWrite tech; // a script's Set_Tech_Level and Lock_Tech commit between the batch and the landing
            tech.player = 1; tech.target = 1; tech.maximum = gc::GalacticSession::TechnologyMaximum::raise_to_target;
            const auto levels = bounded.snapshot()->player_economy()->players;
            expect(bounded.native_journal_room() == 0 && full(bounded.apply_production_lock(gc::GalacticSession::script_tech_write(1, 3, false)))
                && bounded.native_effects().empty(), "WST-57 a script's type lock cannot spend the entry reserved for the landing");
            expect(full(bounded.set_technology(tech)) && bounded.native_effects().empty()
                && bounded.snapshot()->player_economy()->players == levels,
                "WST-57 a script's tech level cannot spend the entry reserved for the landing and changes nothing");
            expect(bool(campaign::land_scripted_invasion(bounded, 1, 3, std::vector<eawr::sim::EntityId>{21, 31}))
                && bounded.native_effects().size() == 1, "WST-57 the landing takes the entry reserved for it");
        }
        auto bare = enemy; for (auto& type : bare.fleet_control->types) type.transport = false;
        auto without = take(gc::GalacticSession::create(bare));
        auto without_host = make_host(without);
        const auto none = take(call(without_host, "galactic.story_invade", {object(10)}));
        expect(none.size() == 1 && std::get<std::string>(none[0].data) == "Invade -- fleet contains no land units.  Cannot initiate invasion",
            "WST-57 a fleet without transports is the debug build's warning");
    }

    {   // Story reward operation 8: Invade is the local player's order. Fleet 10 of player 1 orbits player 2's defended planet 2.
        using Units = std::vector<eawr::sim::EntityId>;
        auto config = native_control_fixture();
        config.planets[1].owner = 2; config.control->planets[1].ground_base = {2, 1};
        for (auto& row : config.observer->planets) if (row.planet == 2) row.current_owner = row.current_controller = 2;
        const Units transports{21, 31};
        const auto members = config.fleets[0].members;
        struct Told { gc::PlayerId owner{}; gc::PlanetId planet{}; Units transports; bool operator==(const Told&) const = default; };
        const auto listen = [](gc::GalacticSession& world, std::vector<Told>& told, bool takes) {
            world.set_landing_story_handler([&told, takes](const gc::GalacticSession::LandingStoryNotice& landing) {
                Told row{landing.owner, landing.planet, {}};
                for (const auto& transport : landing.transports) row.transports.push_back(transport.id);
                told.push_back(std::move(row));
                return eawr::core::Result<bool>::success(takes);
            });
        };
        const std::vector<Told> heard{{1, 2, transports}};
        const auto entry = [](std::uint64_t player, bool taken) { // the last byte: whether a plot took the landing over
            std::vector<std::uint8_t> bytes{8};
            for (const auto& [value, size] : {std::pair<std::uint64_t, unsigned>{player, 4}, {2, 8}, {2, 4}, {21, 8}, {31, 8}, {taken ? 1U : 0U, 1}})
                for (unsigned i = 0; i < size; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
            return bytes;
        };
        const auto journaled = [&](const gc::GalacticSession& world, std::uint64_t player, bool taken) {
            const auto effects = world.native_effects();
            return effects.size() == 1 && effects.back().kind == gc::NativeEffectKind::story_reward && effects.back().payload == entry(player, taken);
        };
        const auto replays = [&](const gc::GalacticReplay& recording, std::vector<Told>& told, bool takes) -> eawr::core::Result<gc::GalacticSession> {
            auto replayed = gc::GalacticSession::from_replay(recording);
            if (!replayed) return replayed;
            listen(replayed.value(), told, takes);
            replayed.value().set_native_effect_replayer(gc::NativeEffectKind::story_reward, [](auto& owner, const auto& effect, const auto&) {
                return campaign::replay_scripted_invasion(owner, effect);
            });
            const eawr::sim::InlineExecutor executor;
            if (auto barrier = replayed.value().replay_native_barrier(executor); !barrier) return eawr::core::Result<gc::GalacticSession>::failure(barrier.error());
            if (auto done = replayed.value().finish_native_replay(); !done) return eawr::core::Result<gc::GalacticSession>::failure(done.error());
            return replayed;
        };
        const auto recorded = [&](const gc::GalacticSession& world) { return take(gc::parse_replay(take(gc::write_replay(world.record())))); };

        // Nothing lands for another player's fleet, with no local player, without the queue's owner, or when a plot takes over.
        struct Case { const char* what; std::optional<gc::PlayerId> local; bool queue; bool takes; std::uint64_t written; };
        for (const auto& row : {Case{"another player's fleet", 2, true, false, 2}, Case{"no local player", std::nullopt, true, false, 0},
                 Case{"no owner for the queue", 1, false, false, 0}, Case{"a plot takes the landing over", 1, true, true, 1}}) {
            auto world = take(gc::GalacticSession::create(config));
            world.enable_native_invasions(row.queue); world.enable_conflict_requests(true);
            std::vector<Told> told, again;
            listen(world, told, row.takes);
            expect(!take(campaign::land_scripted_invasion(world, row.local, 2, transports)) && !world.pending_native_invasion()
                && world.snapshot()->fleets().size() == config.fleets.size() && fleet(world, 10)->members == members && fleet(world, 10)->orbit == 2,
                std::string("WST-57 Invade lands nothing and leaves the fleet whole: ") + row.what);
            expect(told == heard, std::string("WST-118 the plots hear the fleet's landing once: ") + row.what);
            expect(journaled(world, row.written, row.takes), std::string("WST-57 the order is journaled as story reward operation 8: ") + row.what);
            for (const bool plots : {row.takes, !row.takes}) { // what armed the live plots may be missing in a replay: the recorded answer decides
                again.clear();
                const auto replayed = take(replays(recorded(world), again, plots));
                expect(again == heard && !replayed.pending_native_invasion() && replayed.canonical_state_bytes() == world.canonical_state_bytes(),
                    std::string("WST-57 a replay tells the plots and lands nothing, whatever they answer: ") + row.what);
            }
            if (row.takes) { // the fault this answer repairs: an entry without it asks the replay's plots
                auto older = recorded(world);
                older.native_effects.back().payload.pop_back();
                again.clear();
                expect(!take(replays(older, again, true)).pending_native_invasion() && take(replays(older, again, false)).pending_native_invasion(),
                    "WST-57 an older entry holds no answer, so the plots of the replay decide");
            }
        }

        // The local player's own fleet: one queued invasion with both transports, the fleet whole, nothing fought or landed yet.
        std::vector<std::uint8_t> queued_reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = take(gc::GalacticSession::create(config));
            world.enable_native_invasions(true); world.enable_conflict_requests(true);
            std::vector<Told> told, again;
            listen(world, told, false);
            expect(take(campaign::land_scripted_invasion(world, 1, 2, transports)), "WST-57 the local player's Invade queues an invasion");
            const auto waits = [&](const gc::GalacticSession& owner) {
                const auto* request = owner.pending_native_invasion();
                return request && request->state == gc::GalacticSession::NativeInvasion::State::pending && request->invader == 1
                    && request->defender == 2 && request->fleet == 10 && request->planet == 2 && request->reader_released
                    && request->transports == std::vector<gc::FleetMember>{{21, 2}, {31, 2}}
                    && owner.snapshot()->fleets().size() == config.fleets.size() && fleet(owner, 10)->members == members;
            };
            expect(waits(world), "WST-57 the invasion waits in the queue with both transports, the fleet whole in orbit");
            expect(told == heard && journaled(world, 1, false), "WST-57 the plots hear it once and operation 8 is its only entry");
            const auto recording = recorded(world);
            const auto replayed = take(replays(recording, again, false));
            expect(again == heard && waits(replayed) && replayed.canonical_state_bytes() == world.canonical_state_bytes(),
                "WST-57 a replay of operation 8 queues the same invasion");
            again.clear();
            const auto armed = take(replays(recording, again, true));
            expect(again == heard && waits(armed) && armed.canonical_state_bytes() == world.canonical_state_bytes(),
                "WST-57 a replay whose plots would take the landing over still queues it, as the live game did");
            auto corrupt = recording, short_count = recording;
            corrupt.native_effects.back().payload.push_back(0);
            short_count.native_effects.back().payload[13] = 3;
            expect(!replays(corrupt, again, false), "WST-57 an operation 8 entry with a trailing byte is refused on replay");
            expect(!replays(short_count, again, false), "WST-57 an operation 8 entry whose count disagrees with its transports is refused");
            const auto saved = take(world.save_checkpoint_state());
            auto restored = take(gc::GalacticSession::from_replay(world.record()));
            restored.enable_native_invasions(true); restored.enable_conflict_requests(true);
            require(restored.load_checkpoint_state(saved));
            expect(waits(restored), "WST-57 a save keeps the queued invasion");
            require(world.step(executor)); require(restored.step(executor));
            expect(waits(world) && world.canonical_state_bytes() == restored.canonical_state_bytes(),
                "WST-57 the invasion waits for the campaign's next admission, from the save as well");
            // The campaign's admission found no fight: the transports take the surface (WGA-236).
            const auto request = world.pending_native_invasion()->request;
            require(world.dispatch_native_invasion(request, 0));
            const auto landed = world.snapshot()->control()->planets[1].landed;
            const auto holds = [&](eawr::sim::EntityId id) {
                return std::any_of(landed.begin(), landed.end(), [&](const auto& force) { return force.id == id && force.owner == 1; });
            };
            expect(!world.pending_native_invasion() && !world.native_invasion(request) && holds(21) && holds(31)
                && fleet(world, 10)->members == std::vector<gc::FleetMember>{{20, 1}},
                "WST-57 an unfought invasion lands both transports and leaves the ship in orbit");
            if (queued_reference.empty()) queued_reference = world.canonical_state_bytes();
            else expect(world.canonical_state_bytes() == queued_reference, "WST-57 the invasion is equal on 1/2/4/8 workers");
        }

        // WST-43: an order for one transport of the fleet. The plots hear that transport alone, with its whole fleet.
        for (const bool takes : {false, true}) {
            auto world = take(gc::GalacticSession::create(config));
            world.enable_native_invasions(true); world.enable_conflict_requests(true);
            std::vector<gc::GalacticSession::LandingStoryNotice> told;
            world.set_landing_story_handler([&](const gc::GalacticSession::LandingStoryNotice& landing) {
                told.push_back(landing); return eawr::core::Result<bool>::success(takes);
            });
            const Units one{31};
            expect(take(world.queue_story_invasion(1, 2, one)) == !takes, "WST-43 one transport's order is queued unless a plot takes it over");
            expect(told.size() == 1 && told[0].transports.size() == 1 && told[0].transports[0].id == 31 && told[0].fleet == 10
                && told[0].direct_members == members.size(), "WST-43/118 the plots hear the ordered transport alone, landing from its whole fleet");
            const auto* request = world.pending_native_invasion();
            expect(takes ? !request : request && request->transports == std::vector<gc::FleetMember>{{31, 2}},
                "WST-43 the queue holds the ordered transport alone");
            expect(fleet(world, 10)->members == members, "WST-43 the fleet stays whole until the order is served");
            if (!request) continue;
            require(world.dispatch_native_invasion(request->request, 0));
            const auto landed = world.snapshot()->control()->planets[1].landed;
            // WGS-188: of the three landed before, only the defender's 50 stays.
            expect(landed.size() == 2 && landed[0].id == 50 && landed[1].id == 31 && landed[1].owner == 1 && fleet(world, 10)->members == std::vector<gc::FleetMember>{{20, 1}, {21, 2}},
                "WST-43 an unfought order lands its transport and no other");
        }
    }
}
void world_script_journal_bound_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticWorldImmediateRules rules;
    rules.credit_multipliers.emplace(1, f(1));
    campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    const auth::Value player{auth::Handle{eawr::script::foc::handle_player, 1}};
    const auth::Value object{auth::Handle{eawr::script::foc::handle_game_object, 20}};
    const auto pay = [&](auth::ImmediateEffectState& batch) {
        return batch.apply("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(10))});
    };
    const auto credits = [&] { return world.snapshot()->player_economy()->players.front().credits; };
    const auto used = [&] { return gc::galactic_max_commands - world.native_journal_room(); };
    expect(world.native_journal_room() == gc::galactic_max_commands - used(), "the room is the bound less the entries in use");

    // A copy retains its own admission counts. Removing the actor drops both of its earlier usage writes from the
    // published journal; the untouched copy still counts them. Repeated writes count separately, even with false values.
    {
        auto copy_world = take(gc::GalacticSession::create(native_force_fixture()));
        campaign::GalacticWorldImmediateRules copy_rules;
        copy_rules.credit_multipliers.emplace(1, f(1));
        copy_rules.ai_players.insert(1);
        campaign::add_galactic_object_world_rules(copy_rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        auto copy_host = campaign::make_galactic_world_immediate_host(copy_world, std::move(copy_rules), 32);
        copy_world.set_command_journal_bound(4);
        auto original = take(copy_host->capture());
        require(original->apply("galactic.story_prevent_ai_usage", {object, auth::Value{true}}));
        require(original->apply("galactic.story_prevent_ai_usage", {object, auth::Value{false}}));
        auto removed = original->clone();
        require(removed->apply("galactic.object_despawn", {object}));
        require(pay(*removed)); require(pay(*removed)); require(pay(*removed));
        expect(!pay(*removed), "removed actor's two usage writes free exactly two journal slots");
        require(pay(*original)); require(pay(*original));
        expect(!pay(*original), "the untouched batch retains both usage entries after its copy changes");
        require(copy_host->publish(std::move(removed)));
        auto replay = take(gc::GalacticSession::from_replay(copy_world.record()));
        eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(replay);
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == copy_world.canonical_state_bytes(),
            "usage writes filtered by a removal replay to identical canonical bytes");
    }

    // A removal takes only the removed actor's usage write off the count: the write on another actor still needs its entry.
    {
        auto survivor_world = take(gc::GalacticSession::create(native_force_fixture()));
        campaign::GalacticWorldImmediateRules survivor_rules;
        survivor_rules.credit_multipliers.emplace(1, f(1));
        survivor_rules.ai_players.insert(1);
        campaign::add_galactic_object_world_rules(survivor_rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        auto survivor_host = campaign::make_galactic_world_immediate_host(survivor_world, std::move(survivor_rules), 32);
        const auth::Value survivor{auth::Handle{eawr::script::foc::handle_game_object, 21}};
        survivor_world.set_command_journal_bound(3);
        auto mixed = take(survivor_host->capture());
        require(mixed->apply("galactic.story_prevent_ai_usage", {object, auth::Value{true}}));
        require(mixed->apply("galactic.story_prevent_ai_usage", {survivor, auth::Value{true}}));
        require(mixed->apply("galactic.object_despawn", {object}));
        require(pay(*mixed));
        expect(!pay(*mixed), "a removal, the surviving actor's usage write and one payment fill three journal slots");
        require(survivor_host->publish(std::move(mixed)));
        expect(survivor_world.native_journal_room() == 0, "the batch publishes exactly the entries it was admitted with");
        auto replay = take(gc::GalacticSession::from_replay(survivor_world.record()));
        eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(replay);
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == survivor_world.canonical_state_bytes(),
            "a surviving usage write beside a removal replays to identical canonical bytes");
    }

    // A refused Spawn_Unit gives the batch back as it was: the usage write before it keeps its one entry and the creation
    // leaves none.
    {
        auto refusing_world = take(gc::GalacticSession::create(native_force_fixture()));
        campaign::GalacticWorldImmediateRules refusing_rules;
        refusing_rules.credit_multipliers.emplace(1, f(1));
        refusing_rules.ai_players.insert(1);
        refusing_rules.placement = [](const auto&, const auto& view, auto first) {
            gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
            result.special_control = view.presence.special_control;
            result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
            gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
            actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
            result.originals.push_back(actor);
            return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
        };
        std::size_t probes = 0;
        refusing_rules.birth_probe = [&probes](const auto&, const auto&, auto, const auto&) {
            ++probes;
            eawr::core::Diagnostic error; error.code = "test.ai_type"; error.message = "no selection content for the type";
            return eawr::core::Result<void>::failure(std::move(error));
        };
        campaign::add_galactic_object_world_rules(refusing_rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        auto refusing_host = campaign::make_galactic_world_immediate_host(refusing_world, std::move(refusing_rules), 32);
        const auth::Value planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
        const auth::Value type{auth::Handle{eawr::script::foc::handle_type, 1}};
        refusing_world.set_command_journal_bound(2);
        auto batch = take(refusing_host->capture());
        require(batch->apply("galactic.story_prevent_ai_usage", {object, auth::Value{true}}));
        expect(!batch->apply("galactic.spawn_unit", {player, planet, type}) && probes == 1, "the creation after the usage write is refused");
        const auto* view = dynamic_cast<const campaign::GalacticWorldBatch*>(batch.get());
        expect(view && view->shadow().script_usage_entries() == 1 && view->shadow().script_journal_entries() == 0,
            "the refused creation restores the journal counts from before it");
        require(pay(*batch));
        expect(!pay(*batch), "the usage write and one payment fill two journal slots");
        require(refusing_host->publish(std::move(batch)));
        expect(refusing_world.native_journal_room() == 0, "the usage write and the payment publish as two entries");
    }

    // A staged container removal hides its nested child, while the copy from before that removal remains unchanged.
    {
        auto nested_world = take(gc::GalacticSession::create(native_force_fixture()));
        auto shadow = take(nested_world.begin_native_actions(32));
        const auto first = shadow.next_entity_id();
        const gc::GalacticSession::NativeProductionRequest request{1, 2, 1, {}};
        take(shadow.create_force(request, [](const auto& view, auto id) {
            gc::GalacticSession::NativeForcePlacement result; result.next_id = id + 3;
            result.special_control = view.presence.special_control;
            result.fleets.push_back({id, 1, 2, {{id + 1, 2}}});
            result.contents.push_back({id + 1, {{id + 2, 3}}});
            for (unsigned i = 0; i < 3; ++i) {
                gc::CensusObject actor; actor.id = id + i; actor.original_type = actor.current_type = i + 1;
                actor.owner = 1; actor.planet = 2; actor.container = i == 0 ? 2 : id + i - 1;
                actor.combat_role = i == 1 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
                result.originals.push_back(actor);
            }
            return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
        }, executor));
        expect(!shadow.script_removed(first + 2) && shadow.script_journal_entries() == 0,
            "a staged force is not itself a script journal entry or removal");
        require(shadow.stage_actor_ai_usage(first + 2, true, std::nullopt));
        auto before_removal = shadow;
        require(shadow.stage_script_removal(first + 1));
        expect(shadow.script_removed(first + 2) && !shadow.script_removed(first)
            && shadow.script_journal_entries() == 1 && shadow.script_usage_entries() == 1,
            "a container tombstone hides its child and keeps the staged usage count");
        expect(!before_removal.script_removed(first + 2) && before_removal.script_journal_entries() == 0
            && before_removal.script_usage_entries() == 1,
            "the earlier shadow retains its original removal state and counts");
    }

    // Room for two entries: two payments are admitted, the third is a refusal naming the journal, and the two publish.
    world.set_command_journal_bound(used() + 2);
    expect(world.native_journal_room() == 2, "a lowered bound leaves exactly the room above the entries in use");
    auto batch = take(host->capture());
    require(pay(*batch));
    require(pay(*batch));
    const auto third = pay(*batch);
    expect(!third && third.error().message.find("journal is full") != std::string::npos,
        "the action that does not fit the journal is refused with a diagnostic");
    require(host->publish(std::move(batch)));
    expect(credits() == f(120) && world.native_journal_room() == 0, "the admitted actions publish and fill the journal");

    // The journal is full: every journaling action is a refusal, the session is not failed, and a batch can still be opened.
    auto full = take(host->capture());
    expect(!pay(*full) && !full->apply("galactic.object_despawn", {object}),
        "a full journal refuses payments and removals as errors for the script");
    require(host->publish(std::move(full)));
    expect(credits() == f(120), "an empty batch on a full journal still publishes and changes nothing");

    // A batch admitted with room that is gone by publication is refused whole, before any step lands.
    world.set_command_journal_bound(used() + 1);
    auto late = take(host->capture());
    require(pay(*late));
    world.set_command_journal_bound(used());
    const auto before = take(world.save_checkpoint_state());
    const auto refused = host->publish(std::move(late));
    expect(!refused && refused.error().message.find("cannot take this batch") != std::string::npos,
        "a batch that no longer fits the journal is refused at publication");
    expect(take(world.save_checkpoint_state()) == before && credits() == f(120),
        "the refused batch leaves the world untouched");
    world.set_command_journal_bound(used() + 1);
    auto after = take(host->capture());
    require(pay(*after));
    require(host->publish(std::move(after)));
    expect(credits() == f(130), "the session is not failed by a refused batch: the next one publishes");

    // A batch that removes an actor and pays is refused as one unit when the room for both is gone: the actor stays and
    // the payment does not land.
    // `used()` is the bound less the room, so it is the number of entries only while the bound is the global one.
    world.set_command_journal_bound(gc::galactic_max_commands);
    const auto entries = used();
    world.set_command_journal_bound(entries + 2);
    auto removal = take(host->capture());
    require(removal->apply("galactic.object_despawn", {object}));
    require(pay(*removal));
    world.set_command_journal_bound(entries + 1);
    const auto actor_present = [&] {
        const auto snapshot = world.snapshot();
        const auto actors = snapshot->actor_records();
        return std::any_of(actors.begin(), actors.end(), [](const auto& row) { return row.id == 20; });
    };
    expect(actor_present(), "the despawn is staged, not applied, before publication");
    const auto kept = take(world.save_checkpoint_state());
    const auto removal_refused = host->publish(std::move(removal));
    const bool refusal_named = !removal_refused && removal_refused.error().message.find("cannot take this batch") != std::string::npos;
    const bool actor_kept = actor_present();
    const bool credits_kept = credits() == f(130);
    const bool bytes_kept = take(world.save_checkpoint_state()) == kept;
    expect(refusal_named && actor_kept && credits_kept && bytes_kept,
        std::string("a removal and a payment that no longer fit are refused together and change nothing: refused ")
            + (removal_refused ? "no" : removal_refused.error().message) + ", actor kept " + std::to_string(actor_kept)
            + ", credits kept " + std::to_string(credits_kept) + ", bytes kept " + std::to_string(bytes_kept));
}

// WST-98 (legacy #6826): the story scripts' Assemble_Fleet lifts a landed unit into orbit and merges fleets (RGC-177). A lift or a
// merge is staged in the story batch as an ordered step after the births it may touch, the call answers the fleet the units end
// up in, and each publishes as the world's own launch or fleet entry, so replay and a checkpoint land on the same world.
void world_script_lift_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto object = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}; };
    const auto list = [](std::vector<auth::Value> items) { return auth::ValueList{auth::Value{std::move(items)}}; };
    const auto answer = [](const auth::ValueList& values) -> std::uint64_t {
        const auto* handle = values.size() == 1 ? std::get_if<auth::Handle>(&values[0].data) : nullptr;
        return handle ? handle->id : 0;
    };
    const auth::Value player{auth::Handle{eawr::script::foc::handle_player, 1}};
    const auth::Value planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
    const auth::Value type{auth::Handle{eawr::script::foc::handle_type, 2}};
    const auto fleet_of = [](const gc::GalacticSession& world, std::uint64_t unit) -> const gc::Fleet* {
        for (const auto& fleet : world.snapshot()->fleets())
            if (std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.id == unit; })) return &fleet;
        return nullptr;
    };
    const auto landed = [](const gc::GalacticSession& world, std::uint64_t unit) {
        const auto& planets = world.snapshot()->control()->planets;
        return std::any_of(planets.begin(), planets.end(), [&](const auto& row) {
            return std::any_of(row.landed.begin(), row.landed.end(), [&](const auto& force) { return force.id == unit; });
        });
    };
    // A spawned company lands on the planet's surface as one transport, as the company creator places it (RGC-177).
    const auto place = [](eawr::sim::EntityId first, const std::vector<Fixed>& special) {
        Placement result; result.next_id = first + 1; result.special_control = special;
        result.landed.push_back({first, 2, 1});
        result.contents.push_back({first, {}});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 2;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::transport;
        result.originals.push_back(actor);
        return result;
    };
    const auto round_trips = [&](gc::GalacticSession& world, const eawr::sim::PartitionExecutor& executor, std::string_view what) {
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(replay, [&](const auto&, const auto& snapshot, auto first) {
            return eawr::core::Result<Placement>::success(place(first, snapshot.control()->planets[1].special_control));
        });
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), std::string(what) + ": the journal replays to the same world");
        const auto saved = take(world.save_checkpoint_state());
        auto restored = take(gc::GalacticSession::from_replay(world.record()));
        require(restored.load_checkpoint_state(saved));
        expect(restored.canonical_state_bytes() == world.canonical_state_bytes(), std::string(what) + ": a checkpoint round trip lands on the same bytes");
    };
    std::vector<std::uint8_t> reference, owner_reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        std::vector<gc::GalacticSession::NativeActorChange> delivered;
        world.set_native_actor_changes_handler([&](const auto&, auto changes) {
            delivered.insert(delivered.end(), changes.begin(), changes.end());
            return eawr::core::Result<void>::success();
        });
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        rules.ai_players.insert(1);
        rules.placement = [&](const auto&, const auto& view, auto first) {
            return eawr::core::Result<Placement>::success(place(first, view.presence.special_control));
        };
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        campaign::add_galactic_assemble_rule(rules);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);

        // A landed unit is lifted into a new fleet; nothing changes before publication.
        const auto fleet_id = world.next_entity_id();
        auto batch = take(host->capture());
        const auto lifted = answer(take(batch->apply("galactic.assemble_fleet", list({object(51)}))));
        expect(lifted == fleet_id && landed(world, 51) && !fleet_of(world, 51) && delivered.empty(),
            "the lift answers the new fleet and changes nothing before publication");
        const auto effects_before = world.native_effects().size();
        require(host->publish(std::move(batch)));
        const auto* fleet = fleet_of(world, 51);
        expect(fleet && fleet->id == fleet_id && fleet->orbit == 2 && fleet->owner == 1 && !landed(world, 51),
            "published, the unit is in the answered fleet in orbit of its planet");
        expect(world.native_effects().size() == effects_before + 1
            && world.native_effects().back().kind == gc::NativeEffectKind::launch,
            "the lift is journaled as one ordinary launch");
        round_trips(world, executor, "a lift");

        // A company spawned earlier in the same step is live for Assemble_Fleet, and its lift follows its creation.
        const auto company = world.next_entity_id();
        auto spawned = take(host->capture());
        const auto made = take(spawned->apply("galactic.spawn_unit", {player, planet, type}));
        const auto* made_list = made.size() == 1 ? std::get_if<std::vector<auth::Value>>(&made[0].data) : nullptr;
        expect(made_list && made_list->size() == 1 && answer(*made_list) == company, "the spawn answers the company");
        const auto second_fleet = answer(take(spawned->apply("galactic.assemble_fleet", list({object(company)}))));
        expect(second_fleet == company + 1, "the same-step company is lifted into a new fleet");
        const auto refused_spawn = spawned->apply("galactic.spawn_unit", {player, planet, type});
        expect(!refused_spawn && refused_spawn.error().message.find("lifted from in the same step") != std::string::npos,
            "a creation at the planet after a lift in the same step is a named fault");
        const auto journal_before = world.native_effects().size();
        require(host->publish(std::move(spawned)));
        const auto* second = fleet_of(world, company);
        expect(second && second->id == second_fleet && !landed(world, company), "published, the spawned company is in orbit in its fleet");
        expect(world.native_effects().size() == journal_before + 2
            && world.native_effects()[journal_before].kind == gc::NativeEffectKind::magic
            && world.native_effects()[journal_before + 1].kind == gc::NativeEffectKind::launch,
            "the creation's magic entry comes before the launch that lifts it");
        round_trips(world, executor, "a spawn and its lift");

        // A landed unit listed after a unit of a fleet joins that fleet.
        const auto* in_play = fleet_of(world, 20);
        const auto in_play_id = in_play ? in_play->id : 0;
        const auto third = world.next_entity_id();
        auto joined = take(host->capture());
        take(joined->apply("galactic.spawn_unit", {player, planet, type}));
        const auto target = answer(take(joined->apply("galactic.assemble_fleet", list({object(20), object(third)}))));
        expect(in_play_id && target == in_play_id, "a landed unit listed after a unit of a fleet is lifted into that fleet");
        require(host->publish(std::move(joined)));
        const auto* joined_fleet = fleet_of(world, third);
        expect(joined_fleet && joined_fleet->id == in_play_id, "published, it is a member of that fleet");
        round_trips(world, executor, "a lift into a fleet in play");

        // RGC-177: units of three fleets at one planet: the later fleets merge into the first, which the call answers; each
        // merge publishes as the world's own fleet entry.
        const auto exists = [&](std::uint64_t id) {
            const auto fleets = world.snapshot()->fleets();
            return std::any_of(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == id; });
        };
        expect(exists(fleet_id) && exists(second_fleet) && fleet_of(world, 51) && fleet_of(world, 51)->orbit == 2
            && fleet_of(world, company) && fleet_of(world, company)->orbit == 2 && fleet_of(world, 20) && fleet_of(world, 20)->orbit == 2,
            "three fleets wait in orbit of one planet");
        const auto delivered_before = delivered.size();
        auto merging = take(host->capture());
        const auto kept = answer(take(merging->apply("galactic.assemble_fleet", list({object(20), object(51), object(company)}))));
        expect(kept == in_play_id && exists(fleet_id) && exists(second_fleet) && delivered.size() == delivered_before,
            "the merge answers the first unit's fleet and changes nothing before publication");
        // Another thread of the same step may still create at the planet after a merge there.
        const auto after_merge = world.next_entity_id();
        const auto spawned_after = merging->apply("galactic.spawn_unit", {player, planet, type});
        expect(spawned_after.has_value(), "a creation at the planet after a merge in the same step is staged");
        const auto journal_merge = world.native_effects().size();
        require(host->publish(std::move(merging)));
        expect(landed(world, after_merge), "published, the company created after the merge is on the surface");
        expect(fleet_of(world, 51) && fleet_of(world, 51)->id == in_play_id && fleet_of(world, company)
            && fleet_of(world, company)->id == in_play_id && !exists(fleet_id) && !exists(second_fleet),
            "published, the later fleets merged into the first and are gone");
        expect(world.native_effects().size() == journal_merge + 3
            && world.native_effects()[journal_merge].kind == gc::NativeEffectKind::fleet
            && world.native_effects()[journal_merge + 1].kind == gc::NativeEffectKind::fleet
            && world.native_effects()[journal_merge + 2].kind == gc::NativeEffectKind::magic,
            "each merge is journaled as one ordinary fleet entry, in call order before the later creation");
        round_trips(world, executor, "merges");

        // A refused assembly gives its lifts and merges back; the rest of the batch publishes.
        const auto fourth = world.next_entity_id();
        auto faults = take(host->capture());
        take(faults->apply("galactic.spawn_unit", {player, planet, type}));
        const auto dead = faults->apply("galactic.assemble_fleet", list({object(fourth), object(20), object(999)}));
        expect(!dead && dead.error().message.find("dead object") != std::string::npos,
            "a dead object after a lift and a merge is the debug build's error");
        const auto apart = faults->apply("galactic.assemble_fleet", list({object(20), object(22)}));
        expect(!apart && apart.error().message.find("same planet") != std::string::npos,
            "units at different planets are the debug build's error");
        expect(!answer(take(faults->apply("galactic.assemble_fleet", list({planet}))))
            && answer(take(faults->apply("galactic.assemble_fleet", list({planet, object(20)})))) == in_play_id,
            "a planet takes no part: alone the call answers nothing, beside a unit it is skipped");
        const auto journal_faults = world.native_effects().size();
        require(host->publish(std::move(faults)));
        expect(landed(world, fourth) && exists(in_play_id) && fleet_of(world, 20) && fleet_of(world, 20)->id == in_play_id
            && world.native_effects().size() == journal_faults + 1 && world.native_effects().back().kind == gc::NativeEffectKind::magic,
            "the refused lift and merge were given back: only the spawn publishes, the company stays landed and the fleet stays");
        if (reference.empty()) reference = world.canonical_state_bytes();
        expect(world.canonical_state_bytes() == reference, "the lifts agree across worker counts");

        // GA-25: a script's planet Change_Owner is staged in call order: the step reads it back, nothing changes before
        // publication, a later creation at the planet keeps its place after it, and the journal replays to the same world.
        const auto owner_of_two = [&](const gc::GalacticSession& at) {
            for (const auto& row : at.snapshot()->planets()) if (row.id == 2) return row.owner;
            return gc::PlayerId{};
        };
        const auto before_owner = owner_of_two(world);
        const std::uint64_t next_owner = before_owner == 2 ? 1 : 2;
        const auto replay_owner = [](gc::GalacticSession& target, const gc::NativeEffect& effect, const eawr::sim::PartitionExecutor&) {
            std::uint32_t owner = 0; std::uint64_t at = 0;
            const bool site = effect.payload.at(0) == campaign::story_planet_site_journal(1, 1).at(0);
            for (unsigned i = 0; i < 4; ++i) owner |= std::uint32_t{effect.payload.at(1 + i)} << (8 * i);
            for (unsigned i = 0; i < 8; ++i) at |= std::uint64_t{effect.payload.at(5 + i)} << (8 * i);
            auto changed = site ? target.set_planet_site_owner(at, static_cast<gc::PlayerId>(owner))
                : target.send_planet_forces_away(at, static_cast<gc::PlayerId>(owner));
            return changed ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(changed.error());
        };
        campaign::GalacticWorldImmediateRules owner_rules;
        owner_rules.credit_multipliers.emplace(1, f(1));
        owner_rules.ai_players.insert(1);
        owner_rules.placement = [&](const auto&, const auto& view, auto first) {
            return eawr::core::Result<Placement>::success(place(first, view.presence.special_control));
        };
        campaign::add_galactic_owner_rule(owner_rules);
        auto owner_host = campaign::make_galactic_world_immediate_host(world, std::move(owner_rules), 32);
        auto owning = take(owner_host->capture());
        const auth::ValueList change{planet, auth::Value{auth::Handle{eawr::script::foc::handle_player, next_owner}}};
        expect(take(owning->query("galactic.story_planet_owner", auth::ValueList{planet})).empty(), "no owner change is staged yet");
        expect(take(owning->apply("galactic.story_change_owner", change)).empty(), "the change answers nothing");
        const auto read = take(owning->query("galactic.story_planet_owner", auth::ValueList{planet}));
        const auto* handle = read.size() == 1 ? std::get_if<auth::Handle>(&read[0].data) : nullptr;
        expect(handle && handle->id == next_owner && owner_of_two(world) == before_owner,
            "the step reads its own change and the world keeps the old owner until publication");
        // The departing owner's transport fleet may take an identity first: read the company's own.
        const auto owner_answer = take(owning->apply("galactic.spawn_unit", {player, planet, type}));
        const auto* owner_units = owner_answer.size() == 1 ? std::get_if<std::vector<auth::Value>>(&owner_answer[0].data) : nullptr;
        const auto later = owner_units && owner_units->size() == 1 ? std::get<auth::Handle>(owner_units->front().data).id : 0;
        const auto journal_owner = world.native_effects().size();
        require(owner_host->publish(std::move(owning)));
        expect(owner_of_two(world) == next_owner && landed(world, later), "published, the planet changed owner and the later company is on it");
        expect(world.native_effects().size() >= journal_owner + 2
            && world.native_effects()[journal_owner].kind == gc::NativeEffectKind::story_reward,
            "the owner change is journaled before the later creation");
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(replay, [&](const auto&, const auto& snapshot, auto first) {
            return eawr::core::Result<Placement>::success(place(first, snapshot.control()->planets[1].special_control));
        });
        replay.set_native_effect_replayer(gc::NativeEffectKind::story_reward, replay_owner);
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), "the owner change replays to the same world");
        const auto saved = take(world.save_checkpoint_state());
        auto restored = take(gc::GalacticSession::from_replay(world.record()));
        require(restored.load_checkpoint_state(saved));
        expect(restored.canonical_state_bytes() == world.canonical_state_bytes(), "a checkpoint round trip after the change lands on the same bytes");
        if (owner_reference.empty()) owner_reference = world.canonical_state_bytes();
        expect(world.canonical_state_bytes() == owner_reference, "the owner change agrees across worker counts");
    }
}

// GA-25: a script's Change_Owner, Spawn_Unit and Despawn in one step take effect in call order, so a later creation sees the
// planet the same way live and on replay; and money given after a change keeps the victory the change raised.
void world_script_owner_order_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auth::Value planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
    const auth::Value type{auth::Handle{eawr::script::foc::handle_type, 2}};
    const auto side = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_player, id}}; };
    const auto place = [](eawr::sim::EntityId first, gc::PlayerId owner, const std::vector<Fixed>& special) {
        Placement result; result.next_id = first + 1; result.special_control = special;
        result.landed.push_back({first, 2, owner});
        result.contents.push_back({first, {}});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 2;
        actor.owner = owner; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::transport;
        result.originals.push_back(actor);
        return result;
    };
    // What the placement of each creation (by its identity) sees of other players' landed forces at the planet.
    using Seen = std::map<eawr::sim::EntityId, std::size_t>;
    const auto others = [](const auto& landed_forces, gc::PlayerId owner) {
        return static_cast<std::size_t>(std::count_if(landed_forces.begin(), landed_forces.end(),
            [&](const auto& force) { return force.owner != owner; }));
    };
    const auto replay_owner = [](gc::GalacticSession& target, const gc::NativeEffect& effect, const eawr::sim::PartitionExecutor&) {
        std::uint32_t owner = 0; std::uint64_t at = 0;
        const bool site = effect.payload.at(0) == campaign::story_planet_site_journal(1, 1).at(0);
        for (unsigned i = 0; i < 4; ++i) owner |= std::uint32_t{effect.payload.at(1 + i)} << (8 * i);
        for (unsigned i = 0; i < 8; ++i) at |= std::uint64_t{effect.payload.at(5 + i)} << (8 * i);
        auto changed = site ? target.set_planet_site_owner(at, static_cast<gc::PlayerId>(owner))
            : target.send_planet_forces_away(at, static_cast<gc::PlayerId>(owner));
        return changed ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(changed.error());
    };
    Seen live_seen, replay_seen;
    const auto make_host = [&](gc::GalacticSession& world, const eawr::sim::PartitionExecutor& workers_used) {
        campaign::GalacticWorldImmediateRules rules;
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), workers_used);
        rules.credit_multipliers.emplace(1, f(1)); rules.credit_multipliers.emplace(2, f(1));
        rules.ai_players.insert(1); rules.ai_players.insert(2);
        rules.placement = [&](const auto& request, const auto& view, auto first) {
            live_seen[first] = others(view.presence.landed, request.player);
            return eawr::core::Result<Placement>::success(place(first, request.player, view.presence.special_control));
        };
        campaign::add_galactic_owner_rule(rules);
        return campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    };
    const auto replays = [&](gc::GalacticSession& world, const eawr::sim::PartitionExecutor& executor, const std::string& what) {
        replay_seen.clear();
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(replay, [&](const auto& request, const auto& snapshot, auto first) {
            replay_seen[first] = others(snapshot.control()->planets[1].landed, request.player);
            return eawr::core::Result<Placement>::success(place(first, request.player, snapshot.control()->planets[1].special_control));
        });
        replay.set_native_effect_replayer(gc::NativeEffectKind::story_reward, replay_owner);
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), what + ": the journal replays to the same world");
        expect(replay_seen == live_seen, what + ": every creation sees the same forces live and on replay");
    };
    std::vector<std::uint8_t> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        live_seen.clear();
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        auto host = make_host(world, executor);
        const auto spawn = [&](auto& batch, std::uint64_t owner) {
            const auto made = take(batch->apply("galactic.spawn_unit", {side(owner), planet, type}));
            const auto* units = made.size() == 1 ? std::get_if<std::vector<auth::Value>>(&made[0].data) : nullptr;
            const auto* handle = units && units->size() == 1 ? std::get_if<auth::Handle>(&units->front().data) : nullptr;
            if (!handle) throw std::runtime_error("the spawn answers its unit");
            return handle->id;
        };
        const auto give = [&](auto& batch, std::uint64_t owner) {
            take(batch->apply("galactic.story_change_owner", {planet, side(owner)}));
        };
        const auto remove = [&](auto& batch, std::uint64_t unit) {
            take(batch->apply("galactic.object_despawn", {auth::Value{auth::Handle{eawr::script::foc::handle_game_object, unit}}}));
        };
        // Player 1 holds the planet with a landed company and a fleet in orbit: both leave before the next creation.
        auto first_step = take(host->capture());
        give(first_step, 2);
        const auto first_unit = spawn(first_step, 2);
        require(host->publish(std::move(first_step)));
        expect(live_seen[first_unit] == 1, "the creation after the change no longer sees the old owner's company");
        replays(world, executor, "change then spawn");
        // Spawn, despawn, change and spawn in one step.
        auto second_step = take(host->capture());
        const auto gone = spawn(second_step, 2);
        remove(second_step, gone);
        give(second_step, 1);
        const auto kept = spawn(second_step, 1);
        require(host->publish(std::move(second_step)));
        replays(world, executor, "despawn then change");
        // Two changes with no creation between, then the removal of a unit that is already on its way out.
        auto third_step = take(host->capture());
        give(third_step, 2);
        remove(third_step, kept);
        give(third_step, 1);
        give(third_step, 2);
        spawn(third_step, 2);
        require(host->publish(std::move(third_step)));
        replays(world, executor, "change then despawn, changes in a row");
        // A landed company the step removes no longer counts for the creation after it, live and on replay (the cap of the surface).
        auto fourth_step = take(host->capture());
        const auto landed_one = spawn(fourth_step, 1);
        require(host->publish(std::move(fourth_step)));
        auto fifth_step = take(host->capture());
        remove(fifth_step, landed_one);
        const auto after_removal = spawn(fifth_step, 2);
        require(host->publish(std::move(fifth_step)));
        // The surface holds other players' companies from the earlier steps; what matters is that the creation counts the same
        // forces live and on replay, which no longer include the removed one (replays compares every creation).
        expect(live_seen.contains(after_removal), "the creation after the removal is placed");
        replays(world, executor, "despawn of a landed company, then a creation");
        if (reference.empty()) reference = world.canonical_state_bytes();
        expect(world.canonical_state_bytes() == reference, "the mixed steps agree across worker counts");
    }
    // A change that wins the game, followed by money in the same step, leaves the victory pending.
    gc::VictoryContext context;
    context.players = {{1, "First", false, true, true, false}, {2, "Second", false, true, false, true}, {3, "Neutral", true, false, false, false}};
    context.planets = {{1, 101, 1, 1, 1, false}, {2, 102, 1, 1, 1, false}, {3, 103, 3, 3, 3, false}};
    context.types = {{"One", 101}, {"Two", 102}, {"Three", 103}};
    for (const auto& a : context.players) for (const auto& b : context.players) context.relations.push_back({a.player, b.player, a.player == b.player});
    gc::VictoryAuthoring authored;
    authored.ai = {gc::VictoryKind::control_fraction};
    authored.ai_parameters.control_fraction = Fixed::from_raw(Fixed::scale / 4);
    for (const bool money : {false, true}) {
        const eawr::sim::InlineExecutor executor;
        live_seen.clear();
        auto config = native_force_fixture();
        config.victory = gc::install_victory(authored, context, 1);
        auto world = take(gc::GalacticSession::create(config));
        auto host = make_host(world, executor);
        expect(world.victory() && !world.victory()->pending, "nobody has won before the step");
        auto step = take(host->capture());
        take(step->apply("galactic.story_change_owner", {planet, side(2)}));
        if (money) take(step->apply("galactic.give_money", {side(1), auth::Value::number(eawr::script::numeric::LuaNumber(50))}));
        require(host->publish(std::move(step)));
        const std::string what = money ? "change then money" : "change alone";
        expect(world.victory() && world.victory()->pending, what + ": the change's victory is pending");
        replays(world, executor, what);
    }
}

// A Spawn_Unit the AI could not take is refused before the world changes. The AI runtime supplies a dry run of what its
// actor-change handler does with the births (`birth_probe`); a failure is an ordinary script error on the batch's private copy,
// the batch goes on, and nothing of the refused creation publishes.
void world_script_birth_probe_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticWorldImmediateRules rules;
    rules.credit_multipliers.emplace(1, f(1));
    rules.placement = [](const auto&, const auto& view, auto first) {
        gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
        result.special_control = view.presence.special_control;
        result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
        result.originals.push_back(actor);
        return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
    };
    bool the_ai_refuses = true;
    std::size_t probes = 0;
    bool births_visible = true;
    rules.birth_probe = [&](const auto&, const auto& shadow, auto births, const auto&) {
        ++probes;
        for (const auto& change : births) births_visible = births_visible && shadow.created_object(change.actor) != nullptr;
        if (!the_ai_refuses) return eawr::core::Result<void>::success();
        eawr::core::Diagnostic error; error.code = "test.ai_type"; error.message = "no selection content for the type";
        return eawr::core::Result<void>::failure(std::move(error));
    };
    campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    const auth::Value player{auth::Handle{eawr::script::foc::handle_player, 1}};
    const auth::Value planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
    const auth::Value type{auth::Handle{eawr::script::foc::handle_type, 1}};
    const auto actors_before = world.snapshot()->actor_records().size();
    const auto credits = [&] { return world.snapshot()->player_economy()->players.front().credits; };
    const auto before_credits = credits();

    auto batch = take(host->capture());
    const auto refused = batch->apply("galactic.spawn_unit", {player, planet, type});
    expect(!refused && refused.error().message.find("the AI cannot take this creation") != std::string::npos
        && refused.error().code != std::string(auth::codes::session_abort) && probes == 1 && births_visible,
        "a creation the AI cannot take is an ordinary script error, and the probe saw the births on the batch's copy");
    require(batch->apply("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(10))}));
    require(host->publish(std::move(batch)));
    const auto after_refusal = world.snapshot()->actor_records().size();
    const bool paid = credits() == eawr::sim::math::add(before_credits, f(10)).value();
    expect(after_refusal == actors_before && paid,
        "the refused creation leaves no actor, and the rest of the batch still publishes: actors " + std::to_string(actors_before)
            + " -> " + std::to_string(after_refusal) + ", paid " + std::to_string(paid));

    the_ai_refuses = false;
    auto accepted = take(host->capture());
    const auto valid = [&](std::uint64_t id) {
        const auto answer = take(accepted->query("galactic.story_object_valid", {auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}}));
        const auto* flag = answer.size() == 1 ? std::get_if<bool>(&answer[0].data) : nullptr;
        return flag && *flag;
    };
    const auto born = world.next_entity_id();
    expect(!valid(born) && valid(2) && valid(20), "GA-15 the story batch knows a planet and an actor, and no object before it is created");
    require(accepted->apply("galactic.spawn_unit", {player, planet, type}));
    expect(valid(born), "GA-15 an object created earlier in the same step is valid before the step publishes");
    require(host->publish(std::move(accepted)));
    const auto after_accept = world.snapshot()->actor_records().size();
    expect(probes == 2 && after_accept == actors_before + 1,
        "a creation the AI can take publishes as before: probes " + std::to_string(probes) + ", actors "
            + std::to_string(actors_before) + " -> " + std::to_string(after_accept));
}

// #10829: a script's creations cost no more each as its batch grows: a creation copies no batch rows, and the publication
// builds the snapshot as often for four creations as for one. A creation refused after an accepted one leaves that one.
void world_script_spawn_work_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    const auth::Value player{auth::Handle{eawr::script::foc::handle_player, 1}};
    const auth::Value planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
    const auth::Value type{auth::Handle{eawr::script::foc::handle_type, 1}};
    const auto host_for = [&](gc::GalacticSession& world, std::size_t refused_probe) {
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        rules.placement = [](const auto&, const auto& view, auto first) {
            gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
            result.special_control = view.presence.special_control;
            result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
            gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
            actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
            result.originals.push_back(actor);
            return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
        };
        rules.birth_probe = [refused_probe, probes = std::size_t{0}](const auto&, const auto&, auto, const auto&) mutable {
            if (++probes != refused_probe) return eawr::core::Result<void>::success();
            eawr::core::Diagnostic error; error.code = "test.ai_type"; error.message = "no selection content for the type";
            return eawr::core::Result<void>::failure(std::move(error));
        };
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        return campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    };
    const auto builds = [] {
        return eawr::gc_profile::snapshot()[static_cast<std::size_t>(eawr::gc_profile::Phase::make_snapshot)].calls;
    };
    const auto publication_builds = [&](std::size_t spawns) {
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        auto host = host_for(world, 0);
        auto batch = take(host->capture());
        for (std::size_t i = 0; i < spawns; ++i) require(batch->apply("galactic.spawn_unit", {player, planet, type}));
        const auto* view = dynamic_cast<const campaign::GalacticWorldBatch*>(batch.get());
        expect(view && view->shadow().work().copied_actor_rows == 0, "a creation copies no rows of the creations before it");
        const auto before = builds();
        require(host->publish(std::move(batch)));
        return builds() - before;
    };
    const bool profiled = eawr::gc_profile::enabled.exchange(true);
    const auto one = publication_builds(1), four = publication_builds(4);
    eawr::gc_profile::enabled.store(profiled);
    expect(one != 0 && one == four, "a batch of creations publishes with as many snapshot builds as one: "
        + std::to_string(one) + " and " + std::to_string(four));

    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    auto host = host_for(world, 2);
    const auto actors_before = world.snapshot()->actor_records().size();
    auto batch = take(host->capture());
    require(batch->apply("galactic.spawn_unit", {player, planet, type}));
    expect(!batch->apply("galactic.spawn_unit", {player, planet, type}), "the second creation is refused");
    require(host->publish(std::move(batch)));
    expect(world.snapshot()->actor_records().size() == actors_before + 1, "the refusal keeps the creation before it, and only that");
}

// A measurement, not a contract (#6702): wall time to spend the 4,000,000-unit service budget in three loops, so the weights of the
// host-work charges can be read as nanoseconds per unit. Run with `galactic_control_tests --host-work-bench` (ctest -V shows it).
// The world is the control fixture grown to a few thousand actors; the loops run through the real scheduler and the real
// world immediate host (`galactic.object_find_all` is the story/object search; a refusal is a refused `galactic.give_money`).
void host_work_bench() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    using Clock = std::chrono::steady_clock;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticWorldImmediateRules rules;
    rules.credit_multipliers.emplace(1, f(1));
    rules.placement = [](const auto&, const auto& view, auto first) {
        gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
        result.special_control = view.presence.special_control;
        result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
        result.originals.push_back(actor);
        return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
    };
    campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 4096);
    const auth::Value player{auth::Handle{eawr::script::foc::handle_player, 1}};
    const auth::Value planet{auth::Handle{eawr::script::foc::handle_game_object, 2}};
    const auth::Value type{auth::Handle{eawr::script::foc::handle_type, 1}};
    std::size_t spawned = 0;
    {
        auto batch = take(host->capture());
        while (spawned < 3000 && batch->apply("galactic.spawn_unit", {player, planet, type})) ++spawned;
        take(host->publish(std::move(batch)));
    }
    const auto records = world.snapshot()->actor_records().size();

    struct Loop { const char* name; std::string source; std::uint64_t calls{}; double nanoseconds{}; bool budget{};
        std::uint64_t units{}; std::string codes{}; };
    static std::uint64_t calls = 0;
    std::vector<Loop> loops{
        {"lua steps only (while true do end)", "function main() while true do Tick() end end"},
        {"object search over the world", "function main() while true do Tick() Scan() end end"},
        {"refused action after 400 admitted ones", "function main() for i = 1, 400 do Pay() end while true do Tick() pcall(Bad) end end"}};
    for (auto& loop : loops) {
        auth::SessionConfig config;
        config.label = "host_work_bench_" + std::to_string(&loop - loops.data());
        auth::ModuleManifest modules;
        if (!modules.add("Loop.lua", loop.source + " Create_Thread('main')")) throw std::runtime_error("bench module");
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
        take(scripts.register_binding("Tick", [](auth::BindingContext&, const auth::ValueList&) {
            ++calls; return eawr::core::Result<auth::ValueList>::success({});
        }));
        take(scripts.register_binding("Scan", [player](auth::BindingContext& context, const auth::ValueList&) {
            return context.query_immediate("galactic.object_find_all", {player});
        }));
        take(scripts.register_binding("Pay", [player](auth::BindingContext& context, const auth::ValueList&) {
            return context.apply_immediate("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(1))});
        }));
        take(scripts.register_binding("Bad", [](auth::BindingContext& context, const auth::ValueList&) {
            return context.apply_immediate("galactic.give_money", {});
        }));
        take(scripts.set_immediate_effect_host(host, 1));
        take(scripts.create_instance(1, "Loop.lua"));
        calls = 0;
        const auto begin = Clock::now();
        const auto report = take(scripts.service(executor));
        loop.nanoseconds = std::chrono::duration<double, std::nano>(Clock::now() - begin).count();
        loop.calls = calls;
        loop.budget = std::any_of(report.diagnostics.begin(), report.diagnostics.end(),
            [](const auto& row) { return row.code == auth::codes::instruction_budget; });
        for (const auto& row : report.diagnostics) loop.codes += row.code + " ";
        // The units the loop spent: its own steps and the host work charged beside them.
        for (const auto& [label, peak] : auth::host_work_peaks())
            if (label == config.label) loop.units = peak.host_units + static_cast<std::uint64_t>(std::max<std::int64_t>(peak.instructions, 0));
    }
    std::cout << "host-work-bench: " << records << " actors in the world, budget 4000000 units per service\n";
    for (const auto& loop : loops)
        std::cout << "host-work-bench: " << loop.name << ": " << loop.calls << " loop iterations, ended at the budget "
                  << (loop.budget ? "yes" : "NO") << " [" << loop.codes << "], " << loop.units << " units, "
                  << static_cast<std::uint64_t>(loop.nanoseconds / 1e6) << " ms, "
                  << (loop.units ? loop.nanoseconds / static_cast<double>(loop.units) : 0.0) << " ns per unit\n";
    // Not asserting the ratio: the numbers are the receipt. The loops must at least have run.
    expect(std::all_of(loops.begin(), loops.end(), [](const auto& loop) { return loop.calls > 0 && loop.units > 0; }),
        "every bench loop ran and spent budget");
}

void world_script_perception_diagnostic(bool restoring) {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto root = std::filesystem::temp_directory_path() / ("eawr-object-perception-contract-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "scripts" / "gameobject");
    {
        std::ofstream script(root / "scripts" / "gameobject" / "perception.lua");
        script << "function Base_Definitions() ServiceRate = 0 end\n"
                  "function main() EvaluatePerception('test', nil) end\n";
    }
    eawr::vfs::MountSpec mount; mount.layer_id = "perception-contract"; mount.data_root = root;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector{mount}));
    const std::vector<std::pair<gc::TypeId, std::string>> types{{2, "perception"}};
    const auto content = take(campaign::GalacticObjectScripts::load(files, types));
    auth::SessionConfig config; config.galactic_clock = true;
    auto scripts = take(content->create_scheduler(config));
    auto bound = campaign::register_galactic_object_bindings(scripts, {});
    if (!bound) throw std::runtime_error(bound.error().message);
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    auto engine = campaign::make_galactic_object_engine(content);
    const eawr::sim::InlineExecutor executor;
    // An uncaught error ends only the failing thread of an object script: each attached instance reports its own failure
    // once (the step publisher collapses equal lines), then its thread is gone and nothing repeats; the script is not retired,
    // so there is no retirement load note either.
    // The threads start on the services after the one that attaches the scripts; over four services every instance
    // reports exactly once (a repeat would make the total exceed the instance count). #6987: a save and load before each of
    // those services, so both a thread that has not failed yet and one that has cross a restore, changes nothing.
    std::size_t failures = 0, notes = 0;
    for (int i = 0; i < 4; ++i) {
        if (restoring && i) {
            const auto saved = take(scripts.save());
            auto restored = take(content->create_scheduler(config));
            if (auto again = campaign::register_galactic_object_bindings(restored, {}); !again) throw std::runtime_error(again.error().message);
            if (auto loaded = restored.load(saved); !loaded) throw std::runtime_error(loaded.error().message);
            scripts = std::move(restored);
            engine = campaign::make_galactic_object_engine(content);
        }
        const auto report = take(engine->service(executor, world, scripts));
        const auto here = static_cast<std::size_t>(std::count_if(report.diagnostics.begin(), report.diagnostics.end(), [](const auto& row) {
            return row.message.find("EvaluatePerception is not available") != std::string::npos;
        }));
        failures += here;
        notes += report.load_notes.size();
    }
    const auto attached = scripts.object_scripts().size();
    expect(attached > 0 && failures == attached && notes == 0 && scripts.retired_instances().empty(),
        "an unavailable perception is reported once by each failing thread, and the script is not retired: " + std::to_string(failures)
            + " diagnostics for " + std::to_string(attached) + " instances, "
            + std::to_string(notes) + " notes");
    std::filesystem::remove_all(root);
}

void world_script_sale_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticStoryPlayers players;
    players.types = {{"Station", 1}, {"Dummy", 2}};
    players.type_build_costs.emplace(1, f(900));
    const auto catalog = take(campaign::make_galactic_object_query_catalog(eawr::units::UnitTables{}, players.types));
    campaign::GalacticWorldImmediateRules rules;
    rules.credit_multipliers.emplace(1, f(1));
    campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(catalog), executor);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    auth::SessionConfig config; config.galactic_clock = true;
    auth::ModuleManifest modules;
    require(modules.add("Sale.lua", R"LUA(
function TestValid(wrapper)
    if wrapper == nil then return false end
    if wrapper.Is_Valid == nil then return false end
    return wrapper.Is_Valid()
end
function main()
    local sell = Object()
    local planet = sell.Get_Planet_Location()
    local station = Find_Object_Type('Station')
    for _, unit in pairs(Find_All_Objects_Of_Type(station)) do
        if unit.Is_Valid() and unit.Get_Planet_Location() == planet then
            unit.Despawn()
            if TestValid(unit) then error('despawned structure still valid') end
            Player().Give_Money(station.Get_Build_Cost() / 3 + 1)
            break
        end
    end
    for _, unit in pairs(Find_All_Objects_Of_Type(Find_Object_Type('Dummy'))) do
        if unit.Is_Valid() and unit ~= sell and unit.Get_Planet_Location() == planet then unit.Despawn() end
    end
    sell.Despawn()
end
Create_Thread('main')
)LUA"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
    require(campaign::register_galactic_object_bindings(scripts, players));
    require(scripts.register_binding("Object", [](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 31}}});
    }));
    require(scripts.register_binding("Player", [](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_player, 1}}});
    }));
    require(scripts.set_immediate_effect_host(host, 1));
    require(scripts.create_instance(7, "Sale.lua"));
    auth::ServiceOptions options; options.time_tick = 1;
    const auto report = take(scripts.service(executor, options));
    const auto actors = world.snapshot()->actor_records();
    expect(report.diagnostics.empty() && std::none_of(actors.begin(), actors.end(), [](const auto& actor) {
        return actor.id == 20 || actor.id == 21 || actor.id == 31;
    }) && world.snapshot()->player_economy()->players.front().credits == f(401),
        "a scripted sale removes the structure, its dummy and the sell object and refunds one third of its authored cost plus one");
}

// RGC-113: the object scripts' queries answer newest first (highest identity, which is creation order), a removal drops only
// its row, and a world restored from its checkpoint answers the same order.
void world_script_object_order_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    campaign::GalacticStoryPlayers players;
    players.types = {{"Dummy", 2}};
    const auto catalog = take(campaign::make_galactic_object_query_catalog(eawr::units::UnitTables{}, players.types));
    const auto run = [&](gc::GalacticSession& world, std::vector<eawr::sim::EntityId> expected, const std::string& label) {
        campaign::GalacticWorldImmediateRules rules;
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(catalog), executor);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        auth::SessionConfig config; config.galactic_clock = true;
        auth::ModuleManifest modules;
        require(modules.add("Order.lua", R"LUA(
function main()
    local list = Find_All_Objects_Of_Type(Find_Object_Type('Dummy'))
    local want = Expected()
    if table.getn(list) ~= table.getn(want) then error('count ' .. table.getn(list)) end
    for i = 1, table.getn(want) do if list[i] ~= want[i] then error('order at ' .. i) end end
    if Find_First_Object('dummy') ~= want[1] then error('first object is not the newest') end
    list[1].Despawn()
    if Find_First_Object('dummy') ~= want[2] then error('first object after the removal') end
end
Create_Thread('main')
)LUA"));
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
        require(campaign::register_galactic_object_bindings(scripts, players));
        require(scripts.register_binding("Expected", [expected](auth::BindingContext&, const auth::ValueList&) {
            auth::ValueList out;
            for (const auto id : expected) out.push_back(auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}});
            return eawr::core::Result<auth::ValueList>::success({auth::Value{std::move(out)}});
        }));
        require(scripts.set_immediate_effect_host(host, 1));
        require(scripts.create_instance(7, "Order.lua"));
        auth::ServiceOptions options; options.time_tick = 1;
        const auto report = take(scripts.service(executor, options));
        expect(report.diagnostics.empty(), label + (report.diagnostics.empty() ? std::string{} : ": " + report.diagnostics.front().message));
    };
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    run(world, {52, 51, 50, 31, 22, 21}, "object queries answer newest first (RGC-113)");
    auto restored = take(gc::GalacticSession::from_replay(world.record()));
    require(restored.load_checkpoint_state(take(world.save_checkpoint_state())));
    run(restored, {51, 50, 31, 22, 21}, "a restored world answers the same newest-first order");
}

// #7964: the galactic object-script host answers Player.Is_Human from the setup's seats and binds Game_Message, so the planet-upgrade
// structure scripts (a mod's company/agricultural/trade-hub upgrades) run their authored path: a library function asks the owner's
// seat, messages a human, and the script goes on to despawn its spawner. The script below is that path in the stock library's shape.
void object_host_is_human_and_game_message() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const eawr::sim::InlineExecutor executor;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    campaign::GalacticStoryPlayers players;
    players.players = {{1, "Rebel", "Normal", true}, {2, "Empire", "Normal", false}};
    players.types = {{"Spawner", 1}};
    const auto catalog = take(campaign::make_galactic_object_query_catalog(eawr::units::UnitTables{}, players.types));
    campaign::GalacticWorldImmediateRules rules;
    campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(catalog), executor);
    auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    auth::SessionConfig config; config.galactic_clock = true;
    auth::ModuleManifest modules;
    require(modules.add("Upgrade.lua", R"LUA(
function Check_For_Higher_Level(player, error_message)
    if player.Is_Human() then
        Game_Message(error_message)
    end
    return false
end
function main()
    local human = Human()
    local ai = Computer()
    local owner = Object().Get_Owner()
    if owner.Get_Faction_Name() ~= human.Get_Faction_Name() then error('owner faction mismatch') end
    if human.Get_Faction_Name() ~= 'REBEL' or ai.Get_Faction_Name() ~= 'EMPIRE' then error('faction names mismatch') end
    if owner.Is_Neutral() or human.Get_Difficulty() ~= 'Normal' then error('player facts mismatch') end
    if human.Is_Human() ~= true then error('the human seat answered ' .. tostring(human.Is_Human())) end
    if ai.Is_Human() ~= false then error('the AI seat answered ' .. tostring(ai.Is_Human())) end
    local has_higher_level = Check_For_Higher_Level(human, 'TEXT_BUILDING_ABORTED_MINING_COMPANY')
    if has_higher_level == false and not ai.Is_Human() then
        Check_For_Higher_Level(ai, 'TEXT_BUILDING_ABORTED_MINING_COMPANY')
    end
    Object().Despawn()
end
Create_Thread('main')
)LUA"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
    require(campaign::register_galactic_object_bindings(scripts, players));
    require(scripts.register_binding("Object", [](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 20}}});
    }));
    require(scripts.register_binding("Human", [](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_player, 1}}});
    }));
    require(scripts.register_binding("Computer", [](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_player, 2}}});
    }));
    require(scripts.set_immediate_effect_host(host, 1));
    expect(std::any_of(world.snapshot()->actor_records().begin(), world.snapshot()->actor_records().end(),
        [](const auto& actor) { return actor.id == 20; }), "the spawner exists before the upgrade script runs");
    require(scripts.create_instance(7, "Upgrade.lua"));
    auth::ServiceOptions options; options.time_tick = 1;
    const auto report = take(scripts.service(executor, options));
    const auto actors = world.snapshot()->actor_records();
    expect(report.diagnostics.empty() && report.presentation.size() == 1
            && report.presentation.front().verb == campaign::verb_game_message
            && report.presentation.front().arguments.size() == 1
            && std::get<std::string>(report.presentation.front().arguments.front().data) == "TEXT_BUILDING_ABORTED_MINING_COMPANY",
        "only the human seat reaches Game_Message (one presentation request with its key); Is_Human and Game_Message raise no fault: "
            + std::to_string(report.diagnostics.size()) + " diagnostics");
    expect(std::none_of(actors.begin(), actors.end(), [](const auto& actor) { return actor.id == 20; }),
        "the upgrade script runs to its end and removes its spawner");
    auto bad = take(auth::ScriptScheduler::create(config, [] {
        auth::ModuleManifest m;
        (void)m.add("Bad.lua", "function main() Game_Message() end\nCreate_Thread('main')\n");
        return m;
    }()));
    require(campaign::register_galactic_object_bindings(bad, players));
    require(bad.create_instance(8, "Bad.lua"));
    const auto bad_report = take(bad.service(executor, options));
    expect(std::any_of(bad_report.diagnostics.begin(), bad_report.diagnostics.end(), [](const auto& row) {
        return row.message.find("Game_Message requires exactly one text key") != std::string::npos;
    }), "Game_Message without a text key is a named script fault");
}

// #6819: a galactic script's Is_Ally / Is_Enemy read the stance table, its Make_Ally / Make_Enemy write one direction of it
// (seen by the same script step), a tactical return restores the start and the journal reconstructs all of it.
void world_script_player_stance_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    std::vector<std::uint8_t> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        campaign::GalacticStoryPlayers players;
        players.players = {{1, "Rebel", "Normal", true}, {2, "Empire", "Normal", false}};
        auto host = campaign::make_galactic_world_immediate_host(world, {}, 32);
        auth::SessionConfig config; config.galactic_clock = true;
        auth::ModuleManifest modules;
        require(modules.add("Stance.lua", R"LUA(
function main()
    local a, b = One(), Two()
    local function check(ok, what) if not ok then error(what) end end
    check(a.Is_Ally(a) and not a.Is_Enemy(a), 'self')
    check(a.Is_Enemy(b) and b.Is_Enemy(a) and not a.Is_Ally(b), 'start')
    a.Make_Ally(b)
    check(a.Is_Ally(b) and not a.Is_Enemy(b), 'ally in the same step')
    check(b.Is_Enemy(a) and not b.Is_Ally(a), 'one direction')
    b.Make_Ally(a)
    b.Make_Enemy(a)
    check(b.Is_Enemy(a) and not b.Is_Ally(a), 'enemy again')
    check(not a.Is_Ally(nil), 'a bad argument answers false')
    Game_Message('DONE')
end
Create_Thread('main')
)LUA"));
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
        require(campaign::register_galactic_object_bindings(scripts, players));
        for (const auto& [name, id] : {std::pair{"One", 1}, std::pair{"Two", 2}})
            require(scripts.register_binding(name, [id](auth::BindingContext&, const auth::ValueList&) {
                return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_player,
                    static_cast<std::uint64_t>(id)}}});
            }));
        require(scripts.set_immediate_effect_host(host, 1));
        require(scripts.create_instance(7, "Stance.lua"));
        auth::ServiceOptions options; options.time_tick = 1;
        const auto report = take(scripts.service(executor, options));
        expect(std::any_of(report.presentation.begin(), report.presentation.end(), [](const auto& command) {
            return command.verb == campaign::verb_game_message;
        }), "the stance script runs to its end");
        const auto read = [&](gc::PlayerId player, gc::PlayerId other) {
            return campaign::read_player_stance(*world.snapshot(), player, other).value();
        };
        expect(read(1, 2).allied && !read(1, 2).enemy && !read(2, 1).allied && read(2, 1).enemy,
            "the published world holds both directed stances");
        const auto replayed_equal = [&] {
            auto replayed = take(gc::GalacticSession::from_replay(world.record()));
            require(replayed.replay_native_barrier(executor));
            return replayed.canonical_state_bytes() == world.canonical_state_bytes();
        };
        expect(replayed_equal(), "the journal reconstructs the script's stances");
        {   // A save taken after the script's writes loads: stances, the enemy rows battle detection reads and the state agree.
            const auto saved = take(world.save_checkpoint_state());
            auto restored = take(gc::GalacticSession::from_replay(world.record()));
            require(restored.load_checkpoint_state(saved));
            const auto stance = campaign::read_player_stance(*restored.snapshot(), 1, 2).value();
            expect(stance.allied && !stance.enemy, "a restored world holds the script's stance");
            expect(restored.snapshot()->production()->nested_creation == world.snapshot()->production()->nested_creation,
                "a restored world holds the enemy rows battle detection reads");
            expect(restored.canonical_state_bytes() == world.canonical_state_bytes(), "the restored state is the saved one");
            // Only the enemy flags may differ from the setup: a save whose other creation inputs differ is refused.
            auto other = native_force_fixture(); other.production->nested_creation->types.front().skips_combat = true;
            auto refused = take(gc::GalacticSession::create(other));
            expect(!refused.load_checkpoint_state(saved), "differing creation inputs are still refused");
        }
        require(world.reset_player_stances());
        expect(!read(1, 2).allied && read(1, 2).enemy && !read(2, 1).allied && read(2, 1).enemy,
            "a tactical return restores the starting stances");
        expect(replayed_equal(), "the journal reconstructs the reset");
        const auto bytes = world.canonical_state_bytes();
        if (reference.empty()) reference = bytes;
        expect(bytes == reference, "stance scripts agree across worker counts");
    }
}

// #13070: a Make_Ally that finds the journal full leaves nothing behind in its batch: the stance reads as before the call, for a caller
// of the host and for a script that catches the refusal, live and in a step that repeats the recording. The journal has one free entry,
// which the other player's stance takes first.
void refused_stance_leaves_nothing_in_its_batch() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto player = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_player, id}}; };
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool scripted : {false, true}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::optional<gc::GalacticReplay> tape;
        for (const bool replaying : {false, true}) {
            const std::string where = std::string("#13070 a refused stance ") + (scripted ? "of a script" : "of the host's caller")
                + (replaying ? ", in a replay, " : ", live, ") + std::to_string(workers) + " workers: ";
            auto world = take(replaying ? gc::GalacticSession::from_replay(*tape) : gc::GalacticSession::create(native_force_fixture()));
            world.set_command_journal_bound(1);
            if (replaying) {
                world.mark_repeated_step(true);
                require(world.replay_native_barrier(executor));
            }
            auto host = campaign::make_galactic_world_immediate_host(world, {}, 32);
            if (!scripted) {
                auto batch = take(host->capture());
                const auto first = batch->apply("galactic.set_stance", {player(2), player(1), auth::Value{true}});
                expect(replaying || first, where + "the first stance takes the free entry");
                const auto refused = batch->apply("galactic.set_stance", {player(1), player(2), auth::Value{true}});
                expect(!refused && refused.error().message.find("journal is full") != std::string::npos, where + "the second is refused for want of room");
                const auto read = take(batch->query("galactic.player_stance", {player(1), player(2)}));
                const auto flag = [&](std::size_t at) { return at < read.size() && std::get_if<bool>(&read[at].data) && std::get<bool>(read[at].data); };
                expect(read.size() == 2 && !flag(0) && flag(1), where + "the refused stance is not read back");
                require(host->publish(std::move(batch)));
            } else {
                campaign::GalacticStoryPlayers players;
                players.players = {{1, "Rebel", "Normal", true}, {2, "Empire", "Normal", false}};
                auth::SessionConfig config; config.galactic_clock = true;
                auth::ModuleManifest modules;
                require(modules.add("Refused.lua", R"LUA(
function main()
    local a, b = One(), Two()
    pcall(function() b.Make_Ally(a) end)
    if pcall(function() a.Make_Ally(b) end) then error('no room') end
    if a.Is_Ally(b) or not a.Is_Enemy(b) then error('the refused stance is read back') end
    Game_Message('DONE')
end
Create_Thread('main')
)LUA"));
                auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
                require(campaign::register_galactic_object_bindings(scripts, players));
                for (const auto& [name, id] : {std::pair{"One", 1}, std::pair{"Two", 2}})
                    require(scripts.register_binding(name, [id, player](auth::BindingContext&, const auth::ValueList&) {
                        return eawr::core::Result<auth::ValueList>::success({player(static_cast<std::uint64_t>(id))});
                    }));
                require(scripts.set_immediate_effect_host(host, 1));
                require(scripts.create_instance(7, "Refused.lua"));
                auth::ServiceOptions options; options.time_tick = 1;
                const auto report = take(scripts.service(executor, options));
                expect(std::any_of(report.presentation.begin(), report.presentation.end(), [](const auto& command) {
                    return command.verb == campaign::verb_game_message; }), where + "the script goes on after the refusal"
                    + (report.diagnostics.empty() ? "" : ": " + report.diagnostics.front().message));
            }
            const auto stance = campaign::read_player_stance(*world.snapshot(), 1, 2).value();
            expect(!stance.allied && stance.enemy && world.native_effects().size() == 1, where + "only the first stance is in the galaxy and in the journal");
            if (!replaying) tape = world.record();
        }
    }
}

// #6819: the agreed capture a joiner or a recovery starts from carries a changed stance and loads to the same state hash.
void stance_join_base_contract() {
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto config = native_force_fixture();
        auto game = take(eawr::campaign::GameSession::create(config));
        auto& galaxy = const_cast<gc::GalacticSession&>(game.galaxy()); // stands in for the script host's journalled write
        expect(bool(galaxy.set_player_stance(1, 2, gc::GalacticSession::PlayerStance::neutral)), "the stance write is accepted");
        take(game.step(executor));
        const auto identities = cp::game_identities(config);
        const auto base = take(cp::capture_game_agreement(game, identities));
        auto joined = cp::load_game_checkpoint(base.bytes, identities, {}, executor);
        expect(bool(joined), joined ? std::string{"the join base loads"} : joined.error().message);
        if (!joined) continue;
        auto& session = joined.value().session;
        expect(session.galaxy().canonical_state_bytes() == game.galaxy().canonical_state_bytes(), "the joiner holds the same state");
        expect(take(session.step(executor)).state_hash.get() == take(game.step(executor)).state_hash.get(),
            "the joiner steps to the same state hash");
    }
}

// GOL-17: EvaluatePerception answers the mounted equations from the completed world, equally on 1, 2, 4 and 8 workers.
void world_script_perception_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto root = std::filesystem::temp_directory_path() / ("eawr-object-perception-values-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "scripts" / "gameobject");
    std::filesystem::create_directories(root / "xml" / "ai" / "perceptualequations");
    {
        std::ofstream script(root / "scripts" / "gameobject" / "probe.lua");
        script << "function Base_Definitions() ServiceRate = 0 end\n"
                  "function main()\n"
                  "  local me = Player()\n"
                  "  local planet = Object().Get_Planet_Location()\n"
                  "  local value = EvaluatePerception('Probe_Friendly', me, planet) + 2 * EvaluatePerception('Probe_Enemy', me, planet)\n"
                  "    + 4 * EvaluatePerception('Probe_Level', me, planet) + 8 * EvaluatePerception('Probe_Nested', me, planet)\n"
                  "  me.Give_Money(value)\n"
                  "end\nCreate_Thread('main')\n";
        std::ofstream unsupported(root / "scripts" / "gameobject" / "unsupported.lua");
        unsupported << "function Base_Definitions() ServiceRate = 0 end\n"
                       "function main() EvaluatePerception('Probe_Unsupported', Player(), Object().Get_Planet_Location()) end\n"
                       "Create_Thread('main')\n";
        std::ofstream unknown(root / "scripts" / "gameobject" / "unknown.lua");
        unknown << "function Base_Definitions() ServiceRate = 0 end\n"
                   "function main() EvaluatePerception('No_Such_Equation', Player(), Object().Get_Planet_Location()) end\n"
                   "Create_Thread('main')\n";
        std::ofstream equations(root / "xml" / "ai" / "perceptualequations" / "probe.xml");
        equations << "<Equations>\n"
                     "<Probe_Friendly> Variable_Target.FriendlyForce.HasSpaceForce </Probe_Friendly>\n"
                     "<Probe_Enemy> Variable_Target.EnemyForce.HasSpaceForce </Probe_Enemy>\n"
                     "<Probe_Level> Variable_Target.StarbaseLevelUnnormalized </Probe_Level>\n"
                     "<Probe_Nested> 10.0 * Function_Probe_Level.Evaluate + 1.0 </Probe_Nested>\n"
                     "<Probe_Unsupported> Variable_Target.Hints.Whatever </Probe_Unsupported>\n"
                     "</Equations>\n";
    }
    eawr::vfs::MountSpec mount; mount.layer_id = "perception-values"; mount.data_root = root;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector{mount}));
    const std::vector<std::pair<gc::TypeId, std::string>> types{{2, "probe"}, {3, "unsupported"}, {4, "unknown"}};
    const auto content = take(campaign::GalacticObjectScripts::load(files, types));
    expect(content->perception() != nullptr && content->perception()->equation_count() == 5,
        "the mounted perception equations load with the object scripts");
    campaign::GalacticStoryPlayers players;
    players.types = {{"Station", 1}};
    const auto catalog = take(campaign::make_galactic_object_query_catalog(eawr::units::UnitTables{}, players.types));
    std::vector<std::uint8_t> reference;
    std::int64_t expected = 0;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        // The oracle: the same facts read straight from the world, by the plain definitions of the three lookups.
        const auto snapshot = world.snapshot();
        std::int64_t friendly = 0, enemy = 0, level = 0;
        for (const auto& fleet : snapshot->fleets()) {
            if (fleet.orbit != 2 || fleet.members.empty()) continue;
            if (fleet.owner == 1) friendly = 1;
            else {
                const auto relation = std::find_if(snapshot->control()->relations.begin(), snapshot->control()->relations.end(),
                    [&](const auto& row) { return row.player == 1 && row.other == fleet.owner; });
                if (relation == snapshot->control()->relations.end() || !relation->allied) enemy = 1; else friendly = 1;
            }
        }
        for (const auto& row : snapshot->production()->planets) if (row.planet == 2) level = row.space_level;
        expected = friendly + 2 * enemy + 4 * level + 8 * (10 * level + 1);
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(catalog), executor, content->perception());
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        auth::SessionConfig config; config.galactic_clock = true;
        auto scripts = take(content->create_scheduler(config));
        require(campaign::register_galactic_object_bindings(scripts, players));
        require(scripts.register_binding("Object", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 31}}});
        }));
        require(scripts.register_binding("Player", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_player, 1}}});
        }));
        require(scripts.set_immediate_effect_host(host, 4));
        require(scripts.create_instance(7, "data/scripts/gameobject/probe.lua"));
        require(scripts.create_instance(8, "data/scripts/gameobject/unsupported.lua"));
        require(scripts.create_instance(9, "data/scripts/gameobject/unknown.lua"));
        auth::ServiceOptions options; options.time_tick = 1;
        const auto report = take(scripts.service(executor, options));
        const auto after = world.snapshot()->player_economy()->players.front().credits;
        expect(after == f(100 + expected), "EvaluatePerception answers the equations from the world: " + std::to_string(expected));
        const auto mentions = [&](std::string_view text) {
            return std::count_if(report.diagnostics.begin(), report.diagnostics.end(), [&](const auto& row) {
                return row.message.find(text) != std::string::npos; });
        };
        expect(mentions("VARIABLE_TARGET.HINTS.WHATEVER") == 1, "a lookup the host cannot answer is one error of the asking thread, naming the lookup");
        expect(mentions("No_Such_Equation") == 1, "an unknown equation is one error of the asking thread, naming it");
        expect(scripts.retired_instances().empty(), "a refused perception ends the failing thread only");
        auto bytes = world.snapshot()->canonical_bytes();
        if (reference.empty()) reference = bytes;
        else expect(bytes == reference, "perception-driven object scripts leave the same world on every worker count");
    }
    expect(expected > 0, "the probe world has a friendly force at the planet");
    std::filesystem::remove_all(root);
}

// GOL-23 (#13009): the galactic Can_Move is true for a fleet linked to a planet and for nothing else; a ship's script that waits
// for its own true answer keeps waiting, through its fleet's flight and a save.
void world_script_can_move_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto object = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}; };
    // 1 or 0 as answered, -1 for no value.
    const auto can_move = [&](const auto& batch, std::uint64_t id) -> int {
        const auto answer = take(batch->query("galactic.object_can_move", {object(id)}));
        return answer.empty() ? -1 : std::get<bool>(answer.at(0).data) ? 1 : 0;
    };
    const auto fixture = [] { // the fleet 10 starts at planet 1; planet 3 lies behind planet 2
        auto config = native_force_fixture();
        config.fleets[0].orbit = 1;
        for (auto& actor : config.census->objects) if (actor.container == 10) actor.planet = 1;
        for (auto& record : config.observer->records) if (record.player == 1) record.discovered = true;
        return config;
    };
    const auto fleet = [](const gc::GalacticSession& world, gc::FleetId id) -> std::optional<gc::Fleet> {
        for (const auto& row : world.snapshot()->fleets()) if (row.id == id) return row;
        return std::nullopt;
    };
    const auto make_host = [](gc::GalacticSession& world, const eawr::sim::PartitionExecutor& executor) {
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        campaign::add_galactic_fleet_move_rules(rules, [] { return false; });
        return campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
    };

    for (const std::size_t workers : {1U, 2U, 4U, 8U}) { // a fleet leaves a planet and arrives at the next, with a further hop planned
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(fixture()));
        auto host = make_host(world, executor);
        {
            const auto batch = take(host->capture());
            expect(can_move(batch, 10) == 1, "GOL-23 a fleet at a planet can move");
            expect(can_move(batch, 20) == 0 && can_move(batch, 31) == 0, "GOL-23 a ship and a transport in that fleet cannot");
            expect(can_move(batch, 51) == 0, "GOL-23 a landed transport cannot, though its parent is the planet");
            expect(can_move(batch, 1) == 0, "GOL-23 a planet cannot");
            expect(can_move(batch, 999) == -1, "GOL-23 an unknown object answers no value");
        }
        auto batch = take(host->capture());
        const auto block = take(batch->apply("galactic.story_move", {object(10), object(3)})).at(0);
        expect(can_move(batch, 10) == 0, "GOL-23 a fleet that left in this step cannot move");
        require(host->publish(std::move(batch)));
        require(world.step(executor));
        {
            const auto flying = take(host->capture());
            expect(fleet(world, 10)->motion.transit && can_move(flying, 10) == 0 && can_move(flying, 20) == 0,
                "GOL-23 between planets neither the fleet nor its ship can move");
        }
        for (unsigned tick = 0; fleet(world, 10)->motion.transit && tick < 2000; ++tick) require(world.step(executor));
        {
            const auto arrived = take(host->capture());
            expect(fleet(world, 10)->orbit == 2 && can_move(arrived, 10) == 1 && can_move(arrived, 20) == 0,
                "GOL-23 linked to the next planet, a further hop ahead, the fleet can move again and its ship cannot");
        }
        auto next = take(host->capture());
        take(next->apply("galactic.story_move_poll", {block}));
        expect(can_move(next, 10) == 0, "GOL-23 the further hop takes the fleet off the planet again");
    }

    {   // A fleet, its squadron and the squadron's craft, created and asked in one step (GOL-09).
        using Placement = gc::GalacticSession::NativeForcePlacement;
        const eawr::sim::InlineExecutor executor;
        auto config = fixture();
        for (auto& row : config.movement->types) if (row.type == 3) row.squadron = true;
        auto world = take(gc::GalacticSession::create(config));
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        rules.placement = [](const auto&, const auto& view, auto first) {
            Placement result; result.next_id = first + 3; result.special_control = view.presence.special_control;
            result.fleets.push_back({first, 1, 1, {{first + 1, 3}}});
            result.contents.push_back({first + 1, {{first + 2, 1}}});
            for (unsigned i = 0; i < 3; ++i) {
                gc::CensusObject actor; actor.id = first + i; actor.original_type = actor.current_type = i == 1 ? 3 : 1;
                actor.owner = 1; actor.planet = 1; actor.container = i == 0 ? 1 : first + i - 1;
                actor.combat_role = i == 0 ? gc::ActorCombatRole::fleet : gc::ActorCombatRole::ordinary;
                result.originals.push_back(actor);
            }
            return eawr::core::Result<Placement>::success(std::move(result));
        };
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        campaign::add_galactic_assemble_rule(rules);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        const auto first = world.next_entity_id();
        auto batch = take(host->capture());
        take(batch->apply("galactic.spawn_unit", {auth::Value{auth::Handle{eawr::script::foc::handle_player, 1}}, object(1),
            auth::Value{auth::Handle{eawr::script::foc::handle_type, 3}}}));
        expect(can_move(batch, first) == 1 && can_move(batch, first + 1) == 0 && can_move(batch, first + 2) == 0,
            "GOL-23 a fleet created in this step can move; its squadron and the squadron's craft cannot");
        // Merged into the fleet already at the planet, still in this step, the created fleet is gone: no value, no error.
        const auto assemble = [&](std::vector<auth::Value> units) -> std::uint64_t {
            const auto answer = take(batch->apply("galactic.assemble_fleet", {auth::Value{std::move(units)}}));
            const auto* handle = answer.size() == 1 ? std::get_if<auth::Handle>(&answer[0].data) : nullptr;
            return handle ? handle->id : 0;
        };
        expect(assemble({object(first + 1)}) == first, "Assemble_Fleet answers the fleet of the created squadron");
        expect(assemble({object(10), object(first)}) == 10, "Assemble_Fleet merges the created fleet into the first one");
        expect(can_move(batch, 10) == 1 && can_move(batch, first) == -1 && can_move(batch, first + 1) == 0,
            "GOL-23 the kept fleet can move, the merged one answers no value, its squadron still cannot");
    }

    {   // The script's call: further arguments are ignored; an object that is gone answers nil, without an error.
        const eawr::sim::InlineExecutor executor;
        auto world = take(gc::GalacticSession::create(fixture()));
        auth::SessionConfig config; config.galactic_clock = true;
        auth::ModuleManifest modules;
        require(modules.add("Ask.lua", R"LUA(
function main()
    local ship, fleet = Probe(20), Probe(10)
    if ship.Can_Move() ~= false then error('the ship answered ' .. tostring(ship.Can_Move())) end
    if fleet.Can_Move() ~= true then error('the fleet answered ' .. tostring(fleet.Can_Move())) end
    if ship.Can_Move(1, 'more', ship) ~= false or fleet.Can_Move(nil) ~= true then error('an extra argument changed the answer') end
    if ship.Can_Move({extra = 1}) ~= false or fleet.Can_Move({extra = 1}) ~= true then error('a keyed table changed the answer') end
    if ship.Can_Move(function() end) ~= false or fleet.Can_Move(1, function() end) ~= true then error('a function changed the answer') end
    ship.Despawn()
    if ship.Can_Move() ~= nil then error('a dead object answered') end
    if ship.Can_Move({extra = 1}) ~= nil or ship.Can_Move(function() end) ~= nil then error('a dead object answered with an argument') end
    if Probe(999).Can_Move(1) ~= nil then error('an unknown object answered') end
    Game_Message('ASKED')
end
Create_Thread('main')
)LUA"));
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
        require(campaign::register_galactic_object_bindings(scripts, {}));
        require(scripts.register_binding("Probe", [](auth::BindingContext&, const auth::ValueList& args) {
            const auto id = static_cast<std::int32_t>(std::get<eawr::script::numeric::LuaNumber>(args.at(0).data));
            return eawr::core::Result<auth::ValueList>::success(
                {auth::Value{auth::Handle{eawr::script::foc::handle_game_object, static_cast<std::uint64_t>(id)}}});
        }));
        require(scripts.set_immediate_effect_host(make_host(world, executor), 1));
        require(scripts.create_instance(7, "Ask.lua"));
        auth::ServiceOptions options; options.time_tick = 1;
        const auto report = take(scripts.service(executor, options));
        std::string faults;
        for (const auto& row : report.diagnostics) faults += " [" + row.message + "]";
        expect(faults.empty() && report.presentation.size() == 1, "GOL-23 the script's Can_Move answers and raises nothing:" + faults);
    }

    // The mod's pattern: the ship's own script asks once a second and goes on only at true.
    const auto root = std::filesystem::temp_directory_path() / ("eawr-can-move-contract-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "scripts" / "gameobject");
    {
        std::ofstream script(root / "scripts" / "gameobject" / "waiter.lua");
        script << R"LUA(
Checks = 0
Passed = false
function Base_Definitions() ServiceRate = 0 end
function Sleep(seconds)
    local start = GetCurrentTime()
    while GetCurrentTime() - start < seconds do coroutine.yield(true) end
end
function main()
    while not Object.Can_Move() do
        Checks = Checks + 1
        Sleep(1)
    end
    Passed = true
end
)LUA";
    }
    eawr::vfs::MountSpec mount; mount.layer_id = "can-move-contract"; mount.data_root = root;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector{mount}));
    const std::vector<std::pair<gc::TypeId, std::string>> types{{1, "waiter"}};
    const auto content = take(campaign::GalacticObjectScripts::load(files, types));
    auth::SessionConfig config; config.galactic_clock = true; config.tick_duration = {1, 30};
    const auto make_scripts = [&] {
        auto scripts = take(content->create_scheduler(config));
        require(campaign::register_galactic_object_bindings(scripts, {}));
        return scripts;
    };
    const auto engine = campaign::make_galactic_object_engine(content,
        [&](gc::GalacticSession& world, const eawr::sim::PartitionExecutor& executor) {
            return eawr::core::Result<std::shared_ptr<auth::ImmediateEffectHost>>::success(make_host(world, executor));
        }, 32);
    constexpr auto ship_script = campaign::GalacticObjectScripts::instance_base + 20;
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(fixture()));
        auto scripts = make_scripts();
        std::optional<auth::ScriptScheduler> restored;
        for (unsigned tick = 0; tick < 100; ++tick) {
            if (tick == 5) require(world.submit({{world.snapshot()->completed_tick(), gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}));
            require(world.step(executor));
            expect(take(engine->service(executor, world, scripts)).diagnostics.empty(), "GOL-23 the waiting script raises no error");
            if (restored) {
                expect(take(engine->service(executor, world, *restored)).diagnostics.empty()
                    && take(restored->state_hash()) == take(scripts.state_hash()), "GOL-23 a script restored while it waits goes on alike");
            } else if (tick == 45) { // between two questions
                const auto saved = take(scripts.save());
                restored.emplace(make_scripts());
                require(restored->load(saved));
            }
        }
        const auto running = scripts.instances();
        const auto checks = take(scripts.read_global(ship_script, "Checks"));
        const auto passed = take(scripts.read_global(ship_script, "Passed"));
        const auto* count = checks ? std::get_if<eawr::script::numeric::LuaNumber>(&checks->data) : nullptr;
        const auto asked = count ? static_cast<std::int32_t>(*count) : -1;
        const auto* went_on = passed ? std::get_if<bool>(&passed->data) : nullptr;
        expect(std::binary_search(running.begin(), running.end(), ship_script) && asked >= 3 && asked <= 4 && went_on && !*went_on,
            "GOL-23 the ship's script asks once a second, stays alive and never goes on: " + std::to_string(asked) + " questions");
        const auto bytes = take(scripts.save());
        if (reference.empty()) reference = bytes;
        else expect(bytes == reference, "GOL-23 the waiting scripts are equal on 1/2/4/8 workers");
    }
    std::filesystem::remove_all(root);
}

// #6963: a mod's stand-in unit for an orbital structure leaves the fleet slot by SCRIPT, not by an engine rule: its own object
// script compares the planet it started at with `Get_Planet_Location()` and despawns itself when they differ, and a structure
// script respawns a replacement. The engine hooks that needs: (1) the planet of a fleet member is no value in transit,
// (2) a member of a moving fleet can be despawned and leaves no dangling row, (3) a replacement can be created at the origin,
// (4) the same bytes on 1/2/4/8 workers. A fleet that stays put keeps the member (control). No object name is read.
void orbital_stand_in_leaves_by_script_contract() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    // The stand-in's script, reduced to the departure test of the mod's own: the start planet is the one the fleet is
    // orbiting (planet 2), so a no-value answer (in transit) or any other planet is a departure.
    const char* const leave_script = R"LUA(
function Base_Definitions() ServiceRate = 0 end
function main()
    local me = Object()
    local here = me.Get_Planet_Location()
    if here == nil then
        me.Despawn()
    end
end
Create_Thread('main')
)LUA";
    const auto in_fleet = [](const gc::GalacticSession& world, eawr::sim::EntityId actor) {
        for (const auto& fleet : world.snapshot()->fleets())
            for (const auto& member : fleet.members) if (member.id == actor) return true;
        return false;
    };
    const auto live = [](const gc::GalacticSession& world, eawr::sim::EntityId actor) {
        const auto rows = world.snapshot()->actor_records();
        return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.id == actor && !row.dead && !row.delete_pending; });
    };
    const auto run = [&](const eawr::sim::PartitionExecutor& executor, const bool move) {
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        if (move) {
            require(world.submit({{world.snapshot()->completed_tick(), gc::SeatId{1}, 1}, gc::MoveFleet{10, {2, 1}, {}}}));
            const auto stepped = world.step(executor); require(stepped);
        }
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), executor);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        auth::SessionConfig config; config.galactic_clock = true;
        auth::ModuleManifest modules;
        require(modules.add("Leave.lua", leave_script));
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
        require(campaign::register_galactic_object_bindings(scripts, {}));
        require(scripts.register_binding("Object", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 20}}});
        }));
        require(scripts.set_immediate_effect_host(host, 1));
        require(scripts.create_instance(7, "Leave.lua"));
        auth::ServiceOptions options; options.time_tick = 1;
        const auto report = take(scripts.service(executor, options));
        expect(report.diagnostics.empty(), "the stand-in's script runs without a script error");
        return world.snapshot()->canonical_bytes();
    };
    const eawr::sim::InlineExecutor inline_executor;
    {   // Control: the fleet stays in orbit, the script finds its planet, nothing is despawned.
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        expect(live(world, 20) && in_fleet(world, 20), "the stand-in is a live fleet member at the start");
        const auto kept = run(inline_executor, false);
        auto other = take(gc::GalacticSession::create(native_force_fixture()));
        expect(kept == other.snapshot()->canonical_bytes(), "a fleet that stays put keeps its stand-in: the script changes nothing");
    }
    {   // Departure: in transit the planet is no value, the script despawns the member, the fleet keeps its other members.
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        require(world.submit({{world.snapshot()->completed_tick(), gc::SeatId{1}, 1}, gc::MoveFleet{10, {2, 1}, {}}}));
        const auto stepped = world.step(inline_executor); require(stepped);
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), inline_executor);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        auto batch = take(host->capture());
        const auth::Value member{auth::Handle{eawr::script::foc::handle_game_object, 20}};
        const auto planet_answer = take(batch->query("galactic.object_planet", {member}));
        expect(planet_answer.empty(), "a fleet member in transit has no planet location (no value)");
        const auto valid = take(batch->query("galactic.object_valid", {member}));
        expect(valid.size() == 1 && std::get<bool>(valid.front().data), "the member is still a valid object in transit");
        batch.reset();
        const auto bytes = run(inline_executor, true);
        auto moved = take(gc::GalacticSession::create(native_force_fixture()));
        require(moved.submit({{moved.snapshot()->completed_tick(), gc::SeatId{1}, 1}, gc::MoveFleet{10, {2, 1}, {}}}));
        { const auto again = moved.step(inline_executor); require(again); }
        expect(bytes != moved.snapshot()->canonical_bytes(), "the departure script changed the world: the stand-in was despawned");
    }
    std::vector<std::uint8_t> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto bytes = run(executor, true);
        if (reference.empty()) reference = bytes;
        else expect(bytes == reference, "the departure script leaves the same world on every worker count");
    }
    {   // The member is gone from the fleet and every row, and a replacement can be created at the origin planet.
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        require(world.submit({{world.snapshot()->completed_tick(), gc::SeatId{1}, 1}, gc::MoveFleet{10, {2, 1}, {}}}));
        { const auto stepped = world.step(inline_executor); require(stepped); }
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        rules.placement = [](const auto&, const auto& view, auto first) {
            gc::GalacticSession::NativeForcePlacement result; result.next_id = first + 1;
            result.special_control = view.presence.special_control;
            result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
            gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
            actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
            result.originals.push_back(actor);
            return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
        };
        campaign::add_galactic_object_world_rules(rules, std::make_shared<const campaign::GalacticObjectQueryCatalog>(), inline_executor);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        auto batch = take(host->capture());
        const auth::Value member{auth::Handle{eawr::script::foc::handle_game_object, 20}};
        require(batch->apply("galactic.object_despawn", {member}));
        const auth::Value player{auth::Handle{eawr::script::foc::handle_player, 1}};
        const auth::Value origin{auth::Handle{eawr::script::foc::handle_game_object, 2}};
        const auth::Value type{auth::Handle{eawr::script::foc::handle_type, 1}};
        const auto made = take(batch->apply("galactic.spawn_unit", {player, origin, type}));
        const auto created = std::get<std::vector<auth::Value>>(made.front().data).front();
        require(host->publish(std::move(batch)));
        const auto created_id = std::get<auth::Handle>(created.data).id;
        expect(!live(world, 20) && !in_fleet(world, 20), "a despawned member of a moving fleet leaves the fleet and the census");
        expect(live(world, created_id), "the replacement exists at the origin planet after the despawn");
        const auto rows = world.snapshot()->actor_records();
        expect(std::none_of(rows.begin(), rows.end(), [](const auto& row) { return row.container == 20; }),
            "no row still names the despawned member as its container");
    }
}

void world_immediate_host_contract() {
    namespace auth = eawr::script::authoritative;
    namespace ga = eawr::script::foc::galactic_ai;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    using Change = gc::GalacticSession::NativeActorChange;
    using Values = eawr::core::Result<auth::ValueList>;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto place = [](eawr::sim::EntityId first, const auto& special) {
        Placement result; result.next_id = first + 1; result.special_control = special;
        result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
        result.originals.push_back(actor); return result;
    };
    const auto handle = [](std::uint32_t kind, std::uint64_t id) { return auth::Value{auth::Handle{kind, id}}; };
    const auto object = [&](std::uint64_t id) { return handle(eawr::script::foc::handle_game_object, id); };
    const auto player = [&](std::uint64_t id) { return handle(eawr::script::foc::handle_player, id); };
    std::vector<std::uint8_t> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto world = take(gc::GalacticSession::create(native_force_fixture()));
        std::vector<std::vector<Change>> delivered;
        world.set_native_actor_changes_handler([&](const auto&, auto changes) {
            delivered.emplace_back(changes.begin(), changes.end()); return eawr::core::Result<void>::success();
        });
        std::vector<gc::GalacticSession::CreditNotification> notices;
        world.set_credit_notification_handler([&](const auto& notice) { notices.push_back(notice); return eawr::core::Result<void>::success(); });
        bool marked{};
        eawr::campaign::GalacticWorldImmediateRules rules;
        rules.placement = [&](const ga::ActionRequest&, const auto& view, auto first) {
            return eawr::core::Result<Placement>::success(place(first, view.presence.special_control));
        };
        rules.ai_players = {1}; rules.credit_multipliers = {{1, f(1)}};
        rules.executor = [&executor] { return &executor; };
        rules.verbs.emplace("test.mark", [&marked](eawr::campaign::GalacticWorldBatch& batch, const auth::ValueList&) {
            batch.on_publish([&marked](gc::GalacticSession&) { marked = true; return eawr::core::Result<void>::success(); });
            return Values::success({});
        });
        auto host = eawr::campaign::make_galactic_world_immediate_host(world, rules, 32);
        auto batch = take(host->capture());
        const auto made = take(batch->apply("galactic.spawn_unit", {player(1), object(2), handle(eawr::script::foc::handle_type, 1)}));
        const auto* list = made.size() == 1 ? std::get_if<std::vector<auth::Value>>(&made[0].data) : nullptr;
        expect(list && list->size() == 1, "Spawn_Unit returns a one-element table");
        if (!list || list->size() != 1) return;
        const auto spawned = std::get<auth::Handle>(list->front().data).id;
        const auto prevented = take(batch->apply("galactic.story_prevent_ai_usage", {object(spawned), auth::Value{true}}));
        expect(prevented.size() == 1 && std::get<bool>(prevented[0].data), "Prevent_AI_Usage on the new object of an AI owner is accepted");
        require(batch->apply("galactic.prefer_ground", {object(20), auth::Value{false}}));
        require(batch->apply("galactic.give_money", {player(1), auth::Value::number(eawr::script::numeric::LuaNumber(500))}));
        require(batch->apply("test.mark", {}));
        const auto valid = take(batch->query("galactic.created_valid", {object(spawned)}));
        const auto credits = take(batch->query("galactic.credits", {player(1)}));
        expect(valid.size() == 1 && std::get<bool>(valid[0].data)
            && credits.size() == 1 && std::get<eawr::script::numeric::LuaNumber>(credits[0].data) == eawr::script::numeric::from_fixed(f(600)),
            "the batch answers its own creations and credits");
        expect(delivered.empty() && notices.empty() && !marked, "nothing of the batch reaches the AI or the world before it publishes");
        require(host->publish(std::move(batch)));
        expect(delivered.size() == 1 && delivered[0].size() == 3
            && delivered[0][0].kind == Change::Kind::created && delivered[0][0].actor == spawned
            && delivered[0][1].kind == Change::Kind::changed && delivered[0][1].actor == spawned
            && delivered[0][1].prevent_ai_usage == std::optional<bool>(true) && !delivered[0][1].prefer_ground
            && delivered[0][2].actor == 20 && delivered[0][2].prefer_ground == std::optional<bool>(false),
            "the birth and the AI-usage writes reach the AI as one notification, in call order");
        // The story ran before this player's first service and therefore before its pool exists.
        ga::QualifiedFreestore late_pool;
        ga::FreestoreFacts fact; fact.object.id = spawned; fact.object.type = 1; fact.current_type = 1;
        fact.object.owner = 1; fact.object.planet = fact.parent = 2;
        fact.object.directly_parented_to_planet = fact.parent_is_planet = true;
        fact = ga::ordinary_freestore_birth(fact); fact.unit_ai = true;
        require(late_pool.update(fact));
        fact.object.id = 20; require(late_pool.update(fact));
        const std::array<eawr::sim::EntityId, 1> initial_offers{spawned};
        require(eawr::campaign::initialize_freestore_with_world_usage(late_pool, 1, initial_offers, world.snapshot()->actor_records()));
        expect(late_pool.initialized(1) && !late_pool.contains(1, spawned) && !late_pool.facts(20)->prefer_ground,
            "story AI-usage facts before first player service seed the later pool");
        expect(notices.size() == 1 && notices[0].kind == gc::GalacticSession::CreditNotification::Kind::windfall
            && notices[0].player == 1 && notices[0].amount == f(500) && notices[0].credits == f(600) && marked,
            "Give_Money's windfall is notified at publication, and the caller's own world write runs then");
        // RGC-178 / L-57 answers from world data: a human owner has no AI pool; a non-actor is not known. A discarded batch
        // publishes nothing; an unknown verb is a missing API.
        auto refused = take(host->capture());
        const auto pool = take(refused->apply("galactic.story_prevent_ai_usage", {object(22), auth::Value{true}}));
        const auto unknown = take(refused->apply("galactic.story_prevent_ai_usage", {object(999999), auth::Value{true}}));
        expect(pool.size() == 2 && !std::get<bool>(pool[0].data) && std::get<std::string>(pool[1].data) == "pool"
            && unknown.size() == 2 && std::get<std::string>(unknown[1].data) == "actor", "refusals name the pool and the actor");
        const auto missing = refused->apply("galactic.object_despawn", {object(20)});
        expect(!missing && missing.error().code == eawr::script::authoritative::codes::missing_api,
            "a verb the host does not have is a missing API, not a silent success");
        refused.reset();
        expect(delivered.size() == 1 && notices.size() == 1, "a discarded batch publishes nothing");
        const auto before_fact_change = world.state_sha256();
        require(world.set_story_ai_usage(20, {}, true));
        expect(world.state_sha256() != before_fact_change, "world actor AI-usage fact contributes to the world hash");
        require(world.set_story_ai_usage(20, {}, false));
        {
            // #6933: inside a snapshot batch a write only marks the snapshot stale; a read still sees the last write, and
            // the batch's end publishes the same state an immediate republication would have.
            const auto prefer = [&] {
                const auto records = world.snapshot()->actor_records();
                const auto at = std::find_if(records.begin(), records.end(), [](const auto& row) { return row.id == 20; });
                return at == records.end() ? std::optional<bool>{} : at->story_prefer_ground;
            };
            world.begin_snapshot_batch();
            require(world.set_story_ai_usage(20, {}, true));
            const auto inside_first = world.snapshot();
            expect(prefer() == std::optional<bool>(true), "a read inside the batch sees the first write");
            require(world.set_story_ai_usage(20, {}, false));
            require(world.set_story_ai_usage(20, {}, true));
            world.end_snapshot_batch();
            expect(prefer() == std::optional<bool>(true) && world.snapshot() != inside_first,
                "the batch's end publishes the last write as a fresh snapshot");
            require(world.set_story_ai_usage(20, {}, false));
            expect(prefer() == std::optional<bool>(false), "after the batch an immediate write publishes at once");
        }
        const auto saved_world = take(world.save_checkpoint_state());
        auto restored_world = take(gc::GalacticSession::from_replay(world.record()));
        require(restored_world.load_checkpoint_state(saved_world));
        expect(take(restored_world.save_checkpoint_state()) == saved_world,
            "world-owned story usage facts survive checkpoint restore");
        auto replay = take(gc::GalacticSession::from_replay(world.record()));
        ga::NativeActions::bind_economic_replay_owners(replay, [&](const auto&, const auto& snapshot, auto first) {
            return eawr::core::Result<Placement>::success(place(first, snapshot.control()->planets[1].special_control));
        });
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), "the published batch's journal replays the same world");
        const auto bytes = world.canonical_state_bytes();
        if (reference.empty()) reference = bytes;
        expect(bytes == reference, "the world host publishes the same world on 1/2/4/8 workers");
    }
}
void native_force_reconciliation() {
    using Shadow = gc::GalacticSession::NativeActionShadow;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    using OptionalPlacement = eawr::core::Result<std::optional<Placement>>;
    namespace ga = eawr::script::foc::galactic_ai;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto config = native_force_fixture();
    const gc::GalacticSession::NativeProductionRequest input{1, 2, 1, {}};
    const auto place = [](eawr::sim::EntityId first, const auto& special) {
        Placement result; result.next_id = first + 1; result.special_control = special;
        result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
        result.originals.push_back(actor); return result;
    };
    const eawr::sim::InlineExecutor executor;
    const auto capture = [&](gc::GalacticSession& world, bool empty = false) {
        std::vector<Shadow::IntentRecord> intents;
        auto root = take(world.begin_native_actions(1, 32));
        auto own = take(root.fork_player(1, root.next_entity_id() + gc::galactic_max_objects, 32, {},
            [&](auto, auto intent) { intents.push_back(std::move(intent)); }));
        static_cast<void>(take(own.create_force(input, [&](const auto& view, auto first) {
            auto result = place(first, view.presence.special_control);
            if (empty) { result = {}; result.next_id = first; result.starbase = gc::ControlBase{1, 2}; result.starbase_type = 1; }
            return eawr::core::Result<Placement>::success(std::move(result));
        }, executor)));
        return intents;
    };
    auto accepted = take(gc::GalacticSession::create(config)); auto oracle = take(gc::GalacticSession::create(config));
    const auto intents = capture(accepted); expect(intents.size() == 1, "private force emits its exact actor/allocation intent");
    if (intents.size() != 1) return;
    unsigned builders{}, notices{};
    accepted.set_native_actor_changes_handler([&](const auto&, auto changes) {
        ++notices; expect(changes.size() == 1, "canonical force emits its actual actor birth once");
        return eawr::core::Result<void>::success();
    });
    const auto actual = take(accepted.readmit_native_force(intents.front(), [&](const auto& view, auto first) {
        ++builders; return OptionalPlacement::success(place(first, view.presence.special_control));
    }, executor));
    require(oracle.reserve_native_identity_frontier(oracle.next_entity_id(), intents.front().first_id));
    const auto direct = take(oracle.create_native_force(input, [&](const auto& snapshot, auto first) {
        return eawr::core::Result<Placement>::success(place(first, snapshot.control()->planets[1].special_control));
    }));
    ga::ActionRequest action; action.kind = ga::ActionKind::magic; action.player = 1; action.target = 2; action.type = 1;
    require(accepted.append_native_effect(gc::NativeEffectKind::magic, ga::economic_replay::magic(action, actual.actors)));
    require(oracle.append_native_effect(gc::NativeEffectKind::magic, ga::economic_replay::magic(action, direct)));
    expect(actual.admitted && actual.actors == direct && builders == 1 && notices == 1
        && accepted.canonical_state_bytes() == oracle.canonical_state_bytes() && accepted.record() == oracle.record(),
        "canonical force probes current inputs once and constructs exactly the retained actors with actual-only journal");
    auto replay = take(gc::GalacticSession::from_replay(accepted.record()));
    ga::NativeActions::bind_economic_replay_owners(replay, [&](const auto&, const auto& snapshot, auto first) {
        return eawr::core::Result<Placement>::success(place(first, snapshot.control()->planets[1].special_control));
    });
    require(replay.replay_native_barrier(executor));
    expect(replay.canonical_state_bytes() == accepted.canonical_state_bytes(), "actual force constructor and its reserved gap reconstruct identically");
    const auto before = accepted.canonical_state_bytes();
    expect(!accepted.readmit_native_force(intents.front(), [](const auto&, auto) { return OptionalPlacement::success({}); }, executor)
        && accepted.canonical_state_bytes() == before, "consumed force spans cannot be admitted twice");
    for (const bool shape : {false, true}) {
        auto refused = take(gc::GalacticSession::create(config)); const auto projected = capture(refused);
        const auto receipt = take(refused.readmit_native_force(projected.front(), [&](const auto& view, auto first) {
            if (!shape) return OptionalPlacement::success({});
            auto result = place(first, view.presence.special_control); ++result.next_id;
            return OptionalPlacement::success(std::move(result));
        }, executor));
        expect(!receipt.admitted && receipt.actors.empty() && refused.next_entity_id() == projected.front().next_id
            && !refused.snapshot()->current_type(projected.front().first_id)
            && refused.record().native_effects.size() == 1 && refused.record().native_effects.back().kind == gc::NativeEffectKind::identity_reservation,
            "ordinary or changed-shape force refusal burns exactly the provisional span without actor birth or fake magic effect");
    }
    auto failed = take(gc::GalacticSession::create(config)); const auto projected = capture(failed);
    const auto stable = failed.canonical_state_bytes();
    const auto error = failed.readmit_native_force(projected.front(), [](const auto&, auto) {
        eawr::core::Diagnostic diagnostic; diagnostic.code = "test.force"; diagnostic.message = "missing constructor facts";
        return OptionalPlacement::failure(std::move(diagnostic));
    }, executor);
    expect(!error && error.error().code == "test.force" && failed.canonical_state_bytes() == stable,
        "programming/content failures retain their error instead of being swallowed as ordinary refusal");
    auto zero = take(gc::GalacticSession::create(config)); const auto zero_intents = capture(zero, true); const auto first = zero.next_entity_id();
    const auto base = take(zero.readmit_native_force(zero_intents.front(), [](const auto&, auto frontier) {
        Placement result; result.next_id = frontier; result.starbase = gc::ControlBase{1, 2}; result.starbase_type = 1;
        return OptionalPlacement::success(std::move(result));
    }, executor));
    expect(base.admitted && base.actors.empty() && zero.next_entity_id() == first
        && zero.snapshot()->control()->planets[1].starbase == gc::ControlBase{1, 2},
        "zero-allocation force writes admit without burning an unused owner identity block");
}
// WST-126 (#12996): a script's Set_Tech_Level, Lock_Tech and Unlock_Tech reserve the journal entry their commit writes, as its Invade
// does. A call without room is an error of the script and the session goes on; no call spends the entry another call reserved. A
// replay with the same scripts refuses what the live game refused, and nothing else.
void script_technology_calls_reserve_their_journal_entry() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace st = gc::story;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto root = std::filesystem::temp_directory_path() / ("eawr-story-technology-room-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Clean {
        std::filesystem::path path;
        ~Clean() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } clean{root};
    constexpr gc::TypeId locked_type = 3;
    auto config = native_force_fixture(); // fleet 10 of player 1 orbits player 2's planet 2 with the transports 21 and 31
    config.planets[1].owner = 2; config.control->planets[1].ground_base = {2, 1};
    for (auto& row : config.observer->planets) if (row.planet == 2) row.current_owner = row.current_controller = 2;
    config.production->technology_types = {{locked_type, 0, false, false, {1}}};
    st::EventDef arm; arm.name = "ARM"; arm.type = "STORY_AI_NOTIFICATION"; arm.params[1] = {"Arm_Note"};
    st::SubPlotDef plot; plot.name = "Room.xml"; plot.script = "Room_Script"; plot.owner = 1; plot.events = {arm};

    struct Call { std::string name, line; gc::NativeEffectKind kind; };
    const std::vector<Call> calls{
        {"Set_Tech_Level", "Find_Player(\"Alpha\").Set_Tech_Level(1)", gc::NativeEffectKind::technology},
        {"Lock_Tech", "Find_Player(\"Alpha\").Lock_Tech(Find_Object_Type(\"Crew\"))", gc::NativeEffectKind::production_lock},
        {"Unlock_Tech", "Find_Player(\"Alpha\").Unlock_Tech(Find_Object_Type(\"Crew\"))", gc::NativeEffectKind::production_lock}};
    const std::string event = "            Story_Event(\"Arm_Note\")\n", pump = "            coroutine.yield(true)\n";
    const auto line = [](const std::string& call) { return "            " + call + "\n"; };
    const auto caught = [](const std::string& call) {
        return "            if not pcall(function() " + call + " end) then Story_Event(\"Arm_Note\") end\n";
    };
    const std::string invade = "Probe_Fleet().Invade()";
    // `room`: the journal entries of the run. `kinds`: what they hold at its end. `refused`: a call ends the script for want of room.
    // `event`: the script reached its event. `resident`: the script runs as the campaign's scoring script does, before the galactic
    // mode of a step (GFS-02). `hosted`: the scheduler has the ordered world host. `rewards`: the plot's rewards with their first two
    // parameters, one event each, woken by the notes Reward_0, Reward_1 and so on. `level`: where every player's tech level starts.
    struct Case {
        std::string name, body; std::uint64_t room{}; std::vector<gc::NativeEffectKind> kinds; bool refused{}, event{}, resident{}, hosted{true};
        std::vector<std::array<std::string, 3>> rewards{}; std::int64_t level{};
    };
    const auto notes_of = [](const std::size_t count) {
        std::string sent;
        for (std::size_t at = 0; at < count; ++at) sent += "            Story_Event(\"Reward_" + std::to_string(at) + "\")\n";
        return sent;
    };
    std::vector<Case> cases;
    for (std::size_t at = 0; at < calls.size(); ++at) {
        const auto& call = calls[at];
        const auto& other = calls[(at + 1) % calls.size()];
        for (const bool resident : {false, true}) {
            const std::string who = call.name + (resident ? " of a resident script" : "");
            cases.push_back({who + " with one free entry", line(call.line) + event, 1, {call.kind}, false, true, resident});
            cases.push_back({who + " at a full journal", line(call.line) + pump + line(call.line) + event, 1, {call.kind}, true, false, resident});
            cases.push_back({who + ", then " + other.name + ", with one free entry", line(call.line) + caught(other.line), 1, {call.kind}, false, true, resident});
            cases.push_back({who + ", then " + other.name + ", with two free entries", line(call.line) + line(other.line) + event, 2,
                {call.kind, other.kind}, false, true, resident});
            cases.push_back({who + ", then Invade, with one free entry", line(call.line) + caught(invade), 1, {call.kind}, false, true, resident});
            cases.push_back({who + " after Invade, with one free entry", line(invade) + caught(call.line), 1, {gc::NativeEffectKind::story_reward}, false, true, resident});
        }
        // The reward of the plot's own event takes the last entry at the frontier where the resident script calls next.
        cases.push_back({call.name + " of a resident script after a story reward took the last entry",
            notes_of(1) + pump + line(call.line) + event, 1, {gc::NativeEffectKind::technology}, true, false, true, true, {{"SET_TECH_LEVEL", "Alpha", "1"}}});
        // A reward that the provider declined wrote nothing, so the one free entry is the script's.
        const std::string reward_first = notes_of(1) + pump + line(call.line) + event;
        cases.push_back({call.name + " of a resident script after a declined SET_TECH_LEVEL reward", reward_first, 1, {call.kind}, false, true, true, true,
            {{"SET_TECH_LEVEL", "Alpha", std::to_string(gc::supported_tech_level(config) + 1)}}});
        for (const std::string lock : {"LOCK_UNIT", "BUILDABLE_UNIT"}) {
            cases.push_back({call.name + " of a resident script after a declined " + lock + " reward", reward_first, 1, {call.kind}, false, true, true, true,
                {{lock, "Unknown_Type", ""}}});
            cases.push_back({call.name + " of a resident script after an accepted " + lock + " reward took the last entry", reward_first, 1,
                {gc::NativeEffectKind::production_lock}, true, false, true, true, {{lock, "Crew", ""}}});
        }
        cases.push_back({call.name + " at a journal without any entry", line(call.line) + event, 0, {}, true, false});
        cases.push_back({call.name + " at a full journal without a world host", line(call.line) + event, 0, {}, false, true, false, false});
    }
    // A maximum below the current level is declined, and the same reward is taken once another one has lowered the level. The replay
    // keeps the order in which the plot wrote: with room for one entry more the resident script's call is taken, without it refused.
    using Reward = std::array<std::string, 3>;
    const Reward cap{"SET_MAX_TECH_LEVEL", "Alpha", "1"}, down{"SET_TECH_LEVEL", "Alpha", "1"}, up{"SET_TECH_LEVEL", "Alpha", "2"};
    const Reward beta_cap{"SET_MAX_TECH_LEVEL", "Beta", "1"}, beta_down{"SET_TECH_LEVEL", "Beta", "1"};
    const Reward lock_unit{"LOCK_UNIT", "Crew", ""}, buildable{"BUILDABLE_UNIT", "Crew", ""};
    constexpr auto level_entry = gc::NativeEffectKind::technology, lock_entry = gc::NativeEffectKind::production_lock;
    struct Order { std::string name; std::vector<Reward> rewards; std::vector<gc::NativeEffectKind> written; };
    for (const auto& [name, rewards, written] : {
             Order{"a declined maximum, the level, the maximum", {cap, down, cap}, {level_entry, level_entry}},
             Order{"a declined maximum and the level", {cap, down}, {level_entry}},
             Order{"the level and the maximum", {down, cap}, {level_entry, level_entry}},
             Order{"two declined maxima, the level, two maxima", {cap, cap, down, cap, cap}, {level_entry, level_entry, level_entry}},
             Order{"a maximum declined again after the level went up", {down, cap, up, cap, down, cap},
                 {level_entry, level_entry, level_entry, level_entry, level_entry}},
             Order{"a declined maximum beside another player's level and maximum", {cap, beta_down, beta_cap}, {level_entry, level_entry}},
             Order{"the maxima and levels of two players in turn", {cap, beta_cap, beta_down, down, beta_cap, cap},
                 {level_entry, level_entry, level_entry, level_entry}},
             Order{"another player's declined maximum last", {down, cap, beta_cap}, {level_entry, level_entry}},
             Order{"type locks between a declined maximum, the level and the maximum", {cap, lock_unit, down, buildable, cap},
                 {lock_entry, level_entry, lock_entry, level_entry}}})
        for (const bool fits : {true, false}) {
            auto kinds = written;
            if (fits) kinds.push_back(level_entry);
            cases.push_back({"Set_Tech_Level of a resident script after " + name + (fits ? ", with one free entry" : ", at a full journal"),
                notes_of(rewards.size()) + pump + line(calls.front().line) + event, written.size() + (fits ? 1U : 0U), kinds, !fits, fits, true, true, rewards, 2});
        }
    std::size_t number{};
    for (const auto& row : cases) {
        auto own = plot;
        for (std::size_t at = 0; at < row.rewards.size(); ++at) {
            st::EventDef paid; paid.name = "PAID_" + std::to_string(at); paid.type = "STORY_AI_NOTIFICATION";
            paid.params[1] = {"Reward_" + std::to_string(at)}; paid.reward_type = row.rewards[at][0];
            for (std::size_t slot = 0; slot < 2; ++slot)
                if (!row.rewards[at][slot + 1].empty()) paid.reward_params[slot] = {row.rewards[at][slot + 1]};
            own.events.push_back(std::move(paid));
        }
        auto start = config;
        if (row.level) for (auto& account : start.player_economy->players) {
            account.current_tech = row.level; account.maximum_tech = std::max<std::int64_t>(account.maximum_tech, 5);
        }
        const std::vector<st::SubPlotDef> plots{own};
        const auto data = root / std::to_string(number++);
        std::filesystem::create_directories(data / "scripts" / "story");
        {
            std::ofstream script(data / "scripts" / "story" / "Room_Script.lua", std::ios::binary);
            if (row.resident) script << "function Base_Definitions() ServiceRate = 0 end\n";
            script << "Pumps = 0\nfunction Story_Event_Trigger(name) end\nfunction main()\n    while true do\n"
                      "        Pumps = Pumps + 1\n        if Pumps == 3 then\n"
                   << row.body
                   << "        end\n        coroutine.yield(true)\n    end\nend\n";
        }
        eawr::vfs::MountSpec mount; mount.layer_id = "story-technology-room"; mount.data_root = data;
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        const auto content = take(campaign::GalacticStoryScripts::load(files, plots));
        std::string reference;
        std::optional<gc::GalacticReplay> tape;
        for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool replaying : {false, true}) {
            if (replaying && row.kinds.empty()) continue; // nothing is recorded, so the run would be live again
            const std::string where = "WST-126 " + row.name + (replaying ? ", in a replay" : ", live") + ", " + std::to_string(workers) + " workers: ";
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = replaying ? take(campaign::GameSession::from_replay(*tape)) : take(campaign::GameSession::create(start));
            game.set_story_identities({{1, "A"}, {2, "B"}, {3, "C"}}, {{1, "ALPHA"}, {2, "BETA"}, {3, "GAMMA"}},
                {{1, "SHIP"}, {2, "TRANSPORT"}, {3, "CREW"}});
            campaign::GalacticStoryPlayers players;
            players.factions = {"Alpha", "Beta", "Gamma"};
            players.players = {{1, "Alpha"}, {2, "Beta"}, {3, "Gamma"}};
            players.types = {{"Crew", locked_type}};
            auth::SessionConfig scheduler;
            scheduler.seed = config.seed; scheduler.galactic_clock = true; scheduler.tick_duration = {1, 30};
            const auto link = std::make_shared<campaign::GalacticStoryLink>();
            auto story = take(campaign::create_galactic_story_scheduler(*content, scheduler, false, players, {}, {}, link));
            require(story.register_binding("Probe_Fleet", [](auth::BindingContext&, const auth::ValueList&) {
                return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 10}}});
            }));
            std::vector<std::string> notes;
            require(campaign::start_galactic_story_scripts(story, *content, notes));
            expect(notes.empty(), where + "the script starts");
            st::Config names; names.factions = {{"ALPHA", 1}, {"BETA", 2}};
            require(game.install_story(names, {{1, "plot.xml"}}, plots));
            require(game.install_galactic_scripts(take(auth::ScriptScheduler::create(scheduler, {})), std::move(story)));
            game.bind_story_scripts(content);
            if (row.resident) game.galactic_scripts()->set_story_resident_instances({content->entries().front().instance});
            game.set_story_rewards([](gc::GalacticSession& owner, const st::Triggered& record, const eawr::sim::PartitionExecutor&) {
                using Applied = eawr::core::Result<campaign::GameSession::StoryRewardOutcome>;
                const auto parameter = [&](const std::size_t slot) {
                    return record.reward_params[slot].empty() ? std::string{} : record.reward_params[slot].front();
                };
                if (record.reward_type == "SET_TECH_LEVEL" && std::stoll(parameter(1)) > gc::supported_tech_level(owner.setup()))
                    return Applied::success({false, "past the highest supported tech level"});
                if (parameter(0) == "Unknown_Type") return Applied::success({false, "names no registered original type"});
                const bool maximum = record.reward_type == "SET_MAX_TECH_LEVEL";
                if (record.reward_type != "SET_TECH_LEVEL" && !maximum) {
                    const bool scripted = record.reward_type.ends_with("_TECH");
                    const auto moved = owner.apply_production_lock(scripted
                        ? gc::GalacticSession::script_tech_write(record.owner, locked_type, record.reward_type == "UNLOCK_TECH")
                        : record.reward_type == "LOCK_UNIT" ? gc::GalacticSession::ProductionLockWrite{record.owner, 0, locked_type, false}
                                                            : gc::GalacticSession::ProductionLockWrite{record.owner, locked_type, 0, false});
                    return moved ? Applied::success({true, {}}) : Applied::failure(moved.error());
                }
                gc::GalacticSession::TechnologyWrite write;
                write.player = parameter(0) == "Beta" ? 2 : 1; write.target = std::stoll(parameter(1));
                write.maximum = maximum ? gc::GalacticSession::TechnologyMaximum::set_only : gc::GalacticSession::TechnologyMaximum::raise_to_target;
                const auto view = owner.snapshot();
                for (const auto& account : view->player_economy()->players)
                    if (maximum && account.player == write.player && write.target < account.current_tech)
                        return Applied::success({false, "maximum below current"});
                const auto written = owner.set_technology(write);
                return written ? Applied::success({true, {}}) : Applied::failure(written.error());
            });
            auto& world = game.galactic_scripts()->parent_world();
            if (replaying) world.set_native_effect_replayer(gc::NativeEffectKind::story_reward, [](auto& owner, const auto& effect, const auto&) {
                return campaign::replay_scripted_invasion(owner, effect);
            });
            if (row.hosted) {
                campaign::GalacticWorldImmediateRules rules; rules.credit_multipliers.emplace(1, f(1));
                campaign::add_galactic_fleet_move_rules(rules, [] { return false; });
                require(game.galactic_scripts()->story_scheduler().set_immediate_effect_host(
                    campaign::make_galactic_world_immediate_host(world, std::move(rules), 32), 4));
            }
            link->set_invasion([&world](const auto planet, const auto transports) {
                world.note_native_output_published();
                return campaign::land_scripted_invasion(world, std::nullopt, planet, transports);
            });
            require(game.connect_story_link(link));
            world.set_command_journal_bound(row.room);
            std::string failure; bool refused{};
            const int steps = replaying ? static_cast<int>(tape->final_tick_count) : 8;
            for (int step = 0; step < steps && failure.empty(); ++step) {
                const auto stepped = game.step(executor);
                if (!stepped) { failure = stepped.error().message; break; }
                for (const auto& diagnostic : stepped.value().diagnostics)
                    refused = refused || (diagnostic.message.find("story script Room.xml") != std::string::npos
                        && diagnostic.message.find("journal is full") != std::string::npos);
            }
            expect(failure.empty(), where + "the session goes on" + (failure.empty() ? "" : ": " + failure));
            if (!failure.empty()) break;
            expect(refused == row.refused, where + (row.refused ? "the call without room is an error of the script" : "no call ends the script"));
            expect(game.story_engine()->triggered(plot.name, "ARM") == row.event, where + (row.event ? "the script goes on" : "the script ends at the call"));
            std::vector<gc::NativeEffectKind> kinds;
            for (const auto& effect : game.galaxy().native_effects()) kinds.push_back(effect.kind);
            expect(kinds == row.kinds, where + "each entry holds the call that reserved it, " + std::to_string(kinds.size()) + " written");
            const auto snapshot = game.galaxy().snapshot();
            const bool levelled = std::ranges::find(row.kinds, gc::NativeEffectKind::technology) != row.kinds.end();
            const bool moved = std::ranges::find(row.kinds, gc::NativeEffectKind::production_lock) != row.kinds.end();
            const auto& account = snapshot->production()->players.front();
            const bool own_level = levelled && (!row.level || row.event || std::ranges::find(row.rewards, down) != row.rewards.end());
            expect(snapshot->player_economy()->players.front().current_tech == (own_level ? 1 : row.level)
                && account.locked.size() + account.unlocked.size() == (moved ? 1U : 0U), where + "a refused call changes nothing and an admitted one applies");
            const auto state = game.state_sha256() + game.story_engine()->digest();
            if (!replaying) tape = game.record();
            if (!replaying && workers == 1U) reference = state;
            expect(state == reference, where + "the galaxy and the plots of the live game on one worker");
        }
    }
}

// #12995: the journaled world calls of a script in a replay. The replay applied the recorded entries before the scripts run, so each
// call answers what the live call answered and writes nothing: the entries of accepted calls in the recorded order, new identities
// included, and the refusals of the calls that the live game declined. Each service has a capture and a publication of its own at the
// same completed tick, as a step's scripts and the next pump of a resident script have; after each one exactly its own entries and
// those before them are passed.
void script_world_calls_repeat_their_recording() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace ga = eawr::script::foc::galactic_ai;
    namespace st = gc::story;
    using Kind = gc::NativeEffectKind;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    using Values = eawr::core::Result<auth::ValueList>;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto object = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}; };
    const auto player = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_player, id}}; };
    const auto type = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_type, id}}; };
    // Type 1 is a structure at planet 2 and type 2 a landed company there; the campaign cannot place type 3.
    // With `ships`, type 2 is a ship at planet 2 in a fleet of its own.
    const auto place = [](const ga::ActionRequest& request, eawr::sim::EntityId first, const std::vector<Fixed>& special, const bool ships) {
        using Result = eawr::core::Result<Placement>;
        if (ships && request.type == 2) {
            Placement result; result.next_id = first + 2; result.special_control = special;
            result.fleets.push_back({first, request.player, 2, {{first + 1, 2}}});
            result.contents.push_back({first + 1, {}});
            for (unsigned i = 0; i < 2; ++i) {
                gc::CensusObject actor; actor.id = first + i; actor.original_type = actor.current_type = i + 1;
                actor.owner = request.player; actor.planet = 2; actor.container = i == 0 ? 2 : first;
                actor.combat_role = i == 1 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
                result.originals.push_back(actor);
            }
            return Result::success(std::move(result));
        }
        if (request.type == 3) {
            eawr::core::Diagnostic error; error.code = "test.placement"; error.message = "type 3 has no place";
            return Result::failure(std::move(error));
        }
        Placement result; result.next_id = first + 1; result.special_control = special;
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = request.type;
        actor.owner = request.player; actor.planet = actor.container = 2;
        actor.combat_role = request.type == 2 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
        if (request.type == 2) {
            result.landed.push_back({first, 2, request.player}); result.contents.push_back({first, {}});
        } else {
            result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        }
        result.originals.push_back(actor);
        return Result::success(std::move(result));
    };
    const auto replay_owner = [](gc::GalacticSession& target, const gc::NativeEffect& effect, const eawr::sim::PartitionExecutor&) {
        std::uint32_t owner = 0; std::uint64_t at = 0;
        const bool site = effect.payload.at(0) == campaign::story_planet_site_journal(1, 1).at(0);
        for (unsigned i = 0; i < 4; ++i) owner |= std::uint32_t{effect.payload.at(1 + i)} << (8 * i);
        for (unsigned i = 0; i < 8; ++i) at |= std::uint64_t{effect.payload.at(5 + i)} << (8 * i);
        auto changed = site ? target.set_planet_site_owner(at, static_cast<gc::PlayerId>(owner))
            : target.send_planet_forces_away(at, static_cast<gc::PlayerId>(owner));
        return changed ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(changed.error());
    };
    const std::function<std::string(const auth::Value&)> text = [&](const auth::Value& value) -> std::string {
        if (const auto* flag = std::get_if<bool>(&value.data)) return *flag ? "true" : "false";
        if (const auto* number = std::get_if<eawr::script::numeric::LuaNumber>(&value.data))
            return std::to_string(take(eawr::script::numeric::to_fixed(*number)).raw());
        if (const auto* words = std::get_if<std::string>(&value.data)) return *words;
        if (const auto* handle = std::get_if<auth::Handle>(&value.data))
            return "#" + std::to_string(handle->kind) + ":" + std::to_string(handle->id) + ":" + std::to_string(handle->aux);
        if (const auto* list = std::get_if<std::vector<auth::Value>>(&value.data)) {
            std::string all = "{";
            for (const auto& row : *list) all += text(row) + " ";
            return all + "}";
        }
        return "nil";
    };
    // One script service: its calls and queries, with every answer written down.
    struct Service {
        auth::ImmediateEffectState& batch;
        gc::GalacticSession& world;
        const std::set<gc::PlayerId>& ai;
        std::vector<std::string>& answers;
        const std::function<std::string(const auth::Value&)>& text;
        void note(std::string_view name, const Values& answer) {
            std::string line(name);
            if (!answer) line += answer.error().message.find("journal is full") != std::string::npos ? " is refused for want of room" : " is declined: " + answer.error().message; // #13298
            else for (const auto& value : answer.value()) line += " " + text(value);
            answers.push_back(std::move(line));
        }
        Values call(std::string_view verb, const auth::ValueList& args) {
            auto answer = batch.apply(verb, args); note(verb, answer); return answer;
        }
        void ask(std::string_view query, const auth::ValueList& args) { note(query, batch.query(query, args)); }
        // What holds an object, as the facts of this step say.
        auth::Value holder(const auth::Value& of) {
            const auto facts = batch.query("galactic.story_object_facts", {of}); note("the holder", facts);
            return facts && facts.value().size() == 5 ? facts.value()[2] : auth::Value{};
        }
        // #13295: everything a script can search or read here: through the batch, and as a story script's reader has it.
        void look() {
            using Handle = auth::Handle;
            const auto of = [](std::uint32_t kind, std::uint64_t id) { return auth::Value{Handle{kind, id}}; };
            namespace foc = eawr::script::foc;
            for (const auto kind : {1U, 2U}) {
                ask("galactic.first_object_of_type", {of(foc::handle_type, kind)});
                ask("galactic.object_find_all", {of(foc::handle_type, kind)});
            }
            for (const auto owner : {1U, 2U}) ask("galactic.object_find_all", {of(foc::handle_player, owner)});
            for (const auto id : {10U, 20U, 51U}) {
                ask("galactic.story_object_valid", {of(foc::handle_game_object, id)});
                ask("galactic.story_object_planet", {of(foc::handle_game_object, id)});
                ask("galactic.object_can_move", {of(foc::handle_game_object, id)});
                holder(of(foc::handle_game_object, id));
            }
            ask("galactic.player_stance", {of(foc::handle_player, 1), of(foc::handle_player, 2)});
            ask("galactic.credits", {of(foc::handle_player, 1)});
            const auto found = eawr::campaign::galactic_world_as_found(world, ai);
            // Perception keeps what it derived for one generation object, so an earlier view of the step may not share the finished world's.
            if (const auto finished = world.snapshot(); found != finished && finished->economy_input_generation())
                expect(found->economy_input_generation() != finished->economy_input_generation(), "#13295: an earlier view has a generation of its own");
            std::string line = "the world:";
            for (const auto& row : found->planets()) line += " planet " + std::to_string(row.id) + " of " + std::to_string(row.owner);
            for (const auto& row : found->fleets()) {
                line += " fleet " + std::to_string(row.id) + " at " + std::to_string(row.orbit) + " with";
                for (const auto& member : row.members) line += " " + std::to_string(member.id);
            }
            for (const auto& row : found->actor_records()) line += " object " + std::to_string(row.id) + " in " + std::to_string(row.container);
            for (const auto& row : found->player_economy()->players) line += " account " + std::to_string(row.credits.raw());
            for (const auto& row : found->control()->relations) line += row.allied ? " allied" : " apart";
            for (const auto& row : found->production()->planets) line += " " + std::to_string(row.objects.size()) + " built for " + std::to_string(row.target_owner);
            line += " access"; for (const auto& row : found->movement()->access) line += row.accessible ? row.potential_conflict ? " contested" : " open" : " closed"; // #13531
            line += " known"; for (const auto& row : found->observer()->records) line += " " + std::to_string(row.discovered) + "/" + std::to_string(row.mask);
            answers.push_back(std::move(line));
        }
        // The new object of a creation, nothing when it was declined.
        auth::Value spawn(const auth::ValueList& args) {
            const auto answer = call("galactic.spawn_unit", args);
            const auto* made = answer && answer.value().size() == 1 ? std::get_if<std::vector<auth::Value>>(&answer.value()[0].data) : nullptr;
            return made && made->size() == 1 ? made->front() : auth::Value{};
        }
    };
    const auto spawn_of = [&](std::uint64_t kind) { return auth::ValueList{player(1), object(2), type(kind)}; };
    const auto money = [&](int amount) { return auth::ValueList{player(1), auth::Value::number(eawr::script::numeric::LuaNumber(amount))}; };
    const auto units = [](std::vector<auth::Value> list) { return auth::ValueList{auth::Value{std::move(list)}}; };
    const std::set<gc::PlayerId> no_ai, ai_player{1};
    auto vocabulary = std::make_shared<campaign::GalacticObjectQueryCatalog>();
    for (const auto id : {1U, 2U, 3U}) vocabulary->types.emplace(id, campaign::GalacticObjectQueryType{id, "TYPE_" + std::to_string(id)});
    const std::shared_ptr<const campaign::GalacticObjectQueryCatalog> catalog = vocabulary;
    // `services`: the script services of one step. `declined`: how many calls the live game declines. `room`: the journal's bound.
    // `saved`: the live game is saved and loaded after its first service, and the recording starts at that save. `at`: fleet 10's planet.
    // `cap`: the landed forces from which on planet 2 has no place for a company, 0 for no limit.
    // `base`: a company needs a structure of player 1 that a script created there. `hidden`: a planet that player 1 has not found.
    struct Case {
        std::string name;
        std::vector<std::function<void(Service&)>> services;
        std::vector<Kind> kinds;
        std::size_t declined{};
        std::uint64_t room{1000};
        bool saved{};
        gc::PlanetId at{2};
        std::size_t cap{};
        bool base{};
        bool ships{};
        gc::PlanetId hidden{};
        // `alone`: left out with an AI, as its first entry can then be the AI's (#13296).
        bool alone{};
        // After the service of this number, from 1, a MOVE_FLEET reward merges the fleets of player 1 at planet 2, and `leaves` for planet 1.
        std::size_t reward{};
        bool leaves{};
        // The galaxy holds as many objects as it may when the recording starts.
        bool crowded{};
        // The AI of player 1 is paid before the first recorded service: only with an AI, and no script passes its entry.
        bool paid{};
        // The way from planet 1 to planet 3 costs player 1 a bribe of 200 at planet 2, which belongs to player 2, whose fleet 11 stands there.
        // Player 1 has 100. Fleet 10 and a second fleet 12, one ship of type 1 in each, are at planet 1.
        bool bribed{};
        // #13296: what an AI of player 1 writes before the first recorded service, that many entries.
        std::function<void(gc::GalacticSession&)> ai{};
        std::size_t ai_entries{};
        // The galaxy is paused while the service of this number, from 1, runs.
        std::size_t paused{};
        // Only a recording that names the writers of its entries can decide it.
        bool marked{};
    };
    std::vector<Case> cases;
    const std::function<void(Service&)> three = [&](Service& script) {
        script.spawn(spawn_of(1)); script.spawn(spawn_of(3)); script.spawn(spawn_of(1));
    };
    cases.push_back({"a declined creation between two accepted ones", {three}, {Kind::magic, Kind::magic}, 1});
    cases.push_back({"three services in one step", {three, [&](Service& script) {
        script.call("galactic.give_money", money(5)); script.spawn(spawn_of(1)); }, three},
        {Kind::magic, Kind::magic, Kind::cash, Kind::magic, Kind::magic, Kind::magic}, 2});
    const std::function<void(Service&)> brief = [&](Service& script) {
        const auto made = script.spawn(spawn_of(2));
        script.ask("galactic.story_object_valid", {made});
        script.ask("galactic.story_object_facts", {made});
        script.call("galactic.story_prevent_ai_usage", {made, auth::Value{true}});
        script.call("galactic.object_despawn", {made});
        script.ask("galactic.story_object_valid", {made});
        script.ask("galactic.story_object_facts", {made});
        script.call("galactic.object_despawn", {made});
        script.spawn(spawn_of(1));
        script.call("galactic.object_despawn", {object(999999)});
    };
    cases.push_back({"an object created and removed in one step", {brief}, {Kind::magic, Kind::object_despawn, Kind::magic}, 1});
    cases.push_back({"an object that an earlier service removed", {[&](Service& script) {
        script.ask("galactic.story_object_valid", {object(20)});
        script.ask("galactic.story_object_facts", {object(20)});
        script.call("galactic.object_despawn", {object(20)});
        script.ask("galactic.story_object_valid", {object(20)});
    }, [&](Service& script) {
        script.ask("galactic.story_object_valid", {object(20)});
        script.call("galactic.object_despawn", {object(20)});
    }}, {Kind::object_despawn}, 1});
    cases.push_back({"the ships of a fleet and then the fleet", {[&](Service& script) {
        for (const auto ship : {20U, 21U, 31U}) script.call("galactic.object_despawn", {object(ship)});
        script.ask("galactic.story_object_valid", {object(21)});
        script.call("galactic.object_despawn", {object(10)});
        script.ask("galactic.story_object_valid", {object(10)});
    }}, {Kind::object_despawn, Kind::object_despawn, Kind::object_despawn}});
    cases.push_back({"payments, stances and AI usage", {[&](Service& script) {
        script.call("galactic.story_prevent_ai_usage", {object(20), auth::Value{true}});
        script.call("galactic.give_money", money(5));
        script.call("galactic.set_stance", {player(1), player(2), auth::Value{true}});
        script.ask("galactic.player_stance", {player(1), player(2)});
        script.call("galactic.set_stance", {player(1), player(2), auth::Value{false}});
        script.ask("galactic.player_stance", {player(1), player(2)});
        script.call("galactic.give_money", money(7));
    }}, {Kind::cash, Kind::cash, Kind::story_ai_usage, Kind::player_stance, Kind::player_stance}});
    cases.push_back({"a planet's owner change and a creation", {[&](Service& script) {
        script.call("galactic.story_change_owner", {object(2), player(2)});
        script.spawn(spawn_of(2));
    }}, {Kind::story_reward, Kind::story_reward, Kind::magic}});
    cases.push_back({"a landed unit lifted into a new fleet", {[&](Service& script) {
        script.call("galactic.assemble_fleet", units({object(51)}));
        script.call("galactic.assemble_fleet", units({object(20)}));
    }}, {Kind::launch}});
    // Unit 51 joins fleet 10 and a company created in a later service joins it too: the creation between the two lifts keeps its entry.
    cases.push_back({"units lifted into one fleet by two services with a creation between them", {[&](Service& script) {
        script.call("galactic.assemble_fleet", units({object(20), object(51)}));
    }, [&](Service& script) {
        const auto made = script.spawn(spawn_of(2));
        script.call("galactic.assemble_fleet", units({object(20), made}));
    }}, {Kind::launch, Kind::magic, Kind::launch}});
    // An assembly without a lift writes nothing, so the lift into the same fleet belongs to the next service.
    cases.push_back({"an assembly that needs no lift before one that does", {[&](Service& script) {
        script.call("galactic.assemble_fleet", units({object(20)}));
    }, [&](Service& script) {
        const auto made = script.spawn(spawn_of(2));
        script.call("galactic.assemble_fleet", units({object(20), made}));
    }}, {Kind::magic, Kind::launch}});
    // What a service refuses because of its own earlier call, the next service takes: the entry is the second call's.
    cases.push_back({"a creation refused after a lift and taken by the next service", {[&](Service& script) {
        script.call("galactic.assemble_fleet", units({object(20), object(51)}));
        script.spawn(spawn_of(2));
    }, [&](Service& script) {
        const auto made = script.spawn(spawn_of(2));
        script.call("galactic.assemble_fleet", units({object(20), made}));
    }}, {Kind::launch, Kind::magic, Kind::launch}, 1});
    cases.push_back({"a removal refused after a lift and taken by the next service", {[&](Service& script) {
        script.call("galactic.assemble_fleet", units({object(20), object(51)}));
        script.call("galactic.object_despawn", {object(21)});
        script.ask("galactic.story_object_valid", {object(21)});
    }, [&](Service& script) { script.call("galactic.object_despawn", {object(21)}); }}, {Kind::launch, Kind::object_despawn}, 1});
    cases.push_back({"a lift refused after a removal and taken by the next service", {[&](Service& script) {
        script.call("galactic.object_despawn", {object(21)});
        script.call("galactic.assemble_fleet", units({object(20), object(51)}));
    }, [&](Service& script) { script.call("galactic.assemble_fleet", units({object(20), object(51)})); }},
        {Kind::object_despawn, Kind::launch}, 1});
    cases.push_back({"a creation without a place until the next service removes a company", {[&](Service& script) {
        script.spawn(spawn_of(2));
    }, [&](Service& script) {
        script.call("galactic.object_despawn", {object(51)});
        script.spawn(spawn_of(2));
    }}, {Kind::object_despawn, Kind::magic}, 1, 1000, false, 2, 3});
    cases.push_back({"a creation without a place until the next service has built", {[&](Service& script) {
        script.spawn(spawn_of(2));
    }, [&](Service& script) {
        script.spawn(spawn_of(1)); script.spawn(spawn_of(2));
    }}, {Kind::magic, Kind::magic}, 1, 1000, false, 2, 0, true});
    // The assembly answers the fleet of a ship that the same service removes after it, and still after the removal; the next service
    // finds the ship dead.
    cases.push_back({"an assembly of a ship that the service then removes", {[&](Service& script) {
        script.call("galactic.assemble_fleet", units({object(20)}));
        script.call("galactic.object_despawn", {object(20)});
        script.ask("galactic.story_object_valid", {object(20)});
        script.call("galactic.assemble_fleet", units({object(20)}));
    }, [&](Service& script) { script.call("galactic.assemble_fleet", units({object(20)})); }}, {Kind::object_despawn}, 1});
    // Two fleets of one player at one planet: 10 with ships of the types 1 and 2, and a new one with unit 51.
    const auto second = std::make_shared<auth::Value>();
    const std::function<void(Service&)> two_fleets = [&, second](Service& script) {
        const auto lifted = script.call("galactic.assemble_fleet", units({object(51)}));
        *second = lifted && !lifted.value().empty() ? lifted.value().front() : auth::Value{};
    };
    cases.push_back({"a fleet without a ship of the named type before another fleet's abilities", {two_fleets, [&](Service& script) {
        script.call("galactic.story_activate_ability", {object(10), type(3)});
    }, [&, second](Service& script) {
        const auto made = script.spawn(spawn_of(1));
        script.call("galactic.story_activate_ability", {*second});
        script.ask("galactic.story_object_valid", {made});
    }}, {Kind::launch, Kind::magic, Kind::script_deploy}});
    cases.push_back({"the abilities of two fleets at one planet, one after the other", {two_fleets, [&](Service& script) {
        script.call("galactic.story_activate_ability", {object(10), type(2)});
    }, [&, second](Service& script) {
        script.call("galactic.story_activate_ability", {*second});
        script.call("galactic.story_activate_ability", {object(20)});
    }}, {Kind::launch, Kind::script_deploy, Kind::script_deploy, Kind::script_deploy, Kind::script_deploy}});
    cases.push_back({"an owner change that changes nothing before the planet goes and returns", {[&](Service& script) {
        script.call("galactic.story_change_owner", {object(2), player(1)});
    }, [&](Service& script) {
        script.call("galactic.story_change_owner", {object(2), player(2)});
    }, [&](Service& script) {
        script.call("galactic.story_change_owner", {object(2), player(1)});
    }}, {Kind::story_reward, Kind::story_reward, Kind::story_reward, Kind::story_reward}});
    cases.push_back({"a movement block and its first poll", {[&](Service& script) {
        const auto block = script.call("galactic.story_move", {object(10), object(2)});
        if (block && !block.value().empty()) script.call("galactic.story_move_poll", {block.value().front()});
    }, [&](Service& script) { script.call("galactic.give_money", money(5)); }}, {Kind::fleet, Kind::cash}, 0, 1000, false, 1});
    // The merge deletes the new ship's fleet, so the script's call on it is a warning and no error, live and in the replay.
    cases.push_back({"an owner change of a fleet that an assembly has merged away", {[&](Service& script) {
        const auto ship = script.spawn(spawn_of(2));
        const auto parent = script.holder(ship);
        script.call("galactic.assemble_fleet", units({object(20), ship}));
        const auto warned = script.call("galactic.story_change_owner", {parent, player(2)});
        const auto* words = warned && warned.value().size() == 1 ? std::get_if<std::string>(&warned.value().front().data) : nullptr;
        expect(words && words->find("this object is dead") != std::string::npos, "#12995 a call on a deleted fleet is answered with the warning");
        script.ask("galactic.story_object_valid", {parent});
        script.holder(ship);
        script.holder(object(20));
        script.call("galactic.give_money", money(5));
    }, [&](Service& script) { script.holder(object(20)); }}, {Kind::magic, Kind::fleet, Kind::cash}, 0, 1000, false, 2, 0, false, true});
    cases.push_back({"a movement block of a fleet that the script has created", {[&](Service& script) {
        const auto ship = script.spawn(spawn_of(2));
        const auto block = script.call("galactic.story_move", {script.holder(ship), object(1)});
        if (block && !block.value().empty()) script.call("galactic.story_move_poll", {block.value().front()});
    }}, {Kind::magic, Kind::fleet}, 0, 1000, false, 2, 0, false, true});
    // Planet 3 has no path, so the first block ends at once; the hop to planet 2 belongs to the second. The answers hold each
    // block with its destination. The orbit test of the first one writes nothing when the fleet has left before the service publishes.
    const std::function<void(Service&, std::vector<gc::PlanetId>)> blocks = [&](Service& script, const std::vector<gc::PlanetId> targets) {
        std::vector<auth::Value> begun;
        for (const auto target : targets)
            if (const auto block = script.call("galactic.story_move", {object(10), object(target)}); block && !block.value().empty())
                begun.push_back(block.value().front());
        for (const auto& block : begun) script.call("galactic.story_move_poll", {block});
    };
    cases.push_back({"a movement block without a path before one with a path", {[&](Service& script) { blocks(script, {3, 2}); }},
        {Kind::fleet}, 0, 1000, false, 1, 0, false, false, 3});
    cases.push_back({"a movement block without a path in the service before one with a path", {[&](Service& script) { blocks(script, {3}); },
        [&](Service& script) { blocks(script, {2}); }}, {Kind::orbit_recheck, Kind::fleet}, 0, 1000, false, 1, 0, false, false, 3});
    cases.push_back({"a movement block of a fleet that is there already", {[&](Service& script) {
        script.call("galactic.story_move", {object(10), object(2)});
    }}, {Kind::orbit_recheck}});
    // #13295: what a script finds and reads is the world as its own call found it, not as the whole step leaves it.
    const std::function<void(Service&)> stance = [&](Service& script) {
        script.look();
        script.call("galactic.set_stance", {player(1), player(2), auth::Value{true}});
        script.look();
    };
    const std::function<void(Service&)> search = [&](Service& script) {
        script.look();
        const auto made = script.spawn(spawn_of(1));
        script.look();
        script.call("galactic.object_despawn", {made});
        script.look();
    };
    // The script's own guard: it creates a structure only while the newest object of the type is one of the fixture's, which end at 52.
    const std::function<void(Service&)> guard = [&](Service& script) {
        const auto newest = script.batch.query("galactic.first_object_of_type", {type(1)});
        const auto* known = newest && !newest.value().empty() ? std::get_if<auth::Handle>(&newest.value().front().data) : nullptr;
        if (!known || known->id <= 52) script.spawn(spawn_of(1));
        script.look();
    };
    const std::function<void(Service&)> looks = [&](Service& script) { script.look(); };
    const std::vector<Kind> searched{Kind::player_stance, Kind::magic, Kind::object_despawn, Kind::magic};
    cases.push_back({"a search before a creation, after it and after its removal", {stance, search, guard, looks}, searched});
    cases.push_back({"a search before a creation and after its removal, from a save", {stance, search, guard, looks},
        {Kind::magic, Kind::object_despawn, Kind::magic}, 0, 1000, true, 2, 0, false, false, 0, true});
    { Case first{"a search before the first entry of the step", {search, guard, looks}, {Kind::magic, Kind::object_despawn, Kind::magic}};
      first.alone = true; cases.push_back(first); }
    const std::function<void(Service&)> pays = [&](Service& script) {
        script.look(); script.call("galactic.give_money", money(5)); script.look(); script.call("galactic.give_money", money(7)); script.look();
    };
    const std::function<void(Service&)> cedes = [&](Service& script) {
        script.look(); script.call("galactic.story_change_owner", {object(2), player(2)}); script.look();
    };
    for (const bool saved : {false, true}) {
        std::vector<Kind> kinds{Kind::cash, Kind::cash, Kind::story_reward, Kind::story_reward, Kind::cash, Kind::cash};
        if (!saved) kinds.insert(kinds.begin(), Kind::player_stance);
        cases.push_back({std::string("payments and an owner change that later services read") + (saved ? ", from a save" : ""),
            {stance, pays, cedes, pays, looks}, kinds, 0, 1000, saved, 2, 0, false, false, 0, saved});
    }
    // #13297: the second fleet keeps its identity and its ship for every service before the one that merges it.
    const auto third = std::make_shared<auth::Value>();
    const std::function<void(Service&)> builds = [&, third](Service& script) { *third = script.spawn(spawn_of(2)); script.look(); };
    const std::function<void(Service&)> gathers = [&, third](Service& script) {
        script.call("galactic.assemble_fleet", units({*third})); script.holder(*third); script.look();
    };
    const std::function<void(Service&)> joins = [&, third](Service& script) {
        script.call("galactic.assemble_fleet", units({object(20), *third})); script.holder(*third); script.look();
    };
    for (const bool saved : {false, true}) {
        std::vector<Kind> kinds{Kind::magic, Kind::fleet};
        if (!saved) kinds.insert(kinds.begin(), Kind::player_stance);
        cases.push_back({std::string("a fleet that a later service merges away") + (saved ? ", from a save" : ""),
            {stance, builds, gathers, joins, gathers}, kinds, 0, 1000, saved, 2, 0, false, true, 0, saved});
        // #13340: the same fleet, merged by a reward: the service after it finds what the reward left.
        for (const bool leaves : {false, true}) {
            Case row{std::string("a fleet that a MOVE_FLEET reward merges away") + (leaves ? " and moves" : "") + (saved ? ", from a save" : ""),
                {stance, builds, gathers, gathers}, kinds, leaves ? 1U : 0U, 1000, saved, 2, 0, false, true};
            if (leaves) row.kinds.push_back(Kind::fleet);
            row.reward = 3; row.leaves = leaves; row.alone = saved;
            cases.push_back(std::move(row));
        }
    }
    // #13298: a refused call gives the reason of the live game, also when the finished step no longer shows it. A company finds planet 2
    // full, and a later service removes one; an assembly lifts its first unit and then finds the second one at another planet.
    const std::function<void(Service&)> company = [&](Service& script) { script.spawn(spawn_of(2)); script.look(); };
    const std::function<void(Service&)> leave = [&](Service& script) { script.call("galactic.object_despawn", {object(51)}); script.look(); };
    const std::function<void(Service&)> scattered = [&](Service& script) {
        script.call("galactic.assemble_fleet", units({object(51), object(22)}));
        script.call("galactic.give_money", money(5));
        script.call("galactic.assemble_fleet", units({object(51), object(22)}));
        script.look();
    };
    for (const bool saved : {false, true}) {
        const std::string from = saved ? ", from a save" : "";
        cases.push_back({"a creation without a place that a later service makes" + from, {looks, company, leave, looks},
            {Kind::object_despawn}, 1, 1000, saved, 2, 3});
        std::vector<Kind> paid_between{Kind::cash, Kind::object_despawn};
        if (!saved) paid_between.insert(paid_between.begin(), Kind::player_stance);
        Case apart{"an assembly of units at two planets" + from, {stance, scattered, leave}, paid_between, 2, 1000, saved};
        apart.alone = saved;
        cases.push_back(std::move(apart));
        // #13341: at the limit of live objects a creation at planet 2 is refused until a service has removed a ship at planet 3. The second
        // of the two equal calls gets the entry and the new object.
        const std::function<void(Service&)> structure = [&](Service& script) { script.spawn(spawn_of(1)); script.look(); };
        const std::function<void(Service&)> elsewhere = [&](Service& script) { script.call("galactic.object_despawn", {object(22)}); script.look(); };
        Case full{"a creation at the limit of live objects until a ship at another planet is removed" + from, {looks, structure, elsewhere, structure, looks},
            {Kind::object_despawn, Kind::magic}, 1, 1000, saved};
        full.crowded = true;
        cases.push_back(std::move(full));
        // The host takes 32 requests of one service: the payment after them is refused, and its entry is the next service's.
        const std::function<void(Service&)> spends = [&](Service& script) {
            for (unsigned i = 0; i < 32; ++i) script.call("galactic.give_money", money(5));
            script.call("galactic.give_money", money(7)); script.look();
        };
        const std::function<void(Service&)> once_more = [&](Service& script) { script.call("galactic.give_money", money(7)); script.look(); };
        std::vector<Kind> payments(33, Kind::cash);
        if (!saved) payments.insert(payments.begin(), Kind::player_stance);
        Case limit{"a payment at the request limit that the next service makes" + from, {stance, spends, once_more, looks}, payments, 1, 1000, saved};
        limit.alone = saved;
        cases.push_back(std::move(limit));
        // The AI's check refuses an object that it holds, as the finished world does. It must not take the first company out of the batch that
        // says why the second one is refused, nor decline a creation that has an entry of the AI before it.
        const std::function<void(Service&)> companies = [&](Service& script) { script.spawn(spawn_of(2)); script.spawn(spawn_of(2)); script.look(); };
        std::vector<Kind> created{Kind::magic};
        if (!saved) created.insert(created.begin(), Kind::player_stance);
        Case places{"a second company without a place after the first" + from, {stance, companies, looks}, created, 1, 1000, saved, 2, 4};
        places.alone = saved;
        cases.push_back(std::move(places));
        Case after_ai{"a creation after a payment of the AI" + from, {looks, stance, structure, looks},
            {Kind::cash, Kind::player_stance, Kind::magic}, 0, 1000, saved};
        after_ai.paid = true;
        cases.push_back(std::move(after_ai));
        // #13575: a hop that is refused because its owner cannot pay the bribe is no error: its block ends at once. The same hop is taken when a
        // later call has paid the owner, in a later service or in the same one. The other way round, the first fleet's hop takes the
        // money, and the second fleet's is refused until the next payment.
        const auto goes = [&](Service& script, const std::uint64_t fleet) {
            const auto block = script.call("galactic.story_move", {object(fleet), object(3)});
            if (block && !block.value().empty()) script.call("galactic.story_move_poll", {block.value().front()});
        };
        const std::function<void(Service&)> poor = [&, goes](Service& script) { script.look(); goes(script, 10); script.look(); };
        const std::function<void(Service&)> rich = [&, goes](Service& script) { script.call("galactic.give_money", money(150)); goes(script, 10); };
        const std::function<void(Service&)> second_fleet = [&, goes](Service& script) { goes(script, 12); };
        const std::function<void(Service&)> second_paid = [&, goes](Service& script) { script.call("galactic.give_money", money(200)); goes(script, 12); };
        const std::function<void(Service&)> in_one = [&, goes](Service& script) {
            goes(script, 10); script.call("galactic.give_money", money(150)); goes(script, 10);
        };
        const std::function<void(Service&)> both_in_one = [&, goes](Service& script) {
            script.call("galactic.give_money", money(150)); goes(script, 10); goes(script, 12);
            script.call("galactic.give_money", money(200)); goes(script, 12);
        };
        const auto bribes = [&](const char* name, std::vector<std::function<void(Service&)>> services, const std::size_t hops) {
            services.insert(services.begin(), stance); services.push_back(looks);
            std::vector<Kind> kinds;
            if (!saved) kinds.push_back(Kind::player_stance);
            for (std::size_t i = 0; i < hops; ++i) { kinds.push_back(Kind::cash); kinds.push_back(Kind::fleet); }
            Case row{name + from, std::move(services), std::move(kinds), 0, 1000, saved, 1};
            row.bribed = true; row.alone = saved;
            // #13296: the same in a step whose first entry is a payment of the AI. The first hop is refused for all that.
            Case paid = row;
            paid.name += ", after a payment of the AI"; paid.kinds.insert(paid.kinds.begin(), Kind::cash);
            paid.paid = paid.marked = true; paid.alone = false;
            cases.push_back(std::move(row)); cases.push_back(std::move(paid));
        };
        bribes("a hop without the money for its bribe until a later service pays", {poor, rich}, 1);
        bribes("a hop without the money for its bribe until the same service pays", {in_one}, 1);
        bribes("a hop that takes the money for a second fleet's bribe", {rich, second_fleet}, 1);
        bribes("a hop that takes the money for a second fleet's bribe until a later service pays", {rich, second_fleet, second_paid}, 2);
        bribes("a hop that takes the money for a second fleet's bribe until the same service pays", {both_in_one}, 2);
    }
    // #13296: an entry of the AI, or of a later service, that looks exactly like the one of a script's call. The script's calls get the
    // answers of the live game when the recording says who wrote each entry.
    const auto written_by_ai = [&](const char* name, std::function<void(gc::GalacticSession&)> ai, std::vector<Kind> of_ai,
            const std::vector<std::function<void(Service&)>>& services, const std::vector<Kind>& of_scripts, const std::size_t declined = 0,
            const bool ships = true) {
        for (const bool saved : {false, true}) {
            Case row; row.name = std::string(name) + (saved ? ", from a save" : ""); row.services = services;
            if (saved) row.services.insert(row.services.begin(), looks);
            row.kinds = of_ai; row.kinds.insert(row.kinds.end(), of_scripts.begin(), of_scripts.end());
            row.saved = saved; row.declined = declined; row.ships = ships; row.marked = true;
            row.ai = ai; row.ai_entries = of_ai.size();
            cases.push_back(std::move(row));
        }
    };
    const auto creates = [&](const std::uint32_t kind) { return [&, kind](gc::GalacticSession& owner) {
        ga::ActionRequest request; request.kind = ga::ActionKind::magic; request.player = 1; request.target = 2; request.type = kind;
        const auto made = take(owner.create_native_force({1, 2, kind, {}}, [&](const gc::GalacticSnapshot& now, const eawr::sim::EntityId first) {
            return place(request, first, now.control()->planets[1].special_control, true);
        }));
        require(owner.append_native_effect(Kind::magic, ga::economic_replay::magic(request, made, true)));
    }; };
    const auto lifts = [&](gc::GalacticSession& owner) {
        expect(take(owner.launch_native_transport(1, 51, 0, false)).admitted, "#13296 the AI lifts unit 51");
    };
    const auto merges = [&, creates](gc::GalacticSession& owner) {
        creates(2)(owner);
        const auto now = owner.snapshot();
        for (const auto& fleet : now->fleets()) if (fleet.owner == 1 && fleet.orbit == 2 && fleet.id != 10)
            expect(take(owner.admit_native_fleet(1, gc::MergeFleets{fleet.id, 10})).admitted, "#13296 the AI merges its new fleet into fleet 10");
    };
    const std::function<void(Service&)> makes_one = [&](Service& script) {
        script.look();
        const auto made = script.spawn(spawn_of(1));
        script.ask("galactic.story_object_valid", {made}); script.ask("galactic.story_object_facts", {made});
        script.look(); script.call("galactic.object_despawn", {made}); script.look();
    };
    written_by_ai("a creation like the one that the AI made before it", creates(1), {Kind::magic}, {makes_one, looks},
        {Kind::magic, Kind::object_despawn});
    // The unit is in a fleet by then, so the assembly lifts nothing, and the service may still remove an object. After a lift of its own it
    // may not, and a later service lifts another unit.
    const std::function<void(Service&)> gathers_lifted = [&](Service& script) {
        script.call("galactic.assemble_fleet", units({object(51)})); script.holder(object(51));
        script.call("galactic.object_despawn", {object(21)}); script.look();
    };
    const std::function<void(Service&)> lifts_own = [&](Service& script) {
        script.call("galactic.assemble_fleet", units({object(51)}));
        script.call("galactic.object_despawn", {object(22)}); script.look();
    };
    written_by_ai("a removal after an assembly of a unit that the AI has lifted", lifts, {Kind::launch}, {gathers_lifted, looks}, {Kind::object_despawn});
    // The company of the next service is landed at planet 2, and its lift is a script's own.
    written_by_ai("a removal after an assembly of a unit that the AI has lifted, and a lift by the service after it", lifts, {Kind::launch},
        {gathers_lifted, [&](Service& script) {
            const auto made = script.spawn(spawn_of(2));
            script.call("galactic.assemble_fleet", units({made})); script.holder(made);
        }, looks}, {Kind::object_despawn, Kind::magic, Kind::launch}, 0, false);
    written_by_ai("a payment of the AI, a removal, and a lift by the service after it", [&](gc::GalacticSession& owner) {
        const auto added = take(owner.add_credits(1, f(5), f(1)));
        require(owner.append_native_effect(Kind::cash, ga::economic_replay::cash(1, f(5), f(1), added)));
    }, {Kind::cash}, {[&](Service& script) {
        script.call("galactic.object_despawn", {object(21)}); script.look();
    }, lifts_own, pays}, {Kind::object_despawn, Kind::launch, Kind::cash, Kind::cash}, 1);
    const std::function<void(Service&)> gathers_merged = [&](Service& script) {
        std::vector<auth::Value> list{object(20)};
        const auto found = script.batch.query("galactic.object_find_all", {type(2)});
        const auto* all = found && !found.value().empty() ? std::get_if<std::vector<auth::Value>>(&found.value().front().data) : nullptr;
        // The AI's company: the newest object of its type, in fleet 10 by now.
        if (all) for (const auto& unit : *all)
            if (const auto* handle = std::get_if<auth::Handle>(&unit.data); handle && handle->id > 52) { list.push_back(unit); break; }
        expect(list.size() == 2, "#13296 the script finds the AI's company");
        script.call("galactic.assemble_fleet", units(std::move(list)));
        script.call("galactic.object_despawn", {object(21)}); script.look();
    };
    written_by_ai("a removal after an assembly of a fleet that the AI has merged", merges, {Kind::magic, Kind::fleet}, {gathers_merged, looks},
        {Kind::object_despawn});
    // An AI's order to the next planet is a plain route, as that of a MOVE_FLEET reward is. The scripts come after the AI and find its fleet
    // gone, also in a recording without the writers.
    for (const bool saved : {false, true}) {
        Case row; row.name = std::string("a fleet that the AI has sent to the next planet") + (saved ? ", from a save" : "");
        row.services = {looks, [&](Service& script) { script.call("galactic.object_despawn", {object(22)}); script.look(); }, looks};
        row.kinds = {Kind::fleet, Kind::object_despawn}; row.saved = saved;
        row.ai = [&](gc::GalacticSession& owner) {
            expect(take(owner.admit_native_fleet(1, gc::MoveFleet{10, {2, 1}, {}, false})).admitted, "the AI sends fleet 10 to planet 1");
        };
        row.ai_entries = 1;
        cases.push_back(std::move(row));
    }
    // #13600: a hop that the live game refused takes no entry of a shorter or a longer one of the same fleet. The run 1-2-3 is refused for want
    // of its bribe, and the hop to planet 2, which costs none, is taken; or the hop to planet 2 is refused in a pause, and the run is taken.
    // The straight hop is a script's in a recording without the writers, too, also as the first entry of the step.
    const auto heads = [&](Service& script, const std::uint64_t target) {
        const auto block = script.call("galactic.story_move", {object(10), object(target)});
        const auto* handle = block && !block.value().empty() ? std::get_if<auth::Handle>(&block.value().front().data) : nullptr;
        if (block && !block.value().empty()) script.call("galactic.story_move_poll", {block.value().front()});
        return handle && handle->aux != 0;
    };
    const std::function<void(Service&)> refused_far = [&, heads](Service& script) { expect(!heads(script, 3), "#13600 the run to planet 3 is refused"); };
    const std::function<void(Service&)> taken_near = [&, heads](Service& script) { expect(heads(script, 2), "#13600 the hop to planet 2 is taken"); };
    const std::function<void(Service&)> far_then_near = [refused_far, taken_near](Service& script) { refused_far(script); taken_near(script); };
    const std::function<void(Service&)> refused_near = [&, heads](Service& script) { expect(!heads(script, 2), "#13600 the hop to planet 2 is refused"); };
    const std::function<void(Service&)> taken_far = [&, heads](Service& script) {
        script.call("galactic.give_money", money(150)); expect(heads(script, 3), "#13600 the run to planet 3 is taken");
    };
    // #13601: what a script reads of its credits, and of those of the bribed player, around its own hop.
    const std::function<void(Service&)> reads_accounts = [&](Service& script) {
        for (const auto owner : {1U, 2U}) script.ask("galactic.credits", {player(owner)});
    };
    const std::function<void(Service&)> bribes_and_reads = [&, heads, reads_accounts](Service& script) {
        reads_accounts(script); expect(heads(script, 3), "#13601 the bribed hop is taken"); reads_accounts(script);
        script.call("galactic.give_money", money(5)); reads_accounts(script);
    };
    const std::function<void(Service&)> pays_and_reads = [&, reads_accounts](Service& script) {
        reads_accounts(script); script.call("galactic.give_money", money(150)); reads_accounts(script);
    };
    const std::function<void(Service&)> pays_bribes_reads = [pays_and_reads, bribes_and_reads](Service& script) { pays_and_reads(script); bribes_and_reads(script); };
    for (const bool saved : {false, true}) {
        const auto add = [&](const std::string& name, std::vector<std::function<void(Service&)>> services, std::vector<Kind> kinds,
                const std::size_t paused, const bool alone, const bool unmarked_ai) {
            services.insert(services.begin(), stance);
            if (!saved) kinds.insert(kinds.begin(), Kind::player_stance);
            Case row{name + (saved ? ", from a save" : ""), std::move(services), std::move(kinds), 0, 1000, saved, 1};
            row.bribed = true; row.alone = alone; row.paused = paused;
            // The same after a payment of the AI, the step's first entry.
            Case paid = row;
            paid.name += ", after a payment of the AI"; paid.kinds.insert(paid.kinds.begin(), Kind::cash);
            paid.paid = true; paid.marked = !unmarked_ai; paid.alone = false;
            cases.push_back(std::move(row)); cases.push_back(std::move(paid));
        };
        add("a refused run and a shorter hop in one service", {far_then_near, looks}, {Kind::fleet}, 0, false, true);
        add("a refused run and a shorter hop in two services", {refused_far, taken_near, looks}, {Kind::fleet}, 0, false, true);
        // The payment and the run can be the AI's in a recording without the writers that begins with them.
        add("a hop refused in a pause and a longer run", {refused_near, taken_far, looks}, {Kind::cash, Kind::fleet}, 2, saved, false);
        add("credits read around a bribed hop in one service", {pays_bribes_reads, reads_accounts}, {Kind::cash, Kind::fleet, Kind::cash}, 0, saved, false);
        add("credits read around a bribed hop after a payment in the service before", {pays_and_reads, bribes_and_reads, reads_accounts},
            {Kind::cash, Kind::fleet, Kind::cash}, 0, saved, false);
    }
    // The bribe of 200 needs the AI's payment of 50 and the script's equal one beside the account's 100. With one of them left out the replay
    // would refuse a hop that the live game took.
    const auto pays_fifty = [&](gc::GalacticSession& owner) {
        const auto added = take(owner.add_credits(1, f(50), f(1)));
        require(owner.append_native_effect(Kind::cash, ga::economic_replay::cash(1, f(50), f(1), added)));
    };
    const std::function<void(Service&)> gives_fifty = [&](Service& script) { script.call("galactic.give_money", money(50)); };
    const std::function<void(Service&)> hops = [&](Service& script) {
        const auto block = script.call("galactic.story_move", {object(10), object(3)});
        const auto* handle = block && !block.value().empty() ? std::get_if<auth::Handle>(&block.value().front().data) : nullptr;
        expect(handle && handle->aux != 0, "#13296 the hop is taken: both payments are there for its bribe");
        if (handle) script.call("galactic.story_move_poll", {block.value().front()});
    };
    const std::function<void(Service&)> gives_and_hops = [&, gives_fifty, hops](Service& script) { gives_fifty(script); hops(script); };
    for (const bool saved : {false, true}) for (const bool apart : {false, true}) {
        Case row; row.name = std::string("a hop whose bribe needs the AI's payment and an equal one of the script")
            + (apart ? ", by two services" : "") + (saved ? ", from a save" : "");
        if (apart) row.services = {gives_fifty, hops, looks}; else row.services = {gives_and_hops, looks};
        if (saved) row.services.insert(row.services.begin(), looks);
        row.kinds = {Kind::cash, Kind::cash, Kind::fleet};
        row.saved = saved; row.at = 1; row.bribed = row.marked = true; row.ai = pays_fifty; row.ai_entries = 1;
        cases.push_back(std::move(row));
    }
    // The fleet rules refuse every merge in a paused galaxy, and Assemble_Fleet passes that over. The equal merge of the service after the
    // pause is taken.
    for (const bool saved : {false, true}) {
        Case row{std::string("a merge refused in a pause and taken by the service after it") + (saved ? ", from a save" : ""),
            {stance, builds, joins, joins, looks}, {Kind::magic, Kind::fleet}, 0, 1000, saved, 2, 0, false, true};
        if (!saved) row.kinds.insert(row.kinds.begin(), Kind::player_stance);
        row.paused = 3; row.marked = true;
        cases.push_back(std::move(row));
    }
    // The journal fills up: what the live game refused for want of room is refused for want of room in the replay.
    const std::function<void(Service&)> filling = [&](Service& script) {
        script.spawn(spawn_of(1)); script.call("galactic.give_money", money(5)); script.spawn(spawn_of(1));
        script.call("galactic.object_despawn", {object(20)});
    };
    cases.push_back({"calls at one free entry", {filling}, {Kind::magic}, 3, 1});
    cases.push_back({"calls at two free entries", {filling}, {Kind::magic, Kind::cash}, 2, 2});
    cases.push_back({"calls at three free entries", {filling}, {Kind::magic, Kind::cash, Kind::magic}, 1, 3});
    cases.push_back({"calls that just fit", {filling}, {Kind::magic, Kind::cash, Kind::magic, Kind::object_despawn}, 0, 4});
    cases.push_back({"a second service at a full journal", {[&](Service& script) { script.spawn(spawn_of(1)); }, filling}, {Kind::magic, Kind::magic}, 3, 2});
    // #13477: a stance that finds no entry was refused. The AI's payment beside it does not make room for it.
    Case unpaid{"a stance at a journal that a payment of the AI has filled", {stance}, {Kind::cash}, 1, 1};
    unpaid.paid = true;
    cases.push_back(std::move(unpaid));
    cases.push_back({"calls after a save, in a replay that starts from it", {three, brief}, {Kind::magic, Kind::object_despawn, Kind::magic}, 1, 1000, true});

    // `probed`: the campaign has an AI for player 1, as the real host has, so an entry of that player can be the AI's. One case is
    // left out there: the structure that the second service builds is the journal's first entry and nothing tells it from one that the
    // AI built before the scripts. `marked`: the replay has the writers of the entries (#13296), as every recording of this build; else it is
    // one of an older build. With them no case is left out for the AI, but the reward's: these services stand for resident scripts, and in
    // a game no story runs between two of those.
    for (const auto& row : cases) for (const bool probed : {false, true}) for (const bool marked : {false, true}) {
        if (marked ? row.reward != 0 : row.marked || (probed ? row.base || row.alone : row.paid || row.ai)) continue;
        const std::size_t ai_entries = row.ai_entries + (row.paid ? 1U : 0U);
        auto config = native_force_fixture(); // fleet 10 of player 1 with the ships 20, 21 and 31; unit 51 of player 1 is landed at planet 2
        if (row.at != 2) {
            config.fleets[0].orbit = row.at;
            for (auto& actor : config.census->objects) if (actor.container == 10) actor.planet = row.at;
        }
        for (auto& record : config.observer->records) if (record.player == 1) record.discovered = record.planet != row.hidden;
        if (row.bribed) {
            config.planets[1].owner = 2; config.control->planets[1].ground_base = {2, 1};
            for (auto& at : config.observer->planets) if (at.planet == 2) at.current_owner = at.current_controller = 2;
            config.fleets[1].orbit = 2;
            // An empty transport holds no orbit, so fleet 11 gets a ship of type 1 for it: the block would else stop at planet 2, for nothing.
            config.fleets[1].members = {{22, 1}};
            std::erase_if(config.movement->contents, [](const auto& at) { return at.container == 22; });
            for (auto& actor : config.census->objects) if (actor.id == 22) {
                actor.planet = 2; actor.original_type = actor.current_type = 1; actor.combat_role = gc::ActorCombatRole::ordinary;
            }
            config.observer->players[0].benefits_from_corruption = config.movement->players[0].benefits_from_corruption = true;
            config.movement->types[0].expensive_bribe = f(200);
            config.fleets.push_back({12, 1, 1, {{23, 1}}});
            gc::CensusObject ship; ship.id = 23; ship.original_type = ship.current_type = 1; ship.owner = 1; ship.planet = 1; ship.container = 12;
            ship.combat_role = gc::ActorCombatRole::ordinary;
            config.census->objects.push_back(ship);
            std::ranges::sort(config.census->objects, {}, &gc::CensusObject::id);
        }
        std::vector<std::string> reference;
        std::vector<std::uint8_t> reference_state, save;
        std::vector<std::size_t> written; // the journal's length after each service of the live game
        std::vector<gc::NativeAuthorRun> authors_live;
        std::optional<gc::GalacticReplay> tape;
        // `later`: the recording goes on after this step, so the replay has not ended when the scripts run.
        enum class Run { live, last_step, later };
        for (const auto workers : {1U, 2U, 4U, 8U}) for (const auto mode : {Run::live, Run::last_step, Run::later}) {
            const bool replaying = mode != Run::live;
            const std::string where = "#12995 " + row.name + (probed ? ", with an AI" : "") + (marked ? ", with its writers" : "") + (replaying ? mode == Run::later ? ", in a replay" : ", in a replay's last step" : ", live")
                + ", " + std::to_string(workers) + " workers: ";
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = take(gc::GalacticSession::create(config));
            const auto host_of = [&](gc::GalacticSession& owner) {
                campaign::GalacticWorldImmediateRules rules;
                rules.credit_multipliers.emplace(1, f(1)); rules.ai_players.insert(1);
                rules.executor = [&executor] { return &executor; };
                // As the AI's store does, it refuses an object that it holds already: in a replay, every one of the finished world.
                if (probed) rules.birth_probe = [&owner](const auto&, const auto&, const auto births, const auto&) {
                    const auto world_now = owner.snapshot();
                    if (std::ranges::none_of(births, [&](const auto& birth) { return bool(world_now->current_type(birth.actor)); }))
                        return eawr::core::Result<void>::success();
                    eawr::core::Diagnostic error; error.code = "test.probe"; error.message = "the AI holds this object already";
                    return eawr::core::Result<void>::failure(std::move(error));
                };
                rules.placement = [&](const ga::ActionRequest& request, const auto& view, auto first) {
                    if (row.cap && request.type == 2 && view.presence.landed.size() >= row.cap) {
                        eawr::core::Diagnostic error; error.code = "test.placement"; error.message = "planet 2 is full";
                        return eawr::core::Result<Placement>::failure(std::move(error));
                    }
                    if (row.base && request.type == 2 && std::ranges::none_of(view.production.objects, [](const auto& built) {
                            return built.kind == gc::ProductionKind::structure && built.id > 52; } /* the fixture's own objects end at 52 */)) {
                        eawr::core::Diagnostic error; error.code = "test.placement"; error.message = "planet 2 has no such structure";
                        return eawr::core::Result<Placement>::failure(std::move(error));
                    }
                    return place(request, first, view.presence.special_control, row.ships);
                };
                campaign::add_galactic_activate_ability_rule(rules);
                campaign::add_galactic_despawn_rule(rules); campaign::add_galactic_owner_rule(rules); campaign::add_galactic_assemble_rule(rules);
                campaign::add_galactic_story_find_all_rule(rules, catalog);
                campaign::add_galactic_fleet_move_rules(rules, [] { return false; });
                owner.set_command_journal_bound(row.room);
                return campaign::make_galactic_world_immediate_host(owner, std::move(rules), 32);
            };
            std::vector<std::string> answers;
            // The orders of the reward are the world's own fleet commands; its replay finds them in the journal and passes them.
            const auto reward = [&](gc::GalacticSession& owner) {
                if (replaying) {
                    st::Triggered record; record.reward_type = "MOVE_FLEET";
                    record.reward_params[0] = {"b"}; record.reward_params[1] = {row.leaves ? "A" : "B"}; record.reward_params[2] = {"FILTER_FRIENDLY_ONLY"};
                    campaign::pass_repeated_fleet_reward(owner, record, {{1, "A"}, {2, "B"}, {3, "C"}});
                    return;
                }
                const auto now = owner.snapshot();
                for (const auto& fleet : now->fleets())
                    if (fleet.owner == 1 && fleet.orbit == 2 && fleet.id != 10)
                        expect(take(owner.admit_native_fleet(1, gc::MergeFleets{fleet.id, 10})).admitted, where + "the reward merges the fleets");
                if (row.leaves) expect(take(owner.admit_native_fleet(1, gc::MoveFleet{10, {2, 1}, {}, false})).admitted, where + "the reward moves them");
            };
            const auto serve = [&](gc::GalacticSession& owner, const std::size_t from, const std::size_t to) {
                const auto host = host_of(owner);
                for (auto at = from; at < to; ++at) {
                    if (row.paused == at + 1) expect(take(owner.story_set_pause(true, false)), where + "the galaxy is paused");
                    auto batch = take(host->capture());
                    Service service{*batch, owner, probed ? ai_player : no_ai, answers, text};
                    row.services[at](service);
                    require(host->publish(std::move(batch)));
                    if (row.paused == at + 1) expect(take(owner.story_set_pause(false, false)), where + "the pause ends");
                    if (row.reward == at + 1) reward(owner);
                    const auto effects = owner.native_effects();
                    if (!replaying) { written.push_back(effects.size()); continue; }
                    std::size_t wrong = 0;
                    for (std::size_t entry = 0; entry < effects.size(); ++entry)
                        wrong += owner.repeated_entry_passed(effects[entry].sequence) != (entry < written.at(at - from) && entry >= ai_entries);
                    expect(wrong == 0, where + "service " + std::to_string(at + 1) + " passes its own entries and no other, "
                        + std::to_string(wrong) + " are wrong");
                }
            };
            if (!replaying) {
                written.clear();
                if (row.saved) {
                    serve(world, 0, 1);
                    answers.clear(); written.clear();
                    world.rebase_history();
                    save = take(world.save_checkpoint_state());
                    auto loaded = take(gc::GalacticSession::create(config));
                    require(loaded.load_checkpoint_state(save));
                    world = std::move(loaded);
                }
                if (row.crowded) world.set_live_object_bound(world.live_objects());
                {
                    const gc::GalacticSession::NativeAuthorScope author(world, {gc::NativeWriter::ai, 0});
                    if (row.paid) {
                        const auto added = take(world.add_credits(1, f(3), f(1)));
                        require(world.append_native_effect(Kind::cash, ga::economic_replay::cash(1, f(3), f(1), added)));
                    }
                    if (row.ai) row.ai(world);
                }
                expect(world.native_effects().size() == ai_entries, where + "the AI's entries come first");
                serve(world, row.saved ? 1 : 0, row.services.size());
                tape = world.record();
                if (marked) {
                    const auto authors = tape->native_authors;
                    if (!row.kinds.empty()) expect(!authors.empty(), where + "the recording names the writers");
                    tape = take(gc::parse_replay(take(gc::write_replay(*tape))));
                    expect(tape->native_authors == authors, where + "the replay file keeps the writers");
                } else tape->native_authors.clear();
                if (authors_live.empty()) authors_live = world.native_authors();
                expect(authors_live == world.native_authors(), where + "the writers of the live game on one worker");
            } else {
                if (row.saved) require(world.load_checkpoint_state(save));
                if (row.crowded) world.set_live_object_bound(world.live_objects());
                const auto end = tape->final_tick_count + (mode == Run::later ? 1U : 0U);
                ga::NativeActions::bind_economic_replay_owners(world, [&](const ga::ActionRequest& request, const auto& snapshot, auto first) {
                    return place(request, first, snapshot.control()->planets[1].special_control, row.ships);
                });
                world.set_native_effect_replayer(Kind::story_reward, replay_owner);
                require(world.stage_native_replay(tape->native_effects, end, world.native_dropped(), tape->native_authors));
                world.mark_repeated_step(true);
                require(world.replay_native_barrier(executor));
                expect(world.native_authors() == tape->native_authors, where + "the replay holds the writers of its recording");
                expect(world.replaying_native_effects() == (mode == Run::later), where + "the replay goes on as long as its recording");
                serve(world, row.saved ? 1 : 0, row.services.size());
                world.mark_repeated_step(false);
            }
            std::vector<Kind> kinds;
            for (const auto& effect : world.native_effects()) kinds.push_back(effect.kind);
            expect(kinds == row.kinds, where + "the journal holds the accepted calls once, " + std::to_string(kinds.size()) + " entries");
            const auto declined = static_cast<std::size_t>(std::ranges::count_if(answers, [](const auto& line) {
                return line.find(" is refused") != std::string::npos || line.find(" is declined") != std::string::npos; }));
            expect(declined == row.declined, where + std::to_string(declined) + " calls are declined");
            const auto state = world.canonical_state_bytes();
            if (reference.empty()) { reference = answers; reference_state = state; }
            std::string differs;
            for (std::size_t at = 0; at < std::max(answers.size(), reference.size()); ++at) {
                const auto got = at < answers.size() ? answers[at] : "nothing", wanted = at < reference.size() ? reference[at] : "nothing";
                if (got != wanted && differs.empty()) differs = ": \"" + got + "\" instead of \"" + wanted + "\"";
            }
            expect(answers == reference, where + "every call and query answers as in the live game on one worker" + differs);
            expect(state == reference_state, where + "the galaxy of the live game on one worker");
            if (row.ships) for (const auto& fleet : world.snapshot()->fleets())
                if (fleet.id == 10) expect(fleet.owner == 1, where + "fleet 10 keeps its owner");
        }
    }
}

// #13356: Get_Parent_Object of an existing ship reads the completed world. It asks the running batch nothing, so it does not collect the
// work that the path search of an earlier Move_To has left there, and the script's remaining budget is as without the read.
void parent_read_leaves_the_path_search_to_its_caller() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace st = gc::story;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    struct Asked { std::vector<std::string> calls; std::uint64_t collected{}, pending{}; };
    struct State final : auth::ImmediateEffectState {
        std::unique_ptr<auth::ImmediateEffectState> own;
        std::shared_ptr<Asked> asked;
        State(std::unique_ptr<auth::ImmediateEffectState> batch, std::shared_ptr<Asked> log) : own(std::move(batch)), asked(std::move(log)) {}
        std::unique_ptr<auth::ImmediateEffectState> clone() const override { return std::make_unique<State>(own->clone(), asked); }
        std::uint64_t clone_units() const noexcept override { return own->clone_units(); }
        std::uint64_t take_query_work() noexcept override { const auto units = own->take_query_work(); asked->collected += units; return units; }
        eawr::core::Result<auth::ValueList> apply(std::string_view action, const auth::ValueList& args) override {
            asked->calls.emplace_back(action); return own->apply(action, args);
        }
        eawr::core::Result<auth::ValueList> query(std::string_view name, const auth::ValueList& args) const override {
            asked->calls.emplace_back(name); return own->query(name, args);
        }
    };
    struct Host final : auth::ImmediateEffectHost {
        std::shared_ptr<auth::ImmediateEffectHost> own;
        std::shared_ptr<Asked> asked;
        Host(std::shared_ptr<auth::ImmediateEffectHost> host, std::shared_ptr<Asked> log) : own(std::move(host)), asked(std::move(log)) {}
        eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>> capture() const override {
            using Result = eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>>;
            auto batch = own->capture();
            if (!batch) return batch;
            return Result::success(std::make_unique<State>(std::move(batch).value(), asked));
        }
        eawr::core::Result<void> publish(std::unique_ptr<auth::ImmediateEffectState> state) override {
            auto& wrapped = dynamic_cast<State&>(*state);
            asked->pending += wrapped.own->take_query_work();
            return own->publish(std::move(wrapped.own));
        }
    };
    const auto root = std::filesystem::temp_directory_path() / ("eawr-parent-read-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Clean {
        std::filesystem::path path;
        ~Clean() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } clean{root};
    std::filesystem::create_directories(root / "scripts" / "story");
    std::ofstream(root / "scripts" / "story" / "Parent.lua", std::ios::binary)
        << "Parent = nil\nDone = 0\nfunction Story_Event_Trigger(name) end\nfunction main()\n"
           "    Probe(10).Move_To(FindPlanet(\"A\"))\n    Parent = Probe(20).Get_Parent_Object()\n    Done = 1\n"
           "    while true do coroutine.yield(true) end\nend\n";
    st::SubPlotDef plot; plot.name = "Parent.xml"; plot.script = "Parent"; plot.owner = 1;
    const std::vector<st::SubPlotDef> plots{plot};
    eawr::vfs::MountSpec mount; mount.layer_id = "parent-read"; mount.data_root = root;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const auto content = take(campaign::GalacticStoryScripts::load(files, plots));
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const std::string where = "#13356 " + std::to_string(workers) + " workers: ";
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto config = native_force_fixture();
        for (auto& record : config.observer->records) if (record.player == 1) record.discovered = true;
        auto world = take(gc::GalacticSession::create(config));
        const auto nodes = world.graph()->nodes().size();
        campaign::GalacticStoryPlayers players;
        players.players = {{1, "Alpha"}, {2, "Beta"}, {3, "Gamma"}};
        players.planets = {{"A", 1}, {"B", 2}, {"C", 3}};
        auth::SessionConfig scheduler; scheduler.galactic_clock = true; scheduler.tick_duration = {1, 30};
        auto story = take(campaign::create_galactic_story_scheduler(*content, scheduler, false, players,
            [&world] { return campaign::galactic_world_as_found(world); }));
        require(story.register_binding("Probe", [](auth::BindingContext&, const auth::ValueList& args) {
            const auto* id = args.empty() ? nullptr : std::get_if<eawr::script::numeric::LuaNumber>(&args[0].data);
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object,
                id ? static_cast<std::uint64_t>(static_cast<int>(*id)) : 0U}}});
        }));
        campaign::GalacticWorldImmediateRules rules; rules.credit_multipliers.emplace(1, f(1));
        campaign::add_galactic_despawn_rule(rules);
        campaign::add_galactic_fleet_move_rules(rules, [] { return false; });
        const auto asked = std::make_shared<Asked>();
        require(story.set_immediate_effect_host(std::make_shared<Host>(campaign::make_galactic_world_immediate_host(world, std::move(rules), 32), asked), 1));
        std::vector<std::string> notes;
        require(campaign::start_galactic_story_scripts(story, *content, notes));
        std::string said;
        for (int pump = 0; pump < 4; ++pump) {
            auth::ServiceOptions options; options.time_tick = 1;
            for (const auto& row : take(story.service(executor, options)).diagnostics) said += row.message + "; ";
        }
        const auto global = [&](const std::string& name) { return take(story.read_global(content->entries().front().instance, name)); };
        const auto done = global("Done"), parent = global("Parent");
        const auto* number = done ? std::get_if<eawr::script::numeric::LuaNumber>(&done->data) : nullptr;
        const auto* holder = parent ? std::get_if<auth::Handle>(&parent->data) : nullptr;
        expect(notes.empty() && number && static_cast<int>(*number) == 1 && holder && holder->id == 10, where + "the script gets the ship's fleet: " + said);
        expect(asked->calls == std::vector<std::string>{"galactic.story_move"}, where + "the parent is read without a call to the batch, "
            + std::to_string(asked->calls.size()) + " calls");
        expect(asked->collected == 0 && asked->pending == nodes * auth::host_record_visit_units, where + "the path search stays unpaid, as before: "
            + std::to_string(asked->pending) + " units");
    }
}

// #13531: what FindTarget and the start of Move_To read of the planets, as it stood at the script's own call, though a later reward of the
// same step reveals planet C or restricts it. A story script searches for a target of an AI player and orders fleet 10 of the human from A
// to C; then the reward writes its entries; then the script runs again as a resident one does and finds the world as the reward left it.
// The restriction also closes C to the human's fleets, which the next orbit test of the step writes into the movement access table. Live
// against replay, also from a save, on 1, 2, 4 and 8 workers, for recordings with and without the writers of their entries.
void scripts_read_planet_access_as_at_their_call() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace foc = eawr::script::foc;
    using Number = eawr::script::numeric::LuaNumber;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto root = std::filesystem::temp_directory_path() / ("eawr-planet-access-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Clean {
        std::filesystem::path path;
        ~Clean() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } clean{root};
    std::filesystem::create_directories(root / "scripts" / "story");
    std::filesystem::create_directories(root / "xml" / "ai" / "perceptualequations");
    std::ofstream(root / "xml" / "ai" / "perceptualequations" / "targets.xml", std::ios::binary)
        << "<?xml version=\"1.0\" ?>\n<Equations>\n\t<Worth>\n\t\tVariable_Target.BaseIncome\n\t</Worth>\n</Equations>\n";
    std::ofstream(root / "scripts" / "story" / "Access.lua", std::ios::binary)
        << "Seen = 0\nBefore = nil\nAfter = nil\nWorld_Before = nil\nWorld_After = nil\nfunction Story_Event_Trigger(name) end\n"
           "function Target() return FindTarget.Reachable_Target(Find_Player(\"Beta\"), \"Worth\", \"Enemy | Neutral\", \"Any\").Get_Game_Object() end\n"
           "function main()\n    while true do\n        local part = Part()\n        if part ~= Seen then\n"
           "            if part == 1 then\n                Before = Target()\n                World_Before = World()\n"
           "                Probe_Fleet().Move_To(FindPlanet(\"C\"))\n"
           "            else\n                After = Target()\n                World_After = World()\n            end\n"
           "            Seen = part\n        end\n        coroutine.yield(true)\n    end\nend\n";
    gc::story::SubPlotDef plot; plot.name = "Access.xml"; plot.script = "Access"; plot.owner = 1;
    const std::vector<gc::story::SubPlotDef> plots{plot};
    eawr::vfs::MountSpec mount; mount.layer_id = "planet-access"; mount.data_root = root;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const auto content = take(campaign::GalacticStoryScripts::load(files, plots));
    const auto equations = take(campaign::GalacticObjectPerception::load(files));
    constexpr gc::PlanetId last_planet = 3; // C, worth more than A and B
    for (const bool reveals : {true, false}) for (const bool saved : {false, true}) for (const bool marked : {false, true}) {
        auto config = native_force_fixture();
        config.fleets[0].orbit = 1;
        for (auto& actor : config.census->objects) if (actor.container == 10) actor.planet = 1;
        for (auto& record : config.observer->records) if (record.player == 1) record.discovered = !reveals || record.planet != last_planet;
        std::vector<std::uint8_t> save;
        std::string reference;
        std::optional<gc::GalacticReplay> tape;
        for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool replaying : {false, true}) {
            const std::string where = std::string("#13531 a planet that a later reward ") + (reveals ? "reveals" : "restricts") + (saved ? ", from a save" : "")
                + (marked ? ", with its writers" : "") + (replaying ? ", in a replay, " : ", live, ") + std::to_string(workers) + " workers: ";
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = take(gc::GalacticSession::create(config));
            if (saved && !replaying) {
                world.rebase_history();
                save = take(world.save_checkpoint_state());
            }
            if (saved) {
                auto loaded = take(gc::GalacticSession::create(config));
                require(loaded.load_checkpoint_state(save));
                world = std::move(loaded);
            }
            world.set_movement_access_provider([&world](const gc::GalacticSnapshot& now, const eawr::sim::PartitionExecutor&) {
                auto rows = now.movement()->access;
                const auto open = world.snapshot();
                for (auto& row : rows) if (row.player == 1)
                    for (const auto& planet : open->planet_access()->planets) if (planet.planet == row.planet) row.accessible = !planet.restricted;
                return eawr::core::Result<std::vector<gc::MovementAccess>>::success(std::move(rows));
            });
            campaign::GalacticStoryPlayers players;
            players.factions = {"Alpha", "Beta", "Gamma"};
            players.players = {{1, "Alpha"}, {2, "Beta"}, {3, "Gamma"}};
            players.players[0].human = true; players.players[1].ai = true; players.players[2].neutral = true;
            players.planets = {{"A", 1}, {"B", 2}, {"C", 3}};
            players.planet_base_income = {{1, Number(2)}, {2, Number(1)}, {3, Number(3)}};
            players.perception = equations;
            auth::SessionConfig scheduler; scheduler.galactic_clock = true; scheduler.tick_duration = {1, 30};
            auto story = take(campaign::create_galactic_story_scheduler(*content, scheduler, false, players,
                [&world] { return campaign::galactic_world_as_found(world); }));
            int part{};
            require(story.register_binding("Part", [&part](auth::BindingContext&, const auth::ValueList&) {
                return eawr::core::Result<auth::ValueList>::success({auth::Value::number(Number(part))});
            }));
            require(story.register_binding("Probe_Fleet", [](auth::BindingContext&, const auth::ValueList&) {
                return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{foc::handle_game_object, 10}}});
            }));
            // The tables themselves: what Find_Path and an AI target's search read, for every planet.
            require(story.register_binding("World", [&world](auth::BindingContext&, const auth::ValueList&) {
                const auto found = campaign::galactic_world_as_found(world);
                std::string line;
                for (const auto& row : found->planet_access()->planets)
                    line += (row.restricted ? " restricted" : " free") + std::string(!row.local_revealed ? "" : *row.local_revealed ? "/shown" : "/hidden");
                for (const auto& row : found->observer()->records) line += row.discovered ? " known" : " unknown";
                for (const auto& row : found->movement()->access) line += row.accessible ? " open" : " closed";
                return eawr::core::Result<auth::ValueList>::success({auth::Value::text(std::move(line))});
            }));
            campaign::GalacticWorldImmediateRules rules; rules.credit_multipliers.emplace(1, f(1));
            campaign::add_galactic_fleet_move_rules(rules, [] { return false; });
            require(story.set_immediate_effect_host(campaign::make_galactic_world_immediate_host(world, std::move(rules), 32), 1));
            std::vector<std::string> notes;
            require(campaign::start_galactic_story_scripts(story, *content, notes));
            expect(notes.empty(), where + "the script starts");
            const auto global = [&](const std::string& name) -> std::string {
                const auto value = take(story.read_global(content->entries().front().instance, name));
                if (!value) return "nothing";
                if (const auto* handle = std::get_if<auth::Handle>(&value->data)) return std::to_string(handle->id);
                if (const auto* number = std::get_if<Number>(&value->data)) return std::to_string(static_cast<int>(*number));
                const auto* words = std::get_if<std::string>(&value->data);
                return words ? *words : "nothing";
            };
            std::string said;
            const auto run = [&](const int next) {
                part = next;
                for (int pump = 0; pump < 4 && global("Seen") != std::to_string(next); ++pump) {
                    auth::ServiceOptions options; options.time_tick = 1;
                    for (const auto& row : take(story.service(executor, options)).diagnostics) said += row.message + "; ";
                }
                expect(global("Seen") == std::to_string(next), where + "the script runs: " + said);
            };
            if (replaying) {
                foc::galactic_ai::NativeActions::bind_economic_replay_owners(world);
                world.set_native_effect_replayer(gc::NativeEffectKind::story_reward, [](auto& owner, const auto& effect, const auto&) {
                    const auto changed = effect.payload.back() ? owner.reveal_planet(last_planet, true) : owner.set_planet_access(last_planet, true, std::nullopt);
                    return changed ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(changed.error());
                });
                require(world.stage_native_replay(tape->native_effects, tape->final_tick_count, world.native_dropped(), tape->native_authors));
                world.mark_repeated_step(true);
            }
            require(world.step(executor));
            run(1);
            if (!replaying) {
                const gc::GalacticSession::NativeAuthorScope author(world, {gc::NativeWriter::story, 0});
                // Given twice with an orbit test between: without the writers, the story's last own entry is what tells a resident script that
                // the orbit test stood there before it.
                for (const bool again : {false, true}) {
                    expect(take(reveals ? world.reveal_planet(last_planet, true) : world.set_planet_access(last_planet, true, std::nullopt)) != again,
                        where + "the reward changes the planet once");
                    // The planet access operation of the story's rewards; its last byte tells this test which of the two it was.
                    require(world.append_native_effect(gc::NativeEffectKind::story_reward, {6, static_cast<std::uint8_t>(reveals)}));
                    if (!again) require(world.recheck_native_orbit_for_next_step(2, 11, executor));
                }
            }
            world.mark_repeated_step(replaying); // the resident scripts run where the next step begins
            run(2);
            world.mark_repeated_step(false);
            expect(global("Before") == (reveals ? "1" : "3") && global("After") == (reveals ? "3" : "1"),
                where + "the target is one that was open at the call, " + global("Before") + " and then " + global("After"));
            const auto before = global("World_Before"), after = global("World_After");
            expect(before != after && (reveals ? before.find("shown") == std::string::npos && after.find("shown") != std::string::npos
                : before.find("restricted") == std::string::npos && before.find("closed") == std::string::npos
                    && after.find("restricted") != std::string::npos && after.find("closed") != std::string::npos),
                where + "the reward is not there before it is given:" + before + " and then" + after);
            const auto snapshot = world.snapshot();
            for (const auto& fleet : snapshot->fleets())
                if (fleet.id == 10) expect(bool(fleet.motion.transit) != reveals, where + "the fleet has a way to C only when C was known");
            if (!replaying) tape = world.record();
            if (!marked) tape->native_authors.clear();
            expect(world.native_effects().size() == tape->native_effects.size(), where + "no call writes a second entry");
            const auto bytes = world.canonical_state_bytes();
            const auto state = "" + global("Before") + "|" + before + "|" + global("After") + "|" + after + "|" + said + "|" + std::string(bytes.begin(), bytes.end());
            if (reference.empty()) reference = state;
            expect(state == reference, where + "the script and the galaxy of the live game on one worker");
        }
    }
}

// #12995: the same through the story scripts of a whole session: two scripts of one step, a plot's reward after them, and a resident
// script that runs after that reward. A replay with the same scripts writes nothing again, no script ends, and the scripts hold the
// identities of the live game. The plot's reward writes a type lock, or it reserves an identity: then no entry of the story's own kinds
// stands between the scripts' entries and those of the resident script. With `Calls::merge` the first script calls Change_Owner on the
// fleet that its Assemble_Fleet has just merged away: a warning without a result, and the script goes on.
// With `Calls::search` it looks for the newest object of a type before its creation, after it and after the removal (#13295).
enum class Calls { lock, reserve, merge, search };
void story_scripts_repeat_their_world_calls(const Calls calls) {
    const bool reserves = calls == Calls::reserve, merges = calls == Calls::merge, searches = calls == Calls::search;
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace ga = eawr::script::foc::galactic_ai;
    namespace st = gc::story;
    using Kind = gc::NativeEffectKind;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto root = std::filesystem::temp_directory_path() / ("eawr-story-world-calls-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Clean {
        std::filesystem::path path;
        ~Clean() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } clean{root};
    constexpr gc::TypeId locked_type = 3;
    auto config = native_force_fixture();
    config.production->technology_types = {{locked_type, 0, false, false, {1}}};
    std::filesystem::create_directories(root / "scripts" / "story");
    // `first`: the pump from which a script calls; `last`: the pump at which it stops.
    const auto script = [&](const std::string& name, const std::string& body, const int first, const int last, const bool resident) {
        std::ofstream file(root / "scripts" / "story" / (name + ".lua"), std::ios::binary);
        if (resident) file << "function Base_Definitions() ServiceRate = 0 end\n";
        file << "Pumps = 0\nMade = nil\nKept = nil\nParent = nil\nBefore = nil\nFound = nil\nAfter = nil\nOwner = nil\nDeclined = 0\nDone = 0\nWhy = nil\nfunction Story_Event_Trigger(name) end\n"
                "function New(kind) return Spawn_Unit(Find_Object_Type(kind), FindPlanet(\"B\"), Find_Player(\"Alpha\"))[1] end\n"
                "function main()\n    while true do\n        Pumps = Pumps + 1\n        if Pumps >= "
             << first << " and Pumps <= " << last << " then\n" << body
             << "            Done = Done + 1\n        end\n        coroutine.yield(true)\n    end\nend\n";
    };
    const std::string declined = "            Kept, Why = pcall(function() New(\"Crew\") end)\n            if not Kept then Declined = Declined + 1 end\n";
    if (merges) script("First", "            Made = New(\"Cruiser\")\n            Parent = Made.Get_Parent_Object()\n"
        "            Kept = Assemble_Fleet({Probe_Ship(), Made})\n"
        "            Declined = table.getn({Parent.Change_Owner(Find_Player(\"Beta\"))})\n", 3, 3, false);
    else if (searches) script("First", "            Before = Find_First_Object(\"Ship\")\n            Owner = FindPlanet(\"B\").Get_Owner()\n"
        "            Made = New(\"Ship\")\n" + declined + "            Found = Find_First_Object(\"Ship\")\n            Parent = Made.Get_Parent_Object()\n"
        "            Kept = New(\"Ship\")\n            Kept.Despawn()\n            Made.Despawn()\n            After = Find_First_Object(\"Ship\")\n"
        "            Kept = New(\"Ship\")\n            Story_Event(\"Reward_0\")\n", 3, 3, false);
    else script("First", "            Made = New(\"Ship\")\n" + declined + "            Kept = New(\"Ship\")\n            Made.Despawn()\n"
        "            Story_Event(\"Reward_0\")\n", 3, 3, false);
    script("Second", "            Find_Player(\"Alpha\").Give_Money(5)\n            Made = New(\"Ship\")\n            Kept = New(\"Ship\")\n", 3, 3, false);
    script("Third", "            Before = Find_First_Object(\"Ship\")\n            Made = New(\"Ship\")\n            Found = Find_First_Object(\"Ship\")\n" + declined + "            Kept = New(\"Ship\")\n            Made.Despawn()\n", 2, 6, true);
    std::vector<st::SubPlotDef> plots;
    for (const std::string name : {"First", "Second", "Third"}) {
        st::SubPlotDef plot; plot.name = name + ".xml"; plot.script = name; plot.owner = 1;
        st::EventDef event; event.name = "PAID"; event.type = "STORY_AI_NOTIFICATION"; event.params[1] = {name == "First" ? "Reward_0" : "Never"};
        event.reward_type = reserves ? "UNIQUE_UNIT" : "LOCK_UNIT"; event.reward_params[0] = {"Crew"};
        plot.events = {event};
        plots.push_back(std::move(plot));
    }
    eawr::vfs::MountSpec mount; mount.layer_id = "story-world-calls"; mount.data_root = root;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const auto content = take(campaign::GalacticStoryScripts::load(files, plots));
    const auto place = [](const ga::ActionRequest& request, eawr::sim::EntityId first, const std::vector<Fixed>& special) {
        using Result = eawr::core::Result<Placement>;
        if (request.type == 2) { // a ship in a fleet of its own
            Placement result; result.next_id = first + 2; result.special_control = special;
            result.fleets.push_back({first, 1, 2, {{first + 1, 2}}});
            result.contents.push_back({first + 1, {}});
            for (unsigned i = 0; i < 2; ++i) {
                gc::CensusObject actor; actor.id = first + i; actor.original_type = actor.current_type = i + 1;
                actor.owner = 1; actor.planet = 2; actor.container = i == 0 ? 2 : first;
                actor.combat_role = i == 1 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
                result.originals.push_back(actor);
            }
            return Result::success(std::move(result));
        }
        if (request.type != 1) {
            eawr::core::Diagnostic error; error.code = "test.placement"; error.message = "this type has no place";
            return Result::failure(std::move(error));
        }
        Placement result; result.next_id = first + 1; result.special_control = special;
        result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
        result.originals.push_back(actor);
        return Result::success(std::move(result));
    };
    std::string reference, reference_globals;
    std::vector<gc::NativeEffect> written;
    std::optional<gc::GalacticReplay> tape;
    for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool replaying : {false, true}) {
        const std::string where = std::string("#12995 story scripts") + (reserves ? " and a reward that reserves an identity, "
            : merges ? " and a call on a fleet that is merged away, " : searches ? " and searches, " : ", ") + (replaying ? "in a replay, " : "live, ") + std::to_string(workers) + " workers: ";
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = replaying ? take(campaign::GameSession::from_replay(*tape)) : take(campaign::GameSession::create(config));
        game.set_story_identities({{1, "A"}, {2, "B"}, {3, "C"}}, {{1, "ALPHA"}, {2, "BETA"}, {3, "GAMMA"}}, {{1, "SHIP"}, {2, "TRANSPORT"}, {3, "CREW"}});
        campaign::GalacticStoryPlayers players;
        players.factions = {"Alpha", "Beta", "Gamma"};
        players.players = {{1, "Alpha"}, {2, "Beta"}, {3, "Gamma"}};
        players.planets = {{"A", 1}, {"B", 2}, {"C", 3}};
        players.types = {{"Ship", 1}, {"Cruiser", 2}, {"Crew", locked_type}};
        auth::SessionConfig scheduler;
        scheduler.seed = config.seed; scheduler.galactic_clock = true; scheduler.tick_duration = {1, 30};
        const auto link = std::make_shared<campaign::GalacticStoryLink>();
        const auto read_world = std::make_shared<const gc::GalacticSession*>(nullptr);
        auto story = take(campaign::create_galactic_story_scheduler(*content, scheduler, false, players,
            [read_world] { return *read_world ? campaign::galactic_world_as_found(**read_world) : nullptr; }, {}, link));
        require(story.register_binding("Probe_Ship", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 20}}});
        }));
        std::vector<std::string> notes;
        require(campaign::start_galactic_story_scripts(story, *content, notes));
        expect(notes.empty(), where + "the scripts start");
        st::Config names; names.factions = {{"ALPHA", 1}, {"BETA", 2}};
        require(game.install_story(names, {{1, "plot.xml"}}, plots));
        require(game.install_galactic_scripts(take(auth::ScriptScheduler::create(scheduler, {})), std::move(story)));
        game.bind_story_scripts(content);
        std::vector<std::uint64_t> resident;
        for (const auto& entry : content->entries()) if (entry.script == "Third") resident.push_back(entry.instance);
        expect(resident.size() == 1, where + "the resident script is bound");
        game.galactic_scripts()->set_story_resident_instances(resident);
        game.set_story_rewards([reserves](gc::GalacticSession& owner, const st::Triggered& record, const eawr::sim::PartitionExecutor&) {
            using Applied = eawr::core::Result<campaign::GameSession::StoryRewardOutcome>;
            if (reserves) {
                const auto next = owner.next_entity_id();
                const auto kept = owner.reserve_native_identity_frontier(next, next + 1);
                return kept ? Applied::success({true, {}}) : Applied::failure(kept.error());
            }
            const auto moved = owner.apply_production_lock({record.owner, 0, locked_type, false});
            return moved ? Applied::success({true, {}}) : Applied::failure(moved.error());
        });
        auto& world = game.galactic_scripts()->parent_world();
        *read_world = &world;
        if (replaying) ga::NativeActions::bind_economic_replay_owners(world, [&](const ga::ActionRequest& request, const auto& snapshot, auto first) {
            return place(request, first, snapshot.control()->planets[1].special_control);
        });
        campaign::GalacticWorldImmediateRules rules; rules.credit_multipliers.emplace(1, f(1)); rules.ai_players.insert(1);
        rules.placement = [&](const ga::ActionRequest& request, const auto& view, auto first) {
            if (request.type != locked_type) return place(request, first, view.presence.special_control);
            // #13298: the reason names what the creation finds at the planet, which later calls of the step change.
            eawr::core::Diagnostic error; error.code = "test.placement";
            error.message = "no place beside " + std::to_string(view.production.objects.size()) + " objects";
            return eawr::core::Result<Placement>::failure(std::move(error));
        };
        campaign::add_galactic_despawn_rule(rules); campaign::add_galactic_owner_rule(rules); campaign::add_galactic_assemble_rule(rules);
        require(game.galactic_scripts()->story_scheduler().set_immediate_effect_host(
            campaign::make_galactic_world_immediate_host(world, std::move(rules), 64), 4));
        require(game.connect_story_link(link));
        std::string failure, ended;
        int warned = 0;
        const int steps = replaying ? static_cast<int>(tape->final_tick_count) : 8;
        for (int step = 0; step < steps && failure.empty(); ++step) {
            const auto stepped = game.step(executor);
            if (!stepped) { failure = stepped.error().message; break; }
            for (const auto& diagnostic : stepped.value().diagnostics)
                if (diagnostic.message.find("Change_Owner -- this object is dead!") != std::string::npos) ++warned;
                else if (diagnostic.message.find("story script ") != std::string::npos && ended.empty()) ended = diagnostic.message;
        }
        expect(failure.empty(), where + "the session goes on" + (failure.empty() ? "" : ": " + failure));
        if (!failure.empty()) break;
        expect(ended.empty(), where + "no script ends" + (ended.empty() ? "" : ": " + ended));
        std::string globals;
        for (const auto& entry : content->entries()) {
            for (const std::string name : {"Made", "Kept", "Before", "Found", "After", "Parent", "Owner", "Declined", "Done", "Why"}) {
                const auto value = take(game.galactic_scripts()->story_scheduler().read_global(entry.instance, name));
                globals += entry.script + "." + name + "=";
                if (value) {
                    if (const auto* handle = std::get_if<auth::Handle>(&value->data)) globals += std::to_string(handle->id);
                    else if (const auto* number = std::get_if<eawr::script::numeric::LuaNumber>(&value->data))
                        globals += std::to_string(static_cast<int>(*number));
                    else if (const auto* words = std::get_if<std::string>(&value->data)) globals += "\"" + *words + "\"";
                }
                globals += " ";
            }
        }
        expect(globals.find("no place beside ") != std::string::npos, where + "pcall gives the reason of a refused creation: " + globals);
        const auto effects = game.galaxy().native_effects();
        const auto count = [&](const Kind kind) { return std::ranges::count_if(effects, [&](const auto& row) { return row.kind == kind; }); };
        expect(warned == (merges ? 1 : 0), where + std::to_string(warned) + " calls on a deleted fleet warn");
        if (merges) {
            expect(globals.find("First.Declined=0 First.Done=1") != std::string::npos, where + "the call answers nothing and the script goes on: " + globals);
            for (const auto& fleet : game.galaxy().snapshot()->fleets())
                if (fleet.id == 10) expect(fleet.owner == 1 && fleet.members.size() == 4, where + "the assembled fleet has the new ship and its owner");
        }
        if (searches) {
            const auto held = [&](const std::string& name) {
                const auto at = globals.find("First." + name + "=");
                return at == std::string::npos ? std::string{} : globals.substr(at + name.size() + 7, globals.find(' ', at) - at - name.size() - 7);
            };
            expect(!held("Made").empty() && held("Found") == held("Made") && held("After") == held("Before") && held("Before") != held("Made")
                && held("Owner") == "1" && held("Parent") == "2", where + "the script finds its own object while it is there: " + globals);
        }
        expect(count(Kind::magic) == (merges ? 13 : searches ? 15 : 14) && count(Kind::object_despawn) == (merges ? 5 : searches ? 7 : 6) && count(Kind::cash) == 1
                && count(Kind::fleet) == (merges ? 1 : 0) && count(Kind::production_lock) == (calls == Calls::lock || searches ? 1 : 0) && count(Kind::identity_reservation) == (reserves ? 1 : 0),
            where + "each accepted call is in the journal once, " + std::to_string(effects.size()) + " entries");
        const auto state = game.state_sha256() + game.story_engine()->digest();
        if (!replaying) tape = game.record();
        if (reference.empty()) { reference = state; reference_globals = globals; written.assign(effects.begin(), effects.end()); }
        expect(std::ranges::equal(effects, written), where + "the journal of the live game on one worker");
        expect(globals == reference_globals, where + "the scripts hold what they hold in the live game: " + globals + "instead of " + reference_globals);
        expect(state == reference, where + "the galaxy and the plots of the live game on one worker");
    }
}

// WST-55/57 (#12727): a story script's Story_Event and Invade of one frame, with the real plots and the real landing. The event wakes
// the mission that waits at the planet. Sent before the Invade, the mission takes the landing over; sent after it, it is too late.
void script_event_before_its_invade_arms_the_mission() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace st = gc::story;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto root = std::filesystem::temp_directory_path() / ("eawr-story-invade-order-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Clean {
        std::filesystem::path path;
        ~Clean() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } clean{root};
    auto config = native_force_fixture(); // fleet 10 of player 1 orbits player 2's planet 2 with the transports 21 and 31
    config.planets[1].owner = 2; config.control->planets[1].ground_base = {2, 1};
    for (auto& row : config.observer->planets) if (row.planet == 2) row.current_owner = row.current_controller = 2;
    st::EventDef arm; arm.name = "ARM"; arm.type = "STORY_AI_NOTIFICATION"; arm.params[1] = {"Arm_Note"};
    st::EventDef mission; mission.name = "MISSION"; mission.type = "STORY_LAND_ON"; mission.params[0] = {"B"}; mission.prereqs = {{"ARM"}};
    mission.reward_type = "LINK_TACTICAL"; mission.reward_params[0] = {"B"}; mission.reward_params[1] = {"SPACE"};
    config.production->technology_types = {{3, 0, false, false, {1}}}; // for the type lock written beside the script
    st::SubPlotDef plot; plot.name = "Order.xml"; plot.script = "Order_Script"; plot.owner = 1; plot.events = {arm, mission};
    const std::vector<st::SubPlotDef> plots{plot};
    const std::string event = "            Story_Event(\"Arm_Note\")\n", invade = "            Probe_Fleet().Invade()\n";
    enum class Run { live, replay, silent_replay };
    // `last`: the recording ends with the step of the landing, and the journal has room for that one entry only. `resident`: the script
    // runs as the campaign's scoring script does, before the galactic mode of a step instead of after it (GFS-02).
    // `refused`: a later order finds the journal full, so the script ends there, in the live game and in its replay; with `last` the
    // recording ends with that step. `caught`: the script catches the refusal and only then sends its event. `spare`: more entries.
    // `beside`: an entry that no script wrote, made live at the completed frontier directly before the script's third pump (#13070).
    enum class Beside { none, maximum, lock, level };
    struct Case { const char* name; std::string what, body; bool before{}, full{}, last{}, resident{}, tech{}, refused{}, caught{}; int spare{}; Beside beside{}; };
    const std::string tech_level = "            Find_Player(\"Alpha\").Set_Tech_Level(1)\n";
    const std::string pump = "            coroutine.yield(true)\n";
    const std::string caught_invade = "            if not pcall(function() Probe_Fleet().Invade() end) then Story_Event(\"Arm_Note\") end\n";
    const std::string idle_invade = "            Probe_Gone_Fleet().Invade()\n"; // the fleet no longer exists: no order and no entry
    for (const auto& [name, what, body, before, full, last, resident, tech, refuses, caught, spare, beside] : {
             Case{.name = "before", .what = "WST-57 an event before the Invade: ", .body = event + invade, .before = true},
             Case{.name = "after", .what = "WST-57 an event after the Invade: ", .body = invade + event},
             Case{.name = "last-before", .what = "WST-57 an event before the Invade of the last recorded step: ", .body = event + invade, .before = true, .last = true},
             Case{.name = "last-after", .what = "WST-57 an event after the Invade of the last recorded step: ", .body = invade + event, .last = true},
             Case{.name = "resident-before", .what = "WST-57 a resident script's event before its Invade: ", .body = event + invade, .before = true, .resident = true},
             Case{.name = "resident-after", .what = "WST-57 a resident script's event after its Invade: ", .body = invade + event, .resident = true},
             Case{.name = "resident-last", .what = "WST-57 a resident script's event before its Invade in the last recorded step: ", .body = event + invade,
                 .before = true, .last = true, .resident = true},
             Case{.name = "full", .what = "WST-57 two orders with room for one journal entry: ", .body = invade + invade, .full = true},
             Case{.name = "tech", .what = "WST-57 an order and a tech level with room for one journal entry: ", .body = invade + tech_level, .full = true, .tech = true},
             Case{.name = "refused-last", .what = "WST-57 an order at a full journal in the last recorded step: ", .body = invade + pump + invade + event,
                 .last = true, .refused = true},
             Case{.name = "refused-on", .what = "WST-57 an order at a full journal, the recording going on: ", .body = invade + pump + invade + event, .refused = true},
             Case{.name = "refused-resident", .what = "WST-57 a resident script's order at a full journal: ", .body = invade + pump + invade + event,
                 .last = true, .resident = true, .refused = true},
             Case{.name = "refused-idle", .what = "WST-57 a gone fleet's Invade at a full journal: ", .body = invade + pump + idle_invade + event,
                 .last = true, .refused = true},
             Case{.name = "caught", .what = "WST-57 a caught second order with room for one journal entry: ", .body = invade + caught_invade, .last = true, .caught = true},
             Case{.name = "spare", .what = "WST-57 a gone fleet's Invade before the tech level that takes the last entry: ", .body = invade + idle_invade + event + tech_level,
                 .last = true, .tech = true, .spare = 1},
             Case{.name = "beside-maximum", .what = "#13070 a resident script's caught second order after a maximum level written beside it: ", .body = invade + caught_invade,
                 .last = true, .resident = true, .caught = true, .spare = 1, .beside = Beside::maximum},
             Case{.name = "beside-lock", .what = "#13070 a resident script's caught second order after a type lock written beside it: ", .body = invade + caught_invade,
                 .last = true, .resident = true, .caught = true, .spare = 1, .beside = Beside::lock},
             Case{.name = "beside-level", .what = "#13070 a resident script's caught second order after a level written beside it: ", .body = invade + caught_invade,
                 .last = true, .resident = true, .caught = true, .spare = 1, .beside = Beside::level},
             Case{.name = "own-level", .what = "#13070 a resident script's own level before its order, with room for both: ", .body = tech_level + invade + event,
                 .last = true, .resident = true, .tech = true, .spare = 1},
             Case{.name = "own-level-after", .what = "#13070 a resident script's own level after its order, with room for both: ", .body = invade + tech_level + event,
                 .last = true, .resident = true, .tech = true, .spare = 1},
             Case{.name = "beside-own-level", .what = "#13070 a resident script's own level and orders after a maximum level written beside it: ",
                 .body = tech_level + invade + caught_invade, .last = true, .resident = true, .tech = true, .caught = true, .spare = 2, .beside = Beside::maximum},
             Case{.name = "beside-world-calls", .what = "#13070 a resident script's payment, level and order, then an order and a payment without room: ",
                 .body = "            Find_Player(\"Alpha\").Give_Money(5)\n" + tech_level + invade
                     + "            if not pcall(function() Probe_Fleet().Invade() end) and not pcall(function() Find_Player(\"Alpha\").Give_Money(5) end) then\n"
                       "                Story_Event(\"Arm_Note\")\n            end\n",
                 .last = true, .resident = true, .tech = true, .caught = true, .spare = 3, .beside = Beside::maximum}}) {
        const auto data = root / name;
        std::filesystem::create_directories(data / "scripts" / "story");
        {
            std::ofstream script(data / "scripts" / "story" / "Order_Script.lua", std::ios::binary);
            if (resident) script << "function Base_Definitions() ServiceRate = 0 end\n";
            script << "Pumps = 0\nfunction Story_Event_Trigger(name) end\nfunction main()\n    while true do\n"
                      "        Pumps = Pumps + 1\n        if Pumps == 3 then\n"
                   << body
                   << "        end\n        coroutine.yield(true)\n    end\nend\n";
        }
        eawr::vfs::MountSpec mount; mount.layer_id = "story-invade-order"; mount.data_root = data;
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        const auto content = take(campaign::GalacticStoryScripts::load(files, plots));
        std::string reference;
        std::optional<gc::GalacticReplay> tape;
        std::optional<int> told_at; // the live step in which the plots hear the landing
        for (const auto workers : {1U, 2U, 4U, 8U}) for (const Run run : {Run::live, Run::replay, Run::silent_replay}) {
            const bool replaying = run != Run::live;
            if (full && replaying) continue; // nothing is recorded
            if (run == Run::silent_replay && (refuses || caught || spare)) continue; // about the script's own orders
            const std::string where = what + (run == Run::live ? "live, " : run == Run::replay ? "in a replay with its scripts, " : "in a replay whose script orders nothing, ");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = replaying ? take(campaign::GameSession::from_replay(*tape)) : take(campaign::GameSession::create(config));
            game.set_story_identities({{1, "A"}, {2, "B"}, {3, "C"}}, {{1, "ALPHA"}, {2, "BETA"}, {3, "GAMMA"}},
                {{1, "SHIP"}, {2, "TRANSPORT"}, {3, "CREW"}});
            campaign::GalacticStoryPlayers players;
            players.factions = {"Alpha", "Beta", "Gamma"};
            players.players = {{1, "Alpha"}, {2, "Beta"}, {3, "Gamma"}};
            auth::SessionConfig scheduler;
            scheduler.seed = config.seed; scheduler.galactic_clock = true; scheduler.tick_duration = {1, 30};
            const auto link = std::make_shared<campaign::GalacticStoryLink>();
            auto story = take(campaign::create_galactic_story_scheduler(*content, scheduler, false, players, {}, {}, link));
            require(story.register_binding("Probe_Fleet", [run](auth::BindingContext&, const auth::ValueList&) {
                const std::uint64_t probed = run == Run::silent_replay ? 999 : 10; // no object has id 999: its Invade orders nothing
                return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, probed}}});
            }));
            require(story.register_binding("Probe_Gone_Fleet", [](auth::BindingContext&, const auth::ValueList&) {
                return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 999}}});
            }));
            std::vector<std::string> notes;
            require(campaign::start_galactic_story_scripts(story, *content, notes));
            st::Config names; names.factions = {{"ALPHA", 1}, {"BETA", 2}};
            require(game.install_story(names, {{1, "plot.xml"}}, plots));
            require(game.install_galactic_scripts(take(auth::ScriptScheduler::create(scheduler, {})), std::move(story)));
            game.bind_story_scripts(content);
            if (resident) game.galactic_scripts()->set_story_resident_instances({content->entries().front().instance});
            if (tech) game.set_story_rewards([](gc::GalacticSession& owner, const st::Triggered& record, const eawr::sim::PartitionExecutor&) {
                using Applied = eawr::core::Result<campaign::GameSession::StoryRewardOutcome>;
                gc::GalacticSession::TechnologyWrite write;
                write.player = record.owner; write.target = 1; write.maximum = gc::GalacticSession::TechnologyMaximum::raise_to_target;
                const auto written = owner.set_technology(write);
                return written ? Applied::success({true, {}}) : Applied::failure(written.error());
            });
            auto& world = game.galactic_scripts()->parent_world();
            if (replaying) eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(world);
            if (replaying) world.set_native_effect_replayer(gc::NativeEffectKind::story_reward, [](auto& owner, const auto& effect, const auto&) {
                return campaign::replay_scripted_invasion(owner, effect);
            });
            campaign::GalacticWorldImmediateRules rules; rules.credit_multipliers.emplace(1, f(1));
            campaign::add_galactic_fleet_move_rules(rules, [] { return false; });
            require(game.galactic_scripts()->story_scheduler().set_immediate_effect_host(
                campaign::make_galactic_world_immediate_host(world, std::move(rules), 32), 4));
            // Without a local player the order lands nothing and the fleet stays in orbit for the next one; the plots hear it all the same.
            const auto local = refuses || beside != Beside::none ? std::nullopt : std::optional<gc::PlayerId>(1);
            link->set_invasion([&world, local](const auto planet, const auto transports) {
                world.note_native_output_published();
                return campaign::land_scripted_invasion(world, local, planet, transports);
            });
            require(game.connect_story_link(link));
            std::size_t landings{}; // how often the plots hear a transport land
            if (full || last || refuses) world.set_command_journal_bound(1 + static_cast<std::uint64_t>(spare));
            std::string failure; bool refused{}, written{};
            std::optional<int> heard_at;
            const int steps = replaying && (last || refuses) ? static_cast<int>(tape->final_tick_count) : refuses ? 12 : 5;
            for (int step = 0; step < steps && failure.empty(); ++step) {
                if (beside != Beside::none && !replaying && !written) {
                    const auto pumps = take(game.galactic_scripts()->story_scheduler().read_global(content->entries().front().instance, "Pumps"));
                    const auto* pumped = pumps ? std::get_if<eawr::script::numeric::LuaNumber>(&pumps->data) : nullptr;
                    if (pumped && static_cast<int>(*pumped) == 2) {
                        written = true;
                        gc::GalacticSession::TechnologyWrite write; write.player = 1; write.target = beside == Beside::maximum ? 3 : 1;
                        write.process_unlocks = write.request_sound = beside == Beside::level;
                        write.maximum = beside == Beside::maximum ? gc::GalacticSession::TechnologyMaximum::set_only : gc::GalacticSession::TechnologyMaximum::raise_to_target;
                        if (beside == Beside::lock) require(world.apply_production_lock({1, 0, 3, false}));
                        else require(world.set_technology(write));
                    }
                }
                const auto stepped = game.step(executor);
                if (!stepped) { failure = stepped.error().message; break; }
                for (const auto& notice : stepped.value().story_notices)
                    if (const auto* travel = std::get_if<st::TravelNotice>(&notice.payload); travel && travel->kind == st::Travel::land) {
                        ++landings;
                        if (!heard_at) heard_at = step;
                    }
                for (const auto& row : stepped.value().diagnostics)
                    if (row.message.find("journal is full") != std::string::npos) refused = true;
                if (resident && !refuses) {
                    // The checkpoint has no place for a landing that waits for the resident script: no save until that script has run.
                    const auto saved = game.save_checkpoint_state();
                    if (replaying && step + 1 == told_at)
                        expect(!saved && saved.error().message.find("a replayed landing waits") != std::string::npos,
                            where + "no save while the landing waits for its script");
                    else expect(bool(saved), where + "a save in step " + std::to_string(step) + (saved ? "" : ": " + saved.error().message));
                }
                if (last && !replaying && (refuses ? refused : !game.galaxy().native_effects().empty())) break; // the recording ends here
            }
            expect(failure.empty(), where + "the session goes on" + (failure.empty() ? "" : ": " + failure));
            if (refuses) {
                expect(refused && !game.story_engine()->triggered(plot.name, "ARM"), where + "the script ends at the order without room");
                expect(landings == 2 && game.galaxy().native_effects().size() == 1, where + "only the first order lands");
                const auto state = game.state_sha256() + game.story_engine()->digest();
                if (!replaying) tape = game.record();
                if (!replaying && workers == 1U) reference = state;
                expect(state == reference, where + "the galaxy and the plots of the live game, on 1/2/4/8 workers");
                continue;
            }
            if (tech && !spare) {
                const auto& effects = game.galaxy().native_effects();
                expect(effects.size() == 1 && effects.front().kind == gc::NativeEffectKind::story_reward && landings == 2
                    && game.galaxy().snapshot()->player_economy()->players.front().current_tech == 0,
                    where + "the landing keeps its entry and the tech level is not applied");
                continue;
            }
            if (full) {
                expect(refused && game.galaxy().native_effects().size() <= 1, where + "the order without room is an error of the script");
                continue;
            }
            std::vector<std::uint8_t> order; // the journaled landing: operation 8, whose last byte is the plots' answer
            for (const auto& effect : game.galaxy().native_effects())
                if (effect.kind == gc::NativeEffectKind::story_reward && !effect.payload.empty() && effect.payload.front() == 8) order = effect.payload;
            expect(notes.empty() && !order.empty() && game.story_engine()->triggered(plot.name, "ARM"),
                where + "the script runs, orders its landing and sends its event");
            expect(!order.empty() && order.back() == (before ? 1 : 0), where + (before ? "the mission takes the landing over" : "nothing holds the landing"));
            expect(landings == 2 && game.galaxy().native_effects().size() == 1U + static_cast<unsigned>(spare),
                where + "each of the two transports lands once, with one entry");
            expect(!refused, where + "the recorded order needs no second entry");
            if (spare && tech) expect(game.galaxy().snapshot()->player_economy()->players.front().current_tech == 1, where + "the script's tech level has its entry");
            expect(replaying || written == (beside != Beside::none), where + "the entry beside the script stands before its third pump");
            if (run == Run::silent_replay) continue; // the recorded landing is told all the same; its place among the events is not known
            expect(game.story_engine()->triggered(plot.name, "MISSION") == before,
                where + (before ? "the mission starts" : "the mission does not hear a landing from before it was armed"));
            const auto state = game.state_sha256() + game.story_engine()->digest();
            if (!replaying) { tape = game.record(); told_at = heard_at; }
            expect(heard_at == told_at, where + "the plots hear the landing in the step of the live game");
            if (!replaying && workers == 1U) reference = state;
            expect(state == reference, where + "equal on 1/2/4/8 workers");
        }
    }
}
// #13070: the orders of resident scripts near a full journal, on the world alone. Each letter is one call: T a Set_Tech_Level, D one that
// this test's provider declines for its level (taken, but it writes nothing), I an Invade, G a Give_Money, whose entry the call itself repeats (#12995). What D
// kept is free again after its service, so a later one can write where this one's Invade was refused. A replay takes and refuses what the live game did, whatever stood in the
// journal before the service, also in a second script's service and in a recording that starts at a save made after that entry.
// #13477: more calls that the live game takes and whose write it declines: U a Lock_Tech of a type outside the production registry, N one of
// a type that the reward provider does not know, P a Set_Tech_Level for a faction without an active player, W one for a player without an
// account. L is a Lock_Tech that writes, A a Give_Money for a player with an AI.
// #13296: C beside the script is a payment of 5 by the AI of player 1. `marked`: only a recording with the writers of its entries can
// decide the case. There what stands beside the script is the story's, or nobody's as a debug console's level is, which has no mark.
void resident_orders_count_only_their_own_entries() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    using Maximum = gc::GalacticSession::TechnologyMaximum;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    auto config = native_force_fixture(); // fleet 10 of player 1 orbits player 2's planet 2 with the transports 21 and 31
    config.planets[1].owner = 2; config.control->planets[1].ground_base = {2, 1};
    for (auto& row : config.observer->planets) if (row.planet == 2) row.current_owner = row.current_controller = 2;
    config.production->technology_types = {{3, 0, false, false, {1}}};
    const std::vector<eawr::sim::EntityId> transports{21, 31};
    const auto past = gc::supported_tech_level(config) + 1;
    using Call = gc::GalacticSession::ScriptTechnologyCall;
    // The ordered commit's input for each technology letter, and what a reward provider makes of it.
    const auto technology = [past](const char call) -> std::optional<std::array<std::string, 3>> {
        switch (call) {
        case 'T': return {{"SET_TECH_LEVEL", "ALPHA", "1"}};
        case 'D': return {{"SET_TECH_LEVEL", "ALPHA", std::to_string(past)}};
        case 'P': return {{"SET_TECH_LEVEL", "GAMMA", "1"}};
        case 'W': return {{"SET_TECH_LEVEL", "DELTA", "1"}};
        case 'L': return {{"LOCK_TECH", "CREW", ""}};
        case 'U': return {{"LOCK_TECH", "STATION", ""}};
        case 'N': return {{"LOCK_TECH", "NOWHERE", ""}};
        default: return std::nullopt;
        }
    };
    const auto level_of = [past](const Call& call) -> std::optional<gc::GalacticSession::TechnologyWrite> {
        const std::map<std::string_view, gc::PlayerId> active{{"ALPHA", 1}, {"DELTA", 9}}; // GAMMA has no active player, player 9 no account
        const auto player = active.find(call.name);
        gc::GalacticSession::TechnologyWrite write; write.target = std::stoll(std::string(call.level)); write.maximum = Maximum::raise_to_target;
        if (player == active.end() || write.target >= past) return std::nullopt;
        write.player = player->second;
        return write;
    };
    const auto lock_of = [](const Call& call) -> std::optional<gc::GalacticSession::ProductionLockWrite> {
        const std::map<std::string_view, gc::TypeId> types{{"CREW", 3}, {"STATION", 4}}; // type 4 is not in the production registry
        const auto type = types.find(call.name);
        return type == types.end() ? std::nullopt : std::optional(gc::GalacticSession::script_tech_write(call.player, type->second, false));
    };
    enum class Beside { none, maximum, lock, level, paid };
    struct Case { Beside beside{}; std::uint64_t room{}; std::vector<std::string> services; std::string answers; bool marked{}; };
    for (const auto& row : {
             Case{Beside::maximum, 2, {"II"}, "+-"}, Case{Beside::lock, 2, {"II"}, "+-"}, Case{Beside::level, 2, {"II"}, "+-"},
             Case{Beside::none, 2, {"II"}, "++"}, Case{Beside::none, 2, {"TI"}, "++"}, Case{Beside::none, 2, {"IT"}, "++"}, Case{Beside::none, 2, {"TII"}, "++-"},
             Case{Beside::maximum, 3, {"TII"}, "++-"}, Case{Beside::lock, 3, {"ITI"}, "++-"}, Case{Beside::level, 3, {"TII"}, "++-"},
             Case{Beside::maximum, 2, {"I", "I"}, "+-"}, Case{Beside::lock, 2, {"I", "T"}, "+-"}, Case{Beside::maximum, 2, {"", "II"}, "+-"},
             Case{Beside::maximum, 3, {"I", "II"}, "++-"}, Case{Beside::lock, 3, {"T", "II"}, "++-"}, Case{Beside::level, 3, {"I", "TI"}, "++-"},
             Case{Beside::none, 1, {"D", "TI"}, "++-"}, Case{Beside::maximum, 2, {"D", "TI"}, "++-"}, Case{Beside::none, 1, {"DI"}, "+-"},
             Case{Beside::none, 3, {"GTIIG"}, "+++--"}, Case{Beside::maximum, 4, {"GTIIG"}, "+++--"}, Case{Beside::level, 2, {"GT"}, "+-"},
             Case{Beside::none, 2, {"GDI", "G"}, "++-+"}, Case{Beside::none, 3, {"GTDI", "G"}, "+++-+"}, Case{Beside::maximum, 3, {"GDI", "G"}, "++-+"},
             // #13477: a call without an entry takes none of a later service's, and what follows it in its service finds the room it left.
             Case{Beside::none, 1, {"DG", "G"}, "+-+"}, Case{Beside::none, 1, {"DD", "G"}, "+-+"}, Case{Beside::none, 1, {"U", "T"}, "++"}, Case{Beside::none, 1, {"U", "A"}, "++"},
             Case{Beside::none, 1, {"U", "L"}, "++"}, Case{Beside::none, 1, {"N", "L"}, "++"}, Case{Beside::none, 1, {"P", "T"}, "++"}, Case{Beside::none, 1, {"W", "T"}, "++"},
             Case{Beside::none, 1, {"N", "A"}, "++"}, Case{Beside::none, 1, {"P", "A"}, "++"}, Case{Beside::none, 1, {"W", "A"}, "++"},
             Case{Beside::none, 1, {"UL", "L"}, "+-+"}, Case{Beside::none, 1, {"NL", "L"}, "+-+"}, Case{Beside::none, 1, {"PT", "T"}, "+-+"}, Case{Beside::none, 1, {"WT", "T"}, "+-+"},
             Case{Beside::none, 1, {"UA", "A"}, "+-+"}, Case{Beside::none, 1, {"UI", "I"}, "+-+"}, Case{Beside::none, 2, {"UG", "G"}, "+++"}, Case{Beside::maximum, 2, {"DG", "G"}, "+-+"},
             // The same with that call in the middle of its service.
             Case{Beside::none, 2, {"GDG", "G"}, "++-+"}, Case{Beside::none, 2, {"GDD", "G"}, "++-+"}, Case{Beside::none, 2, {"GUT", "T"}, "++-+"}, Case{Beside::none, 2, {"GUA", "A"}, "++-+"},
             Case{Beside::none, 2, {"GPA", "A"}, "++-+"}, Case{Beside::none, 2, {"TUL", "L"}, "++-+"}, Case{Beside::none, 2, {"TNL", "L"}, "++-+"}, Case{Beside::none, 2, {"LWT", "T"}, "++-+"},
             Case{Beside::none, 2, {"DUG", "G"}, "++-+"}, Case{Beside::none, 3, {"GUG", "G"}, "++++"}, Case{Beside::none, 3, {"GUGG", "G"}, "+++-+"}, Case{Beside::none, 3, {"GUTI", "I"}, "+++-+"},
             // #13296: whose entry stands there decides.
             Case{Beside::level, 2, {"T", "T"}, "+-", true}, Case{Beside::lock, 2, {"L", "L"}, "+-", true}, Case{Beside::level, 3, {"T", "T"}, "++", true},
             Case{Beside::paid, 2, {"U", "G"}, "++", true}, Case{Beside::paid, 2, {"UG", "G"}, "+-+", true}, Case{Beside::paid, 1, {"U", "G"}, "--", true},
             Case{Beside::paid, 2, {"G", "G"}, "+-", true}, Case{Beside::paid, 2, {"N", "T"}, "++", true},
             Case{Beside::level, 2, {"DD", "G"}, "+-+", true}, Case{Beside::level, 3, {"DD", "G"}, "+++", true}, Case{Beside::level, 3, {"DDG", "G"}, "++-+", true},
             Case{Beside::none, 2, {"DD", "G"}, "+++"}, Case{Beside::level, 2, {"DD", "T"}, "+-+", true}, Case{Beside::lock, 3, {"GUG", "L"}, "++-+", true}})
        for (const bool saved : {false, true}) for (const bool marked : {false, true}) for (const bool console : {false, true}) {
            if (!marked && (row.marked || console)) continue;
            if (console && (row.beside == Beside::none || row.beside == Beside::paid)) continue;
            std::vector<std::uint8_t> save, state;
            std::optional<gc::GalacticReplay> tape;
            for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool replaying : {false, true}) {
                std::string calls;
                for (const auto& service : row.services) calls += service + " ";
                const std::string where = "#13070 " + calls + "with room for " + std::to_string(row.room) + ", beside " + std::to_string(static_cast<int>(row.beside))
                    + (saved ? ", from a save" : "") + (marked ? console ? ", with its writers and an entry of none" : ", with its writers" : "")
                    + (replaying ? ", in a replay, " : ", live, ") + std::to_string(workers) + " workers: ";
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                auto world = take(gc::GalacticSession::create(config));
                world.set_command_journal_bound(row.room);
                if (!replaying) {
                    const gc::GalacticSession::NativeAuthorScope author(world, {console ? gc::NativeWriter::unknown
                        : row.beside == Beside::paid ? gc::NativeWriter::ai : gc::NativeWriter::story, 0});
                    gc::GalacticSession::TechnologyWrite write; write.player = 1; write.target = row.beside == Beside::maximum ? 3 : 1;
                    write.maximum = row.beside == Beside::maximum ? Maximum::set_only : Maximum::raise_to_target;
                    if (row.beside == Beside::lock) require(world.apply_production_lock({1, 0, 3, false}));
                    else if (row.beside == Beside::paid) {
                        const auto added = take(world.add_credits(1, f(5), f(1)));
                        require(world.append_native_effect(gc::NativeEffectKind::cash,
                            eawr::script::foc::galactic_ai::economic_replay::cash(1, f(5), f(1), added)));
                    } else if (row.beside != Beside::none) require(world.set_technology(write));
                    if (saved) {
                        world.rebase_history();
                        save = take(world.save_checkpoint_state());
                    }
                }
                if (saved) {
                    auto loaded = take(gc::GalacticSession::create(config));
                    require(loaded.load_checkpoint_state(save));
                    world = std::move(loaded);
                    world.set_command_journal_bound(row.room);
                }
                if (replaying) {
                    eawr::script::foc::galactic_ai::NativeActions::bind_economic_replay_owners(world);
                    world.set_native_effect_replayer(gc::NativeEffectKind::story_reward, [](auto& owner, const auto& effect, const auto&) {
                        return campaign::replay_scripted_invasion(owner, effect);
                    });
                    require(world.stage_native_replay(tape->native_effects, tape->final_tick_count, world.native_dropped(), tape->native_authors));
                    world.mark_repeated_step(!tape->native_effects.empty());
                    require(world.replay_native_barrier(executor));
                }
                world.set_script_technology_rule([&](const gc::GalacticSession& owner, const Call& call) -> std::optional<gc::PlayerId> {
                    if (call.call == "SET_TECH_LEVEL") {
                        const auto write = level_of(call);
                        return write && owner.check_technology(*write) ? std::optional(write->player) : std::nullopt;
                    }
                    const auto write = lock_of(call);
                    return write && owner.check_production_lock(*write) ? std::optional(write->player) : std::nullopt;
                });
                campaign::GalacticWorldImmediateRules rules; rules.credit_multipliers = {{1, f(1)}, {2, f(1)}};
                if (calls.find('A') != std::string::npos || row.beside == Beside::paid) { // that player's payments can then be its AI's, too
                    rules.ai_players = {row.beside == Beside::paid ? 1U : 2U};
                    rules.birth_probe = [](const auto&, const auto&, auto, const auto&) { return eawr::core::Result<void>::success(); };
                }
                campaign::add_galactic_fleet_move_rules(rules, [] { return false; });
                const auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
                std::string answers;
                for (const auto& service : row.services) {
                    std::string taken;
                    auto batch = take(host->capture());
                    for (const char call : service) {
                        const auto answer = call == 'I'
                            ? batch->apply("galactic.story_invade", {auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 10}}})
                            : call == 'G' || call == 'A' ? batch->apply("galactic.give_money", {auth::Value{auth::Handle{eawr::script::foc::handle_player, call == 'A' ? 2U : 1U}},
                                  auth::Value::number(eawr::script::numeric::LuaNumber(5))})
                            : batch->apply(campaign::verb_keep_journal_entry, {auth::Value::text(technology(call).value()[0]),
                                  auth::Value{auth::Handle{eawr::script::foc::handle_player, 1}}, auth::Value::text(technology(call).value()[1]), auth::Value::text(technology(call).value()[2])});
                        answers += answer ? '+' : '-';
                        if (answer) taken += call;
                    }
                    require(host->publish(std::move(batch)));
                    // The ordered commit: the technology calls first, then the landings.
                    const gc::GalacticSession::NativeAuthorScope author(world, world.last_script_service());
                    for (const char call : taken) {
                        const auto text = technology(call);
                        if (!text) continue;
                        const Call order{(*text)[0], 1, (*text)[1], (*text)[2]};
                        if (replaying) { campaign::pass_repeated_script_technology(world, order); continue; }
                        world.take_reserved_journal_entry();
                        const auto before = world.native_effects().size();
                        bool written{};
                        if (order.call == "SET_TECH_LEVEL") { if (const auto write = level_of(order)) written = bool(world.set_technology(*write)); }
                        else if (const auto write = lock_of(order)) written = bool(world.apply_production_lock(*write));
                        expect(written == (call == 'T' || call == 'L') && world.native_effects().size() == before + (written ? 1U : 0U),
                            where + "only a call that is not declined writes an entry");
                    }
                    for (const char call : taken) if (call == 'I') {
                        if (replaying) campaign::pass_repeated_invasion(world, 2, transports);
                        else require(campaign::land_scripted_invasion(world, std::nullopt, 2, transports));
                    }
                    world.drop_reserved_journal_entries();
                }
                expect(answers == row.answers, where + "answers " + answers);
                expect(!replaying || world.native_effects().size() == tape->native_effects.size(), where + "no call writes a second entry");
                if (!replaying) tape = world.record();
                if (!marked) tape->native_authors.clear();
                const auto bytes = world.canonical_state_bytes();
                if (state.empty()) state = bytes;
                expect(bytes == state, where + "the galaxy of the live game on one worker");
            }
        }
}
// #13070 with #13295: the reads of a service around its own orders. Each letter is one call, as in the test above, except that D is a
// Set_Tech_Level far above the maximum, which is held there. Further R reads
// the accounts, levels, locks and fleets, and M stands for a MOVE_FLEET reward of the story that merges the other fleet into fleet 10.
// The ordered commit writes the technology calls and then the landings when the service has ended. The world that a service found stays
// as it was, but the script reads its own level from the call on (#13530), unless the call is refused (no room) or its write declined (P).
void reads_between_the_orders_of_a_service() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace foc = eawr::script::foc;
    using Maximum = gc::GalacticSession::TechnologyMaximum;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto fleet = [](std::uint64_t id) { return auth::Value{auth::Handle{foc::handle_game_object, id}}; };
    const auto player = auth::Value{auth::Handle{foc::handle_player, 1}};
    enum class Beside { none, maximum, lock };
    // `resident`: the services run at the frontier where their step began, else after a step. `together`: the ordered commit follows the
    // last service, as for the two script hosts of one step. `fleets`: player 1 has a second fleet at planet 2.
    // `levels`: the level that a script reads and the highest level at each R, in the live game. B is a Move_To of fleet 10 without a path, whose block
    // ends at once: the landing that its service orders after it is not pending yet, though a replay has queued it already (#13296).
    // V is a reward of the story that reveals planet 3 after the script's service: the B before it had no path there (#13600).
    struct Case { std::vector<std::string> services; std::string answers, levels; std::uint64_t room{1000}; Beside beside{}; bool together{}, fleets{}; };
    const std::vector<std::string> usual{"RGRTRIR", "R"};
    for (const auto& row : {
             Case{usual, "+++", "05 05 15 15 15 "},
             Case{usual, "+--", "05 05 05 05 05 ", 1}, // no room for the level, nor for the landing
             Case{usual, "++-", "05 05 15 15 15 ", 2}, // none for the landing
             Case{{"RGRPRIR", "R"}, "+++", "05 05 05 05 05 "}, // the level is declined at the commit
             Case{{"RDR", "R"}, "+", "05 55 55 "}, Case{{"RDRTRGR", "R"}, "+++", "05 55 15 15 15 "}, // #13530: held at the maximum
             Case{{"RDR", "R"}, "+", "03 33 33 ", 1000, Beside::maximum}, Case{{"RTR", "RDR", "R"}, "++", "05 15 15 55 55 "},
             Case{{"PRGR", "GR"}, "+-+", "05 05 05 ", 1}, Case{{"GPRG", "GR"}, "++-+", "05 05 ", 2}, // #13477: and gives its room back then
             Case{{"GTIR", "RGR"}, "++++", "15 05 05 ", 1000, Beside::none, true},
             Case{usual, "+++", "03 03 13 13 13 ", 1000, Beside::maximum}, Case{usual, "+++", "05 05 15 15 15 ", 1000, Beside::lock},
             Case{usual, "+--", "03 03 03 03 03 ", 2, Beside::maximum},
             Case{{"M", "RIR", "R"}, "+", "05 05 05 ", 1000, Beside::none, false, true},
             Case{{"M", "GTRIR", "R"}, "+++", "15 15 15 ", 1000, Beside::none, false, true},
             Case{{"RBIR", "R"}, "+", "05 05 05 "}, Case{{"BR", "BGI", "R"}, "++", "05 05 "},
             Case{{"BGR", "V"}, "+", "05 "}})
        for (const bool resident : {false, true}) for (const bool saved : {false, true}) for (const bool marked : {false, true}) {
            const bool moves = row.services.front().find('B') != std::string::npos;
            const bool reveals = row.services.back() == "V";
            const auto revealing = [](const gc::NativeEffect& effect) {
                return effect.kind == gc::NativeEffectKind::story_reward && !effect.payload.empty() && effect.payload.front() == 6; };
            // The story follows the step's own scripts and comes before the resident ones.
            if (reveals ? resident : moves && !resident) continue;
            if (marked && row.together) continue; // the scripted session commits each host's orders before the next one runs
            // What stands beside a script is known to have stood before it for a resident one only, and so does the story.
            if (resident ? row.together : row.beside != Beside::none || row.fleets) continue;
            auto config = native_force_fixture(); // fleet 10 of player 1 orbits player 2's planet 2 with the transports 21 and 31
            config.planets[1].owner = 2; config.control->planets[1].ground_base = {2, 1};
            for (auto& at : config.observer->planets) if (at.planet == 2) at.current_owner = at.current_controller = 2;
            config.production->technology_types = {{3, 0, false, false, {1}}};
            // Without access the block's end has no orbit test, and so no entry that would show a replay how it ended.
            if (moves) for (auto& at : config.movement->access) if (at.player == 1 && at.planet == 2) at.accessible = false;
            const auto past = gc::supported_tech_level(config) + 1;
            if (row.fleets) {
                config.fleets.push_back({12, 1, 2, {{23, 2}}});
                gc::CensusObject actor; actor.id = 23; actor.original_type = actor.current_type = 2; actor.owner = 1; actor.planet = 2;
                actor.container = 12; actor.combat_role = gc::ActorCombatRole::transport;
                config.census->objects.push_back(actor); config.movement->contents.push_back({23, {}});
                std::ranges::sort(config.census->objects, {}, &gc::CensusObject::id);
                std::ranges::sort(config.movement->contents, {}, [](const auto& at) { return at.container; });
            }
            std::string calls;
            for (const auto& service : row.services) calls += service + " ";
            std::vector<std::uint8_t> save, state;
            std::vector<std::string> reference;
            std::optional<gc::GalacticReplay> tape;
            for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool replaying : {false, true}) {
                const std::string where = "#13295 " + calls + "with room for " + std::to_string(row.room) + ", beside "
                    + std::to_string(static_cast<int>(row.beside)) + (resident ? ", resident" : ", in the step") + (saved ? ", from a save" : "") + (marked ? ", with its writers" : "")
                    + (replaying ? ", in a replay, " : ", live, ") + std::to_string(workers) + " workers: ";
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                auto world = take(gc::GalacticSession::create(config));
                world.set_command_journal_bound(row.room);
                if (!replaying) {
                    const gc::GalacticSession::NativeAuthorScope author(world, {gc::NativeWriter::story, 0});
                    gc::GalacticSession::TechnologyWrite write; write.player = 1; write.target = 3; write.maximum = Maximum::set_only;
                    if (row.beside == Beside::lock) require(world.apply_production_lock({1, 0, 3, false}));
                    if (row.beside == Beside::maximum) require(world.set_technology(write));
                    if (saved) {
                        world.rebase_history();
                        save = take(world.save_checkpoint_state());
                    }
                }
                if (saved) {
                    auto loaded = take(gc::GalacticSession::create(config));
                    require(loaded.load_checkpoint_state(save));
                    world = std::move(loaded);
                    world.set_command_journal_bound(row.room);
                }
                world.enable_native_invasions(true);
                if (replaying) {
                    foc::galactic_ai::NativeActions::bind_economic_replay_owners(world);
                    world.set_native_effect_replayer(gc::NativeEffectKind::story_reward, [&](auto& owner, const auto& effect, const auto&) {
                        if (!revealing(effect)) return campaign::replay_scripted_invasion(owner, effect);
                        const auto shown = owner.reveal_planet(3, true);
                        return shown ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(shown.error());
                    });
                    require(world.stage_native_replay(tape->native_effects, tape->final_tick_count, world.native_dropped(), tape->native_authors));
                    world.mark_repeated_step(true);
                    if (resident) require(world.replay_native_barrier(executor));
                }
                if (!resident) require(world.step(executor));
                world.set_script_technology_rule([](const auto&, const auto& call) { return call.name == "ALPHA" ? std::optional<gc::PlayerId>(1) : std::nullopt; });
                campaign::GalacticWorldImmediateRules rules; rules.credit_multipliers.emplace(1, f(1));
                campaign::add_galactic_fleet_move_rules(rules, [&world] { return world.pending_native_invasion() && !campaign::landing_to_come(world); });
                const auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
                std::string answers, levels;
                std::vector<std::string> reads;
                const auto read = [&](const auth::ImmediateEffectState& batch) {
                    const auto found = campaign::galactic_world_as_found(world);
                    std::string line;
                    for (const auto& account : found->player_economy()->players) line += " account " + std::to_string(account.credits.raw())
                        + " level " + std::to_string(account.current_tech) + " of " + std::to_string(account.maximum_tech);
                    for (const auto& lists : found->production()->players) {
                        line += " locked"; for (const auto type : lists.locked) line += " " + std::to_string(type);
                        line += " unlocked"; for (const auto type : lists.unlocked) line += " " + std::to_string(type);
                    }
                    for (const auto& at : found->fleets()) {
                        line += " fleet " + std::to_string(at.id) + " at " + std::to_string(at.orbit) + " with";
                        for (const auto& member : at.members) line += " " + std::to_string(member.id);
                    }
                    const auto credits = take(batch.query("galactic.credits", {player}));
                    const auto* amount = credits.empty() ? nullptr : std::get_if<eawr::script::numeric::LuaNumber>(&credits.front().data);
                    line += " credits " + (amount ? std::to_string(take(eawr::script::numeric::to_fixed(*amount)).raw()) : "none");
                    for (const auto id : {10U, 12U, 23U}) {
                        const auto place = take(batch.query("galactic.story_object_planet", {fleet(id)}));
                        const auto* at = place.size() == 2 ? std::get_if<auth::Handle>(&place[1].data) : nullptr;
                        line += " object " + std::to_string(id) + " at " + (at ? std::to_string(at->id) : "none");
                    }
                    const auto& own = found->player_economy()->players.front();
                    const auto level = take(batch.query("galactic.tech_level", {player}));
                    const auto* set = level.empty() ? nullptr : std::get_if<eawr::script::numeric::LuaNumber>(&level.front().data);
                    levels += (set ? std::to_string(static_cast<int>(*set)) : "-") + std::to_string(own.maximum_tech) + " ";
                    reads.push_back(std::move(line));
                };
                std::string raised;
                std::vector<std::vector<eawr::sim::EntityId>> landings;
                const auto commit = [&] {
                    const gc::GalacticSession::NativeAuthorScope author(world, world.last_script_service());
                    for (const char call : raised) {
                        if (replaying) { campaign::pass_repeated_script_technology(world, {"SET_TECH_LEVEL", 1, call == 'P' ? "GAMMA" : "ALPHA", call == 'D' ? std::to_string(past) : "1"}); continue; }
                        world.take_reserved_journal_entry();
                        gc::GalacticSession::TechnologyWrite write; write.player = 1; write.maximum = Maximum::raise_to_target;
                        write.target = call == 'D' ? world.snapshot()->player_economy()->players.front().maximum_tech : 1; // as the reward provider holds it
                        if (call != 'P') require(world.set_technology(write));
                    }
                    for (const auto& transports : landings) {
                        if (replaying) campaign::pass_repeated_invasion(world, 2, transports);
                        else require(campaign::land_scripted_invasion(world, 1, 2, transports));
                    }
                    raised.clear(); landings.clear();
                    world.drop_reserved_journal_entries();
                };
                for (const auto& service : row.services) {
                    if (service == "M") {
                        const gc::GalacticSession::NativeAuthorScope author(world, {gc::NativeWriter::story, 0});
                        gc::story::Triggered record; record.reward_type = "MOVE_FLEET";
                        record.reward_params[0] = {"B"}; record.reward_params[1] = {"B"}; record.reward_params[2] = {"FILTER_FRIENDLY_ONLY"};
                        if (replaying) campaign::pass_repeated_fleet_reward(world, record, {{1, "A"}, {2, "B"}, {3, "C"}});
                        else expect(take(world.admit_native_fleet(1, gc::MergeFleets{12, 10})).admitted, where + "the reward merges the fleets");
                        continue;
                    }
                    if (service == "V") {
                        if (replaying) continue;
                        const gc::GalacticSession::NativeAuthorScope author(world, {gc::NativeWriter::story, 0});
                        expect(take(world.reveal_planet(3, true)), where + "the reward reveals planet 3");
                        // Operation 6: the player, the planet, 0 for a reveal, and the flag.
                        require(world.append_native_effect(gc::NativeEffectKind::story_reward, {6, 1, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 1}));
                        continue;
                    }
                    auto batch = take(host->capture());
                    for (const char call : service) {
                        if (call == 'R') { read(*batch); continue; }
                        if (call == 'B') {
                            const auto block = take(batch->apply("galactic.story_move", {fleet(10), fleet(3)}));
                            const auto* handle = block.empty() ? nullptr : std::get_if<auth::Handle>(&block.front().data);
                            expect(handle && handle->aux == 0, where + "a block without a path ends at once");
                            reads.push_back("a block with " + std::to_string(block.size()) + " values");
                            continue;
                        }
                        const auto answer = call == 'I' ? batch->apply("galactic.story_invade", {fleet(10)})
                            : call == 'G' ? batch->apply("galactic.give_money", {player, auth::Value::number(eawr::script::numeric::LuaNumber(5))})
                            : batch->apply(campaign::verb_keep_journal_entry, {auth::Value::text("SET_TECH_LEVEL"), player,
                                  auth::Value::text(call == 'P' ? "GAMMA" : "ALPHA"), auth::Value::text(std::to_string(call == 'D' ? past : 1))});
                        answers += answer ? '+' : '-';
                        if (!answer || call == 'G') continue;
                        if (call != 'I') { raised += call; continue; }
                        const auto* list = answer.value().size() == 2 ? std::get_if<std::vector<auth::Value>>(&answer.value()[1].data) : nullptr;
                        std::vector<eawr::sim::EntityId> transports;
                        if (list) for (const auto& unit : *list) transports.push_back(std::get<auth::Handle>(unit.data).id);
                        expect(transports.size() == (row.fleets ? 3U : 2U), where + "the landing takes every transport of the fleet");
                        landings.push_back(std::move(transports));
                    }
                    require(host->publish(std::move(batch)));
                    if (!row.together) commit();
                }
                commit();
                expect(answers == row.answers, where + "answers " + answers);
                expect(levels == row.levels, where + "reads the levels " + levels);
                expect(!replaying || world.native_effects().size() == tape->native_effects.size(), where + "no call writes a second entry");
                if (replaying) for (const auto& effect : world.native_effects())
                    expect(effect.sequence <= world.repeated_order() || world.repeated_entry_passed(effect.sequence) || revealing(effect) || row.room != 1000 || answers.back() != '+',
                        where + "the calls and the commit pass every entry of the live game");
                if (!replaying) tape = world.record();
                if (!marked) tape->native_authors.clear();
                world.mark_repeated_step(false);
                const auto bytes = world.canonical_state_bytes();
                if (reference.empty()) { reference = reads; state = bytes; }
                std::string differs;
                for (std::size_t at = 0; at < std::min(reads.size(), reference.size()); ++at)
                    if (reads[at] != reference[at] && differs.empty()) differs = ": \"" + reads[at] + "\" instead of \"" + reference[at] + "\"";
                expect(reads == reference, where + "every read answers as in the live game on one worker" + differs);
                expect(bytes == state, where + "the galaxy of the live game on one worker");
            }
        }
}
// WGA-99: the answer of a free creation names for each requested type the objects made. Type 1 makes a structure, type 2 nothing, and
// type 3 raises a base, which hands back no object.
void free_creation_rows() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    namespace ga = foc::galactic_ai;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    ga::NativeActions actions(world, {}, {}, {});
    const auto host = actions.immediate_host([](const auto& request, const auto& view, auto first) {
        gc::GalacticSession::NativeForcePlacement result;
        result.next_id = first; result.special_control = view.presence.special_control;
        if (request.type == 3) { result.starbase = gc::ControlBase{1, 2}; result.starbase_type = 3; }
        if (request.type == 1) {
            result.next_id = first + 1;
            result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
            gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
            actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
            result.originals.push_back(actor);
        }
        return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
    }, 8);
    const auto type = [](std::uint64_t id) { return auth::Value{auth::Handle{foc::handle_type, id}}; };
    const auto pending = take(host->capture());
    const auto call = [&] {
        return take(pending->apply("galactic.magic_force", {auth::Value{auth::Handle{foc::handle_player, 1}},
            auth::Value{auth::Handle{foc::handle_game_object, 2}}, auth::Value{auth::ValueList{type(2), type(1), type(3)}},
            auth::Value{auth::Handle{foc::ai::handle_taskforce, 9}}}));
    };
    const auto text = [](const auto& self, const auth::Value& value) -> std::string {
        if (const auto* list = std::get_if<auth::ValueList>(&value.data)) {
            std::string out = "[";
            for (const auto& row : *list) out += self(self, row) + " ";
            return out + "]";
        }
        const auto* handle = std::get_if<auth::Handle>(&value.data);
        return handle ? (handle->kind == foc::handle_type ? "type" : "object") + std::to_string(handle->id) : "?";
    };
    const auto object = "object" + std::to_string(world.next_entity_id()) + " ";
    const auto expected = "[[" + object + "] [[type2 ] [type1 " + object + "] [type3 ] ] ]";
    expect(text(text, auth::Value{call()}) == expected, "WGA-99 each requested type names its objects, and a base has none");
    expect(text(text, auth::Value{call()}) == expected, "the same TaskForce gets the same answer again in one script turn");
}
// WGA-63/99: a magic plan never makes a second living named hero for a player. The selection has chosen before; here the creation asks
// again. In one script turn player 2 makes its own hero, a plan of player 1 asks for the type three times and a second plan of player 1
// twice; the next turn asks once more, also after a save and load. The same type without the hero mark is made every time, and
// Spawn_Unit always makes it. Type 3 is a ship in a fleet of its own; nobody has one at the start.
void free_creation_makes_one_named_hero() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    namespace ga = foc::galactic_ai;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const auto place = [](const ga::ActionRequest& request, eawr::sim::EntityId first, const std::vector<Fixed>& special) {
        Placement result; result.next_id = first + 2; result.special_control = special;
        result.fleets.push_back({first, request.player, 2, {{first + 1, request.type}}});
        for (unsigned i = 0; i < 2; ++i) {
            gc::CensusObject actor; actor.id = first + i; actor.original_type = actor.current_type = i ? request.type : 1;
            actor.owner = request.player; actor.planet = 2; actor.container = i ? first : 2;
            actor.combat_role = i ? gc::ActorCombatRole::ordinary : gc::ActorCombatRole::fleet;
            result.originals.push_back(actor);
        }
        return eawr::core::Result<Placement>::success(std::move(result));
    };
    const auto handle = [](std::uint32_t kind, std::uint64_t id) { return auth::Value{auth::Handle{kind, id}}; };
    const auto living = [](const gc::GalacticSession& world, gc::PlayerId player) {
        const auto snapshot = world.snapshot(); const auto rows = snapshot->actor_records();
        return std::count_if(rows.begin(), rows.end(), [&](const auto& row) {
            return row.owner == player && row.original_type == 3 && !row.dead && !row.delete_pending; });
    };
    struct Call { gc::PlayerId player{}; std::uint64_t taskforce{}; std::size_t count{}; }; // no TaskForce: Spawn_Unit
    for (const bool named : {false, true}) {
        std::vector<std::uint8_t> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) for (const bool reload : {false, true}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto config = native_force_fixture(); config.census->types[2].named_hero = named;
            auto world = take(gc::GalacticSession::create(config));
            // One script turn: every call has the state that the plan before it left. The answer counts the objects of each requested type.
            const auto turn = [&](const std::vector<Call>& calls) {
                ga::NativeActions actions(world, {}, {}, {}, {}, &executor);
                const auto host = actions.immediate_host([&](const auto& request, const auto& view, auto first) {
                    return place(request, first, view.presence.special_control);
                }, 32);
                auto state = take(host->capture());
                std::string made;
                for (const auto& call : calls) {
                    state = state->clone();
                    if (!call.taskforce) {
                        made += "spawn" + std::to_string(take(state->apply("galactic.spawn_unit", {handle(foc::handle_player, call.player),
                            handle(foc::handle_game_object, 2), handle(foc::handle_type, 3)})).size()) + ";";
                        continue;
                    }
                    const auto answer = take(state->apply("galactic.magic_force", {handle(foc::handle_player, call.player),
                        handle(foc::handle_game_object, 2), auth::Value{auth::ValueList(call.count, handle(foc::handle_type, 3))},
                        handle(foc::ai::handle_taskforce, call.taskforce)}));
                    for (const auto& row : std::get<auth::ValueList>(answer.at(1).data))
                        made += std::to_string(std::get<auth::ValueList>(row.data).size() - 1);
                    made += ";";
                }
                require(host->publish(std::move(state)));
                return made;
            };
            expect(turn({{2, 8, 1}, {1, 9, 3}, {1, 10, 2}}) == (named ? "1;100;00;" : "1;111;11;"),
                "WGA-63 two plans in one turn make a named hero once, and an ordinary type every time");
            expect(living(world, 1) == (named ? 1 : 5) && living(world, 2) == 1, "WGA-63 each player has its own hero once");
            if (reload) {
                const auto saved = take(world.save_checkpoint_state());
                auto restored = take(gc::GalacticSession::from_replay(world.record()));
                require(restored.load_checkpoint_state(saved));
                world = std::move(restored);
            }
            expect(turn({{1, 11, 1}}) == (named ? "0;" : "1;") && living(world, 1) == (named ? 1 : 6),
                "WGA-63 a later plan makes nothing for a hero who is there, also after a save and load");
            const auto bytes = world.canonical_state_bytes();
            auto replay = take(gc::GalacticSession::from_replay(world.record()));
            ga::NativeActions::bind_economic_replay_owners(replay, [&](const auto& request, const auto& snapshot, auto first) {
                return place(request, first, snapshot.control()->planets[1].special_control);
            });
            require(replay.replay_native_barrier(executor));
            expect(replay.canonical_state_bytes() == bytes, "WGA-63 the replay has the same heroes");
            if (reference.empty()) reference = bytes;
            expect(bytes == reference, "WGA-63 the same heroes on 1/2/4/8 workers, with and without a save and load");
            expect(turn({{1, 0, 1}}) == "spawn1;" && living(world, 1) == (named ? 2 : 7), "RGC-178 Spawn_Unit makes the hero again");
        }
    }
}
void wide_galactic_lua_handles() {
    namespace auth = eawr::script::authoritative;
    namespace foc = eawr::script::foc;
    namespace ga = foc::galactic_ai;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    constexpr auto high = (std::uint64_t{1} << 60) + 123;
    auto world = take(gc::GalacticSession::create(native_force_fixture()));
    require(world.reserve_native_identity_frontier(world.next_entity_id(), high));
    ga::NativeActions actions(world, {}, {}, {});
    const auto host = actions.immediate_host([](const auto&, const auto& view, auto first) {
        gc::GalacticSession::NativeForcePlacement result;
        result.next_id = first + 1; result.special_control = view.presence.special_control;
        result.structures.push_back({first, 1, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
        gc::CensusObject actor; actor.id = first; actor.original_type = actor.current_type = 1;
        actor.owner = 1; actor.planet = actor.container = 2; actor.combat_role = gc::ActorCombatRole::ordinary;
        result.originals.push_back(actor);
        return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(result));
    }, 8);
    auto pending = take(host->capture());
    const auto values = take(pending->apply("galactic.magic_force", {
        auth::Value{auth::Handle{foc::handle_player, 1}}, auth::Value{auth::Handle{foc::handle_game_object, 2}},
        auth::Value{auth::ValueList{auth::Value{auth::Handle{foc::handle_type, 1}}}}}));
    const auto actor = std::get<auth::Handle>(std::get<auth::ValueList>(values.at(0).data).at(0).data);
    expect(actor == auth::Handle{foc::handle_game_object, high}, "GC magic preserves identities above binary64 integer precision");
    require(host->publish(std::move(pending)));
    expect(take(world.snapshot()->current_type(high)) == 1 && world.next_entity_id() == high + 1,
        "wide GC handle retains its exact published world actor");
    auth::ModuleManifest manifest;
    require(manifest.add("Wide.lua", "Saved = Wide() Alias = Saved Values = {Saved} function Check() assert(Saved == Alias and Saved == Values[1]) end"));
    auth::SessionConfig config; config.tick_duration = {1, 30};
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
    require(scripts.register_binding("Wide", [actor](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{actor}});
    }));
    require(scripts.create_instance(1, "Wide.lua"));
    const auto saved = take(scripts.save()); require(scripts.load(saved));
    const auto restored = take(scripts.read_global(1, "Saved"));
    expect(restored && std::get<auth::Handle>(restored->data) == actor && take(scripts.save()) == saved,
        "wide GC Lua handles round-trip through canonical save bytes without truncation");
    auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0};
    event.target = 1; event.kind = auth::ScriptEvent::Kind::call; event.name = "Check";
    require(scripts.submit_event(std::move(event)));
    expect(take(scripts.service(eawr::sim::InlineExecutor{})).diagnostics.empty(),
        "wide GC Lua handle aliases preserve identity after save/restore");
}
void independent_native_barrier() {
    using Shadow = gc::GalacticSession::NativeActionShadow;
    namespace ga = eawr::script::foc::galactic_ai;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    const std::array players{gc::PlayerId{1}, gc::PlayerId{2}};
    const auto run = [&](const eawr::sim::PartitionExecutor& executor) {
        auto world = take(gc::GalacticSession::create(native_control_fixture()));
        auto barrier = take(world.begin_native_barrier(players, 64));
        const auto prelude = take(world.add_credits(1, f(5), f(1)));
        require(world.append_native_effect(gc::NativeEffectKind::cash, ga::economic_replay::cash(1, f(5), f(1), prelude)));
        std::array<std::vector<Shadow::IntentRecord>, 2> intents;
        require(barrier->begin_independent_players(executor, [&](auto player, auto intent) {
            intents.at(player - 1).push_back(std::move(intent));
        }));
        expect(!barrier->select_player(1) && !barrier->begin_tail() && !barrier->commit(),
            "independent decisions require scoped selection and canonical join before the global tail");
        expect(!barrier->player_scope(0), "only prepared native owners can enter a player scope");
        const auto first = world.next_entity_id();
        require(executor.execute_phase("test-native-player-decisions", eawr::sim::tick_partition_count, [&](std::size_t partition) {
            const auto range = eawr::sim::partition_range(partition, players.size());
            for (auto index = range.begin; index < range.end; ++index) {
                auto scope = take(barrier->player_scope(players[index]));
                const auto before = world.snapshot()->player_economy()->players[0].credits;
                if (before != f(105)) throw std::runtime_error("native sibling read inherited another player's cash or lost the prelude");
                static_cast<void>(take(world.add_credits(1, f(static_cast<int>((index + 1) * 10)), f(1))));
                const auto fleet = index ? 11U : 10U, actor = index ? 22U : 20U, planet = index ? 3U : 2U;
                if (!take(world.admit_native_fleet(players[index], gc::RemoveFleetMembers{fleet, {actor}}, false)).admitted)
                    throw std::runtime_error("native independent member removal refused");
                const auto created = take(world.admit_native_fleet(players[index], gc::CreateFleet{planet, {actor}, 0}, false));
                if (!created.admitted || created.object != first + index * gc::galactic_max_objects)
                    throw std::runtime_error("native independent scope lost its reserved entity block");
            }
        }));
        {
            auto first_scope = take(barrier->player_scope(1));
            expect(world.snapshot()->player_economy()->players[0].credits == f(115), "first native scope retains its own writes after worker join");
            {
                auto second_scope = take(barrier->player_scope(2));
                expect(world.snapshot()->player_economy()->players[0].credits == f(125), "second native scope retains only its frozen-root writes");
            }
            expect(world.snapshot()->player_economy()->players[0].credits == f(115), "nested native scopes restore the preceding physical player context");
        }
        expect(world.snapshot()->player_economy()->players[0].credits == f(105), "the canonical native root remains frozen until ordered reconciliation");
        unsigned commits{};
        require(barrier->finish_independent_players([&]() -> eawr::core::Result<void> {
            ++commits;
            for (const auto& stream : intents) {
                std::optional<gc::NativeEffect> fleet_effect;
                for (const auto& intent : stream) {
                    if (fleet_effect && !std::holds_alternative<Shadow::JournalRequest>(intent.request))
                        throw std::runtime_error("native fleet intent lost its following derived journal row");
                    if (const auto* cash = std::get_if<Shadow::CashRequest>(&intent.request)) {
                        const auto actual = take(world.readmit_native_cash(intent));
                        require(world.append_native_effect(gc::NativeEffectKind::cash,
                            ga::economic_replay::cash(cash->player, cash->delta, cash->multiplier, actual)));
                    } else if (std::holds_alternative<Shadow::FleetRequest>(intent.request)) {
                        const auto before_effects = world.record().native_effects.size();
                        const auto actual = take(world.readmit_native_fleet(intent));
                        if (!actual.admitted) return eawr::core::Result<void>::failure(eawr::core::Diagnostic{});
                        if (world.record().native_effects.size() <= before_effects)
                            throw std::runtime_error("native fleet admission omitted its actual journal row");
                        fleet_effect = world.record().native_effects.back();
                    } else if (const auto* journal = std::get_if<Shadow::JournalRequest>(&intent.request)) {
                        // Readmission already journals the actual receipt. This fixture's
                        // disjoint actions must match their derived private receipt;
                        // appending it again would replay each fleet command twice.
                        if (!fleet_effect || journal->kind != gc::NativeEffectKind::fleet
                            || journal->kind != fleet_effect->kind || journal->phase != fleet_effect->phase
                            || journal->payload != fleet_effect->payload)
                            throw std::runtime_error("native derived fleet journal differs from its actual admission");
                        fleet_effect.reset();
                    } else {
                        throw std::runtime_error("unexpected intent in independent native barrier fixture");
                    }
                }
                if (fleet_effect) throw std::runtime_error("native fleet stream ended before its derived journal row");
            }
            return eawr::core::Result<void>::success();
        }));
        expect(!barrier->player_scope(1) && !barrier->finish_independent_players([&] { ++commits; return eawr::core::Result<void>::success(); })
            && commits == 1, "closed player contexts and the canonical journal cannot run twice");
        expect(world.snapshot()->player_economy()->players[0].credits == f(135), "the fresh global tail sees every actual same-tick admission");
        const auto tail = take(world.add_credits(1, f(7), f(1)));
        require(world.append_native_effect(gc::NativeEffectKind::cash, ga::economic_replay::cash(1, f(7), f(1), tail)));
        require(barrier->commit());
        expect(world.snapshot()->player_economy()->players[0].credits == f(142), "global tail writes publish after the joined players");
        auto replay = take(gc::GalacticSession::from_replay(world.record())); ga::NativeActions::bind_economic_replay_owners(replay);
        require(replay.replay_native_barrier(executor));
        expect(replay.canonical_state_bytes() == world.canonical_state_bytes(), "independent native contexts reconstruct their actual journal and burnt ID gaps");
        return world.canonical_state_bytes();
    };
    const eawr::sim::InlineExecutor serial;
    const auto expected = run(serial);
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(run(executor) == expected, "independent native contexts agree across worker counts");
    }
    const eawr::test_support::ReverseOrderExecutor reverse(8);
    expect(run(reverse) == expected, "independent native contexts agree in reverse partition order");
}
void native_production_reconciliation() {
    using Shadow = gc::GalacticSession::NativeActionShadow;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    auto config = native_control_fixture();
    config.production->players[0].human = false; config.production->players[0].pay_as_you_go = true;
    config.seats[0].kind = gc::SeatKind::ai; config.seats[0].human_side_id = 0;
    // WGEP-27/28: the queue-length limit applies to human builders only, so this AI seat's refusal comes from the offer's
    // own authored current-build limit (a gate native production still honours), not from maximum_human_queue. The fixture
    // already holds one live type-1 object of this seat, so a limit of 2 admits one queued build and refuses the next.
    gc::ProductionOffer offer; offer.type = 1; offer.domain = gc::ProductionDomain::space; offer.current_limit = 2;
    offer.population = f(1);
    offer.price = f(4); offer.seconds = f(10); offer.affiliated = true; offer.direct_build_allowed = true;
    config.production->planets[1].offers = {offer};
    const gc::GalacticSession::NativeProductionRequest request{1, 2, 1, f(4)};
    const eawr::sim::InlineExecutor executor;
    const auto no_mark = [](const auto&) { return eawr::core::Result<gc::GalacticSession::NativeProductionPayment>::success({}); };
    const auto capture = [&](gc::GalacticSession& world) {
        std::vector<Shadow::IntentRecord> intents;
        auto root = take(world.begin_native_actions(1, 32));
        auto own = take(root.fork_player(1, root.next_entity_id() + gc::galactic_max_objects, 32, {},
            [&](auto, auto intent) { intents.push_back(std::move(intent)); }));
        static_cast<void>(take(own.admit_production(request, executor, no_mark)));
        return intents;
    };
    auto accepted = take(gc::GalacticSession::create(config)); auto oracle = take(gc::GalacticSession::create(config));
    unsigned marks{};
    accepted.set_native_production_handler([&](const auto& notice) {
        ++marks; expect(notice.kind == gc::GalacticSession::NativeProductionNotice::Kind::marked && notice.amount == f(4),
            "canonical admission marks the actual resolved request once"); return no_mark(notice);
    });
    oracle.set_native_production_handler(no_mark);
    const auto intents = capture(accepted); expect(intents.size() == 1, "private production emits its typed request");
    if (intents.size() != 1) return;
    unsigned preflights{};
    const auto actual = take(accepted.readmit_native_production(intents.front(), executor, [&](const auto& notice) {
        ++preflights;
        expect(notice.build == intents.front().first_id && notice.amount == f(4) && notice.price == f(4),
            "pure funding preflight receives the actual reserved mark notice");
        return eawr::core::Result<bool>::success(true);
    }));
    require(oracle.reserve_native_identity_frontier(oracle.next_entity_id(), intents.front().first_id));
    const auto direct = take(oracle.admit_native_production(request, executor));
    expect(actual.admission == gc::ProductionAdmission::allowed && actual.build == direct.build && actual.price == direct.price
        && preflights == 1 && marks == 1 && accepted.canonical_state_bytes() == oracle.canonical_state_bytes() && accepted.record() == oracle.record(),
        "canonical production preserves its reserved build and invokes the real ledger owner only once");
    // #9790: the readmit commits the probe's decision. Verification mode decides again on the live world and refuses any difference;
    // it must admit the same build and leave the same world as the plain readmit.
    auto verified = take(gc::GalacticSession::create(config)); verified.set_hash_verification(true);
    unsigned verified_marks{}; verified.set_native_production_handler([&](const auto& notice) { ++verified_marks; return no_mark(notice); });
    const auto verified_intents = capture(verified);
    const auto verified_actual = take(verified.readmit_native_production(verified_intents.front(), executor, [](const auto&) {
        return eawr::core::Result<bool>::success(true);
    }));
    expect(verified_actual.admission == actual.admission && verified_actual.build == actual.build && verified_actual.price == actual.price
        && verified_marks == 1 && verified.canonical_state_bytes() == accepted.canonical_state_bytes() && verified.record() == accepted.record(),
        "a verified readmit of the probed production admits the same build and leaves the same world");
    const auto before = accepted.canonical_state_bytes();
    expect(!accepted.readmit_native_production(intents.front(), executor) && accepted.canonical_state_bytes() == before && marks == 1,
        "consumed production allocation cannot replay or duplicate its mark");

    auto conflicted = take(gc::GalacticSession::create(config)); conflicted.set_native_production_handler(no_mark);
    const auto frozen = capture(conflicted);
    const auto earlier = take(conflicted.admit_native_production(request, executor));
    expect(earlier.admission == gc::ProductionAdmission::allowed, "earlier canonical production fills the queue");
    unsigned late_marks{}; conflicted.set_native_production_handler([&](const auto& notice) { ++late_marks; return no_mark(notice); });
    const auto effects = conflicted.record().native_effects.size();
    const auto refused = take(conflicted.readmit_native_production(frozen.front(), executor));
    expect(refused.admission == gc::ProductionAdmission::current_limit && !refused.build && late_marks == 0
        && conflicted.next_entity_id() == frozen.front().next_id && conflicted.record().native_effects.size() == effects + 1
        && conflicted.record().native_effects.back().kind == gc::NativeEffectKind::identity_reservation,
        "late production refusal burns the provisional build without a speculative mark or build effect");
    const auto private_refusal = capture(conflicted);
    require(conflicted.finish_native_production_task(earlier.build, false, f(1)));
    const auto no_retry = take(conflicted.readmit_native_production(private_refusal.front(), executor));
    expect(no_retry.admission == gc::ProductionAdmission::current_limit && !no_retry.build && late_marks == 0,
        "a private production refusal is retained after an earlier canonical finish frees capacity");
    auto unfunded = take(gc::GalacticSession::create(config)); const auto unfunded_intents = capture(unfunded);
    unsigned unfunded_marks{};
    unfunded.set_native_production_handler([&](const auto& notice) { ++unfunded_marks; return no_mark(notice); });
    const auto no_goal = take(unfunded.readmit_native_production(unfunded_intents.front(), executor, [](const auto&) {
        return eawr::core::Result<bool>::success(false);
    }));
    expect(no_goal.admission == gc::ProductionAdmission::credits && !no_goal.build && !unfunded_marks
        && unfunded.next_entity_id() == unfunded_intents.front().next_id && unfunded.record().native_effects.size() == 1
        && unfunded.record().native_effects.front().kind == gc::NativeEffectKind::identity_reservation,
        "a goal lost at canonical funding preflight retains failure and burns its build without applying a mark");
    auto broken = take(gc::GalacticSession::create(config)); const auto broken_intents = capture(broken);
    broken.set_native_production_handler(no_mark); const auto stable = broken.canonical_state_bytes();
    const auto bad_ledger = broken.readmit_native_production(broken_intents.front(), executor, [](const auto&) {
        eawr::core::Diagnostic error; error.code = "test.funding"; error.message = "malformed ledger";
        return eawr::core::Result<bool>::failure(std::move(error));
    });
    expect(!bad_ledger && bad_ledger.error().code == "test.funding" && broken.canonical_state_bytes() == stable,
        "malformed canonical funding remains an error without consuming identities or marking spending");
}
void native_finish_orbit_reconciliation() {
    using Shadow = gc::GalacticSession::NativeActionShadow;
    const auto take = [](auto result) {
        if (!result) throw std::runtime_error(result.error().message);
        return std::move(result).value();
    };
    const auto require = [](auto result) { if (!result) throw std::runtime_error(result.error().message); };
    auto world = take(gc::GalacticSession::create(native_control_fixture()));
    auto oracle = take(gc::GalacticSession::create(native_control_fixture()));
    std::vector<Shadow::IntentRecord> intents;
    auto root = take(world.begin_native_actions(1, 32));
    auto own = take(root.fork_player(1, root.next_entity_id(), 32, {},
        [&](auto, auto intent) { intents.push_back(std::move(intent)); }));
    require(own.recheck_orbit(1, 10));
    expect(intents.size() == 1, "private orbit recheck emits its non-allocating typed intent");
    if (intents.size() != 1) return;
    expect(take(world.readmit_native_orbit_recheck(intents.front())), "live owned orbit recheck admits");
    require(oracle.recheck_native_orbit(1, 10));
    expect(world.canonical_state_bytes() == oracle.canonical_state_bytes() && world.record() == oracle.record(),
        "orbit recheck uses canonical world effects and journal");
    const auto replacement = take(world.launch_native_transport(1, 51, 0)).object;
    expect(take(world.admit_native_fleet(1, gc::MergeFleets{10, replacement}, false)).admitted,
        "earlier canonical merge consumes the frozen orbit parent");
    auto before = world.canonical_state_bytes(); auto effects = world.record().native_effects.size();
    expect(!take(world.readmit_native_orbit_recheck(intents.front())) && world.canonical_state_bytes() == before
        && world.record().native_effects.size() == effects, "missing speculative orbit parent refuses without callbacks or journal");
    auto malformed = intents.front(); ++malformed.next_id;
    expect(!world.readmit_native_orbit_recheck(malformed) && world.canonical_state_bytes() == before,
        "allocating orbit intent is rejected before mutation");

    auto config = native_control_fixture();
    config.production->players[0].human = false; config.production->players[0].pay_as_you_go = true;
    config.seats[0].kind = gc::SeatKind::ai; config.seats[0].human_side_id = 0;
    gc::ProductionOffer offer; offer.type = 1; offer.domain = gc::ProductionDomain::space;
    offer.population = f(1);
    offer.price = f(4); offer.seconds = f(10); offer.affiliated = true; offer.direct_build_allowed = true;
    config.production->planets[1].offers = {offer};
    auto production = take(gc::GalacticSession::create(config));
    production.set_native_production_handler([](const auto&) {
        return eawr::core::Result<gc::GalacticSession::NativeProductionPayment>::success({true, 1, {}});
    });
    const eawr::sim::InlineExecutor executor;
    const auto build = take(production.admit_native_production({1, 2, 1, f(4)}, executor));
    expect(build.admission == gc::ProductionAdmission::allowed && build.build, "finish fixture admits a real canonical build");
    if (!build.build) return;
    unsigned outcomes{}, refunds{};
    production.set_native_production_outcome_handler([&](const auto& notice) {
        ++outcomes; expect(notice.build == build.build && !notice.completed, "actual finish delivers its ordinary failed-build outcome");
    });
    production.set_credit_notification_handler([&](const auto&) {
        ++refunds; return eawr::core::Result<void>::success();
    });
    Shadow::IntentRecord finish{Shadow::FinishRequest{build.build, false, f(1)},
        production.next_entity_id(), production.next_entity_id(), production.next_native_invasion_id(), production.next_native_invasion_id()};
    expect(take(production.readmit_native_finish(finish)) && outcomes == 1 && refunds == 1,
        "actual finish uses the normal cancellation/refund callbacks exactly once");
    before = production.canonical_state_bytes(); effects = production.record().native_effects.size();
    expect(!take(production.readmit_native_finish(finish)) && outcomes == 1 && refunds == 1
        && production.canonical_state_bytes() == before && production.record().native_effects.size() == effects,
        "a missing provisional build retains failure without refunding or journaling a fake finish");
    malformed = finish; ++malformed.next_invasion;
    expect(!production.readmit_native_finish(malformed) && production.canonical_state_bytes() == before,
        "allocating finish intent is rejected before mutation");
}
void surface_roster_paths() {
    using Roster = std::vector<std::pair<eawr::sim::EntityId, gc::PlayerId>>;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto build = [&](const auto& edit) {
            auto s = setup();
            s.fleets[0].orbit = 2; s.fleets[0].members = {{20, 1}, {21, 2}, {31, 2}};
            s.planets[1].owner = 1;
            s.control->planets[1].ground_base = {};
            edit(s);
            gc::ObserverSetup o; o.human_observers = {1}; o.solo_reference_human = 1; o.reveal_delay_seconds = f(1); o.automatic_reveal_range = f(1);
            o.players = {{1, false, false, 0, 0, {}}, {2, false, false, 0, 0, {}}, {3, false, false, 0, 0, {}}};
            for (std::size_t i = 0; i < s.planets.size(); ++i) {
                const auto& p = s.planets[i];
                o.planets.push_back({p.id, p.owner, p.owner, 0, 0, 0, 0, false, false, false, false, {}});
                o.planets.back().current_owner = o.planets.back().current_controller = p.owner;
                for (const auto& force : s.control->planets[i].landed)
                    o.planets.back().landed_transports.push_back({force.id, force.owner, false, false});
            }
            o.types = {{1, false, false, false}, {2, false, false, false}, {3, false, false, false}};
            for (const auto& player : s.players) for (const auto& p : s.planets) o.records.push_back({player.player_id, p.id, false, 0, 0, 0, {}});
            s.observer = std::move(o);
            auto created = gc::GalacticSession::create(s);
            if (!created) throw std::runtime_error(created.error().message);
            return std::move(created).value();
        };
        const auto roster = [](const auto& snapshot) {
            Roster ids;
            for (const auto& row : snapshot->observer()->planets) if (row.planet == 2)
                for (const auto& t : row.landed_transports) ids.emplace_back(t.id, t.owner);
            return ids;
        };
        const auto surface = [](const auto& snapshot) {
            Roster ids;
            for (const auto& force : snapshot->control()->planets[1].landed) ids.emplace_back(force.id, force.owner);
            return ids;
        };
        // The observer roster must equal the control surface list, in order, after every path.
        const auto check = [&](gc::GalacticSession& world, const Roster& want, const char* what) {
            const auto snapshot = world.snapshot();
            const bool same = roster(snapshot) == want && surface(snapshot) == want;
            if (!same) {
                std::cerr << "roster/surface for: " << what << " roster=";
                for (const auto& [id, owner] : roster(snapshot)) std::cerr << id << ':' << owner << ' ';
                std::cerr << "surface=";
                for (const auto& [id, owner] : surface(snapshot)) std::cerr << id << ':' << owner << ' ';
                std::cerr << '\n';
            }
            expect(same, what);
        };
        const auto fleet_of = [](gc::GalacticSession& world, eawr::sim::EntityId member) {
            for (const auto& fleet : world.snapshot()->fleets())
                for (const auto& row : fleet.members) if (row.id == member) return fleet.id;
            throw std::runtime_error("launched transport has no fleet");
        };
        const auto launched = [](const auto& receipt, const char* what) {
            if (!receipt.admitted) std::cerr << what << " reason=" << static_cast<int>(receipt.reason) << '\n';
            return receipt.admitted;
        };
        {   // WGS-187: the command retains a mixed allied prefix before appending.
            auto world = build([](auto& s) {
                s.control->planets[1].landed = {{50, 2, 2}, {51, 2, 1}, {52, 2, 3}};
                for (auto& relation : s.control->relations)
                    if (relation.player == 1 && relation.other == 2) relation.allied = true;
            });
            world.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}}).value();
            (void)world.step(executor).value();
            check(world, {{50, 2}, {51, 1}, {52, 3}, {21, 1}, {31, 1}},
                "WGS-187 seat landing preserves mixed allied owners and appends in command order");
            hashes.push_back(world.state_sha256());
        }
        {   // WGS-187: TaskForce-style fleet landing visits members backwards.
            auto world = build([](auto& s) {
                s.control->planets[1].landed = {{50, 2, 2}, {51, 2, 1}, {52, 2, 3}};
                for (auto& relation : s.control->relations)
                    if (relation.player == 1 && relation.other == 2) relation.allied = true;
            });
            expect(world.land_native_transports(1, 10).value().admitted, "mixed-owner native fleet landing is admitted");
            check(world, {{50, 2}, {51, 1}, {52, 3}, {31, 1}, {21, 1}},
                "WGS-187 native fleet landing appends without replacing a different first owner");
            hashes.push_back(world.state_sha256());
        }
        {   // land_native_transports -> launch -> land_native_transport
            auto world = build([](auto& s) { s.control->planets[1].ground_base = {1, 1}; });
            check(world, {}, "no surface roster before native landing");
            expect(world.land_native_transports(1, 10).value().admitted, "native fleet landing is admitted");
            check(world, {{31, 1}, {21, 1}}, "native fleet landing publishes in landing order");
            expect(launched(world.launch_native_transport(1, 31, 10).value(), "launch back"), "launch back into the fleet is admitted");
            check(world, {{21, 1}}, "launch un-publishes the launched transport");
            hashes.push_back(world.state_sha256());
        }
        {   // direct fleetless landing needs the actor census; then launch back out
            auto world = build([](auto& s) {
                s.control->planets[1].ground_base = {1, 1};
                s.player_economy.emplace(); s.fiscal.emplace(); s.fiscal->credit_cap_per_planet = f(1000);
                for (const auto& player : s.players) {
                    s.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
                    s.fiscal->players.push_back({player.player_id, true, f(1)});
                }
                for (const auto& planet : s.planets) s.fiscal->planets.push_back({planet.id, f(1)});
                enable_production(s);
                s.census = gc::PopulationCensus{{{1, f(1), 0}, {2, {}, 0}, {3, f(1), 0}},
                    {{1, 100, false, {}}, {2, 100, false, {}}, {3, 100, false, {}}},
                    {{10, 1, 1, 2, 2, false, false, 1, 0, gc::ActorCombatRole::fleet},
                     {11, 1, 2, 3, 3, false, false, 1, 0, gc::ActorCombatRole::fleet},
                     {20, 1, 1, 2, 10, false, false, 1, 0, gc::ActorCombatRole::ordinary},
                     {21, 2, 1, 2, 10, false, false, 2, 0, gc::ActorCombatRole::ordinary},
                     {22, 1, 2, 3, 11, false, false, 1, 0, gc::ActorCombatRole::ordinary},
                     {31, 2, 1, 2, 10, false, false, 2, 0, gc::ActorCombatRole::ordinary},
                     {50, 2, 2, 2, 2, false, false, 2, 0, gc::ActorCombatRole::transport},
                     {51, 2, 1, 2, 2, false, false, 2, 0, gc::ActorCombatRole::transport},
                     {52, 2, 3, 2, 2, false, false, 2, 0, gc::ActorCombatRole::transport}}};
                s.control->planets[1].landed = {{50, 2, 2}, {51, 2, 1}, {52, 2, 3}};
            });
            expect(world.admit_native_fleet(1, gc::RemoveFleetMembers{10, {31}}).value().admitted, "direct removal detaches the transport");
            const auto direct = world.land_native_transport(1, 31, 2).value();
            if (!direct.linked) std::cerr << "direct landing admitted=" << direct.event.admitted
                << " reason=" << static_cast<int>(direct.event.reason) << '\n';
            expect(direct.linked, "direct landing links the detached transport");
            check(world, {{50, 2}, {51, 1}, {52, 3}, {31, 1}}, "WGS-187 direct landing retains mixed owners and appends the detached transport");
            expect(launched(world.launch_native_transport(1, 31, 10).value(), "direct relaunch"), "relaunch is admitted");
            check(world, {{50, 2}, {51, 1}, {52, 3}}, "relaunch un-publishes only the directly landed transport");
            hashes.push_back(world.state_sha256());
        }
        {   // launch -> native fleet landing again: the relanded transport joins at the tail
            auto world = build([](auto& s) { s.control->planets[1].ground_base = {1, 1}; });
            expect(world.land_native_transports(1, 10).value().admitted, "native fleet landing is admitted");
            expect(launched(world.launch_native_transport(1, 31, 10).value(), "launch for reland"), "launch into the fleet is admitted");
            check(world, {{21, 1}}, "launch un-publishes before the reland");
            expect(world.land_native_transports(1, 10).value().admitted, "native fleet reland is admitted");
            check(world, {{21, 1}, {31, 1}}, "native fleet reland publishes at the tail");
            hashes.push_back(world.state_sha256());
        }
        {   // WGS-188: undefended invasion keeps the defender, then appends invaders.
            auto world = build([](auto& s) {
                s.planets[1].owner = 2; s.fleets[0].members = {{21, 2}, {31, 2}};
                s.control->planets[1].landed = {{50, 2, 2}, {51, 2, 1}, {52, 2, 3}};
            });
            check(world, {{50, 2}, {51, 1}, {52, 3}}, "three-owner surface roster starts published");
            world.enable_native_invasions(true);
            const auto receipt = world.admit_native_invasion(1, 10).value();
            expect(receipt.admitted && receipt.queued, "invasion of a defender-held surface queues");
            expect(bool(world.dispatch_native_invasion(receipt.request, 0)), "undefended completion dispatches");
            check(world, {{50, 2}, {21, 1}, {31, 1}}, "WGS-188 undefended invasion keeps defender ownership, removes other owners and appends invaders");
            hashes.push_back(world.state_sha256());
        }
        {   // land victory: non-invaders leave, survivors arrive
            auto world = build([](auto& s) { s.planets[1].owner = 2; s.control->planets[1].landed = {{50, 2, 2}, {51, 2, 2}}; });
            check(world, {{50, 2}, {51, 2}}, "defender surface roster starts published");
            gc::ControlBattleReturn won; won.planet = 2; won.invader = 1; won.defender = 2; won.winner = 1;
            won.land = true; won.surviving_invaders = {{21, 2, 1}, {31, 2, 1}};
            expect(bool(world.apply_control_battle(won)), "land victory return applies");
            check(world, {{21, 1}, {31, 1}}, "land victory un-publishes non-invaders and publishes the survivors");
            hashes.push_back(world.state_sha256());
        }
        {   // battle return: destroyed surface forces leave the roster
            auto world = build([](auto& s) { s.planets[1].owner = 2; s.control->planets[1].landed = {{50, 2, 2}, {51, 2, 2}}; });
            gc::ControlBattleReturn lost; lost.planet = 2; lost.invader = 1; lost.defender = 2; lost.winner = 2;
            lost.land = true; lost.destroyed = {50};
            expect(bool(world.apply_control_battle(lost)), "defender-win land return applies");
            check(world, {{51, 2}}, "battle return un-publishes destroyed surface forces");
            hashes.push_back(world.state_sha256());
        }
        {   // LandFleet -> launch -> LandFleet (the #2949 interaction, executed)
            auto world = build([](auto&) {});
            expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}})), "first landing submits");
            (void)world.step(executor).value();
            check(world, {{21, 1}, {31, 1}}, "first LandFleet publishes in member order");
            expect(world.launch_native_transport(1, 21).value().admitted, "launch from the surface is admitted");
            check(world, {{31, 1}}, "launch erases the roster row");
            const auto fleet = fleet_of(world, 21);
            expect(bool(world.submit({{world.completed_tick(), gc::SeatId{1}, 2}, gc::LandFleet{fleet, 2}})), "second landing submits");
            (void)world.step(executor).value();
            check(world, {{31, 1}, {21, 1}}, "land-launch-land leaves one row per transport, in surface order");
            hashes.push_back(world.state_sha256());
        }
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "surface roster paths are equal on 1/2/4/8 workers");
    }
}
void landing_admission_and_result() {
    const eawr::sim::InlineExecutor executor;
    auto s = setup(); s.fleets[0].orbit = 2;
    auto world = gc::GalacticSession::create(s).value();
    expect(bool(world.submit({{0, gc::SeatId{2}, 1}, gc::LandFleet{10, 2}})), "unauthorized landing has valid shape");
    auto tick = world.step(executor).value();
    expect(tick.snapshot->events()[0].reason == gc::GalacticRejectReason::not_authorized && tick.snapshot->control()->planets[1].landed.empty(), "foreign seat cannot land another player's transport");
    auto repeated_type = s; repeated_type.fleets[1].owner = 1; repeated_type.fleets[1].members = {{22, 2}};
    repeated_type.control->planets[2].type = repeated_type.control->planets[1].type;
    auto captures = gc::GalacticSession::create(repeated_type).value(); std::size_t rewards = 0;
    captures.set_control_effects_handler([&](const auto effects, const auto) {
        for (const auto& effect : effects) if (effect.first_capture) ++rewards;
        return eawr::core::Result<void>::success();
    });
    expect(bool(captures.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}}))
        && bool(captures.submit({{0, gc::SeatId{1}, 2}, gc::LandFleet{11, 3}})), "same-type conquests enter canonical input order");
    const auto captured = captures.step(executor).value();
    expect(rewards == 1 && captured.snapshot->control()->captured_types == std::vector<gc::CapturedPlanetType>{{1, 102}}
        && captured.snapshot->planets()[1].owner == 1 && captured.snapshot->planets()[2].owner == 1,
        "WGM-76 reward history is per owning player and original planet type, even for two simultaneous conquests");
    s.control->planets[1].ground_base = {2, 1}; s.planets[1].owner = 2;
    world = gc::GalacticSession::create(s).value();
    expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}})), "defended landing has valid shape");
    tick = world.step(executor).value();
    expect(tick.snapshot->events()[0].reason == gc::GalacticRejectReason::movement_blocked, "defended invasion stays at conflict-admission seam");
    gc::ControlBattleReturn result; result.planet = 2; result.invader = 1; result.defender = 2; result.winner = 1;
    result.land = true; result.surviving_invaders = {{21, 2, 1}};
    expect(bool(world.apply_control_battle(result)), "FT-08 land return supplies surviving transport identity");
    expect(world.snapshot()->planets()[1].owner == 2 && !world.snapshot()->control()->planets[1].ground_base.level,
        "WGM-58 battle return clears military base without direct political owner assignment");
    tick = world.step(executor).value();
    expect(tick.snapshot->planets()[1].owner == 1, "following live control service commits conquest from surviving surface presence");
    auto invalid = result; invalid.surviving_invaders = {{999, 2, 1}}; const auto before = world.canonical_state_bytes();
    expect(!world.apply_control_battle(invalid) && world.canonical_state_bytes() == before, "unknown survivor rejects without modifying control");
    invalid.surviving_invaders = {{20, 1, 1}};
    expect(!world.apply_control_battle(invalid) && world.canonical_state_bytes() == before, "space craft cannot become a landed transport on return");
    invalid = result; invalid.destroyed = {world.next_entity_id()};
    expect(!world.apply_control_battle(invalid) && world.canonical_state_bytes() == before,
        "unallocated future identity cannot enter the absent roster and suppress a later force");
}
// WGM-39/42, GGS-10 (P1 regression of #7178): units selected from an orbit fleet and dropped on a defended
// non-allied surface invade alone. They leave their fleet as one new orbit fleet whose landing requests the
// conflict; the rest of the fleet stays in orbit and the surface is untouched until the battle returns.
void selected_units_invade_defended_ground() {
    using Units = decltype(gc::LandUnits{}.units);
    auto base = setup();
    base.fleets[0].orbit = 2; base.fleets[0].members = {{20, 1}, {21, 2}, {31, 2}, {33, 2}};
    base.control->planets[1].ground_base = {2, 1}; base.planets[1].owner = 2;
    const auto conflict_of = [](const gc::GalacticSnapshot& snapshot) -> gc::FleetId {
        for (const auto& event : snapshot.events())
            if (event.kind == gc::GalacticEventKind::land_conflict_requested) return event.subject;
        return 0;
    };
    const auto fleet_of = [](const gc::GalacticSnapshot& snapshot, gc::FleetId id) -> const gc::Fleet* {
        for (const auto& fleet : snapshot.fleets()) if (fleet.id == id) return &fleet;
        return nullptr;
    };
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto world = gc::GalacticSession::create(base).value();
        world.enable_conflict_requests(true);
        expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::LandUnits{2, Units{21, 33}}})), "subset invasion has valid shape");
        const auto tick = world.step(pool).value();
        const auto invading = conflict_of(*tick.snapshot);
        const auto* left = fleet_of(*tick.snapshot, 10);
        const auto* landing = fleet_of(*tick.snapshot, invading);
        expect(invading && invading != 10 && landing && landing->owner == 1 && landing->orbit == 2
            && landing->members == std::vector<gc::FleetMember>{{21, 2}, {33, 2}},
            "the dragged units alone form the invading fleet, in their named order");
        expect(left && left->members == std::vector<gc::FleetMember>{{20, 1}, {31, 2}} && left->orbit == 2,
            "the space unit and the undragged ground unit stay in orbit in the original fleet");
        expect(tick.snapshot->control()->planets[1].landed.empty() && tick.snapshot->control()->planets[1].ground_base.level == 1,
            "the defended surface is untouched until the battle returns");
        // A checkpoint taken with the invasion requested continues identically.
        const auto saved = world.save_checkpoint_state().value();
        auto loaded = gc::GalacticSession::create(base).value();
        loaded.enable_conflict_requests(true);
        expect(bool(loaded.load_checkpoint_state(saved)), "mid-invasion checkpoint loads");
        std::vector<std::string> hashes{tick.state_hash.get()};
        for (int step = 0; step < 2; ++step) {
            hashes.push_back(world.step(pool).value().state_hash.get());
            expect(loaded.step(pool).value().state_hash.get() == hashes.back(), "mid-invasion checkpoint continuation agrees");
        }
        const auto replay = world.record();
        expect(gc::parse_replay(gc::write_replay(replay).value()).value() == replay, "subset invasion replay round trip");
        if (workers == 1) reference = hashes; else expect(hashes == reference, "subset invasion agrees on 1/2/4/8 workers");
    }
    const eawr::sim::InlineExecutor executor;
    // Refusals are atomic: no split fleet is left behind.
    for (const bool conflicts : {false, true}) {
        auto world = gc::GalacticSession::create(base).value();
        world.enable_conflict_requests(conflicts);
        const Units units = conflicts ? Units{20} : Units{21}; // a ship never lands; without the conflict owner nothing invades
        expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::LandUnits{2, units}})), "refused subset has valid shape");
        const auto tick = world.step(executor).value();
        expect(!conflict_of(*tick.snapshot) && tick.snapshot->fleets().size() == base.fleets.size()
            && fleet_of(*tick.snapshot, 10)->members == base.fleets[0].members,
            conflicts ? "a nontransport selection refuses without splitting the fleet"
                      : "without the conflict owner the subset invasion refuses without splitting the fleet");
    }
    // An undefended enemy surface keeps the direct one-unit landing (#7178).
    auto open = base; open.control->planets[1].ground_base = {};
    auto world = gc::GalacticSession::create(open).value();
    world.enable_conflict_requests(true);
    expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::LandUnits{2, Units{21}}})), "undefended landing has valid shape");
    const auto tick = world.step(executor).value();
    expect(!conflict_of(*tick.snapshot) && tick.snapshot->control()->planets[1].landed.size() == 1
        && tick.snapshot->control()->planets[1].landed[0].id == 21
        && fleet_of(*tick.snapshot, 10)->members == std::vector<gc::FleetMember>{{20, 1}, {31, 2}, {33, 2}},
        "an undefended enemy surface takes the dragged unit directly");
    // GGS-13 / WGM-42/107: noncombat occupation is not a capable battle defender.
    std::vector<std::vector<std::uint8_t>> noncombat_reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        for (const bool whole : {false, true}) {
            auto noncombat = open;
            noncombat.fleet_control->types[2].transport = true;
            noncombat.control->types[2].ground_capable = false;
            noncombat.control->planets[1].landed = {{50, 3, 2}};
            expect(!gc::surface_defended_against(*noncombat.control, 1, 2, &*noncombat.movement),
                "noncombat enemy occupation does not defend a landing");
            // CGS-31 / WGS-186/188: an enemy's empty company transport defends nothing but keeps the planet: an undefended
            // invasion retains the defender's transports and control reads the first linked one.
            auto held = noncombat; held.planets[1].owner = 2; held.control->planets[1].landed = {{50, 2, 2}};
            auto held_world = gc::GalacticSession::create(held).value();
            held_world.enable_conflict_requests(true);
            expect(bool(held_world.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}})), "landing beside an empty transport submitted");
            (void)held_world.step(pool).value();
            const auto after = held_world.step(pool).value().snapshot;
            expect(!conflict_of(*after) && after->control()->planets[1].landed.front() == gc::SurfaceForce{50, 2, 2}
                && after->planets()[1].owner == 2, "the invader lands beside it and does not take the planet");
            const auto held_bytes = held_world.canonical_state_bytes();
            static std::vector<std::uint8_t> held_reference;
            if (workers == 1 && !whole) held_reference = held_bytes;
            else if (!whole) expect(held_bytes == held_reference, "landing beside an empty transport is equal on 1/2/4/8 workers");
            auto landing_world = gc::GalacticSession::create(noncombat).value();
            landing_world.enable_conflict_requests(true);
            gc::CommandPayload payload = whole ? gc::CommandPayload{gc::LandFleet{10, 2}}
                : gc::CommandPayload{gc::LandUnits{2, Units{21}}};
            expect(bool(landing_world.submit({{0, gc::SeatId{1}, 1}, payload})), "noncombat-surface landing submitted");
            const auto landed = landing_world.step(pool).value().snapshot;
            expect(!conflict_of(*landed) && landed->fleets().size() == noncombat.fleets.size()
                && landed->control()->planets[1].landed.size() == (whole ? 4U : 2U),
                "both landing commands directly link without creating an orphan invasion fleet");
            const auto bytes = landing_world.canonical_state_bytes();
            if (workers == 1) noncombat_reference.push_back(bytes);
            else expect(bytes == noncombat_reference[whole ? 1U : 0U], "noncombat landing is equal on 1/2/4/8 workers");
            noncombat.control->planets[1].landed.push_back({51, 2, 2});
            expect(gc::surface_defended_against(*noncombat.control, 1, 2, &*noncombat.movement),
                "the first capable entry after noncombat occupation supplies defense");
            noncombat.control->planets[1].landed.back().owner = 1;
            noncombat.control->planets[1].landed.push_back({52, 2, 2});
            expect(!gc::surface_defended_against(*noncombat.control, 1, 2, &*noncombat.movement),
                "the first capable allied entry ends the scan before later enemies");
            noncombat.control->absent_forces = {51};
            expect(gc::surface_defended_against(*noncombat.control, 1, 2, &*noncombat.movement),
                "absent capable entries do not supply defense");
        }
    }
}
// #14112: single companies dragged onto a defended surface go back to the fleet they were taken out of when the attack is called
// off; a whole fleet simply stays. The planet keeps its owner and the same order can be given again.
void called_off_landing_returns_to_its_fleet() {
    namespace campaign = eawr::campaign;
    auto base = setup();
    base.fleets[0].orbit = 2; base.fleets[0].members = {{20, 1}, {21, 2}, {31, 2}, {33, 2}};
    base.control->planets[1].ground_base = {2, 1}; base.planets[1].owner = 2;
    base.auto_resolve_selection.solver = gc::AutoResolveSolverId::modern;
    const auto install = [&base](campaign::GameSession& game) {
        campaign::GameSession::ConflictLayerServices land; land.tactical_refusal = "land tactical provider is unavailable";
        land.admission = [&base](const gc::GalacticSnapshot& snapshot, const gc::GalacticEvent& event, eawr::sim::EntityId id) {
            using R = eawr::core::Result<std::optional<campaign::RecordedAdmission>>;
            if (event.kind != gc::GalacticEventKind::land_conflict_requested) return R::success({});
            campaign::RecordedAdmission out; auto& record = out.conflict;
            record.id = id; record.layer = campaign::BattleLayer::land; record.planet = event.value;
            record.invader = 1; record.defender = 2;
            record.tactical.first_free_entity_id = id + 1; record.tactical.content_identity = base.content_identity;
            for (const auto& fleet : snapshot.fleets()) if (fleet.id == event.subject)
                for (const auto& member : fleet.members) record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
            std::ranges::sort(record.forces, {}, &campaign::ConflictForce::id);
            for (const auto& seat : snapshot.seats()) record.seats.push_back({seat.seat_id, seat.player});
            out.entry_tick = event.tick; out.arbitration.land_prompt = true;
            return R::success(std::move(out));
        };
        return game.install_conflict_layer(campaign::BattleLayer::land, std::move(land));
    };
    const auto members = [](const campaign::GameSession& game, gc::FleetId id) {
        std::vector<eawr::sim::EntityId> out;
        for (const auto& fleet : game.galaxy().snapshot()->fleets()) if (fleet.id == id && fleet.orbit == 2)
            for (const auto& member : fleet.members) out.push_back(member.id);
        std::ranges::sort(out); return out;
    };
    for (const bool units : {true, false}) {
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter pool(workers);
            auto game = campaign::GameSession::create(base).value();
            install(game).value();
            const gc::CommandPayload order = units ? gc::CommandPayload{gc::LandUnits{2, {21, 33}}} : gc::CommandPayload{gc::LandFleet{10, 2}};
            const auto fleets = base.fleets.size();
            std::uint64_t sequence{};
            for (int attempt = 0; attempt < 2; ++attempt) {
                game.submit({{game.completed_tick(), gc::SeatId{1}, ++sequence}, order}).value();
                for (int i = 0; i < 6; ++i) (void)game.step(pool).value();
                const auto view = game.pending_conflict_view(gc::SeatId{1});
                expect(view && view->choice_ready && view->land.call_off, attempt ? "the same landing can be ordered again" : "the landing waits for its choice");
                if (!view) return;
                expect(game.galaxy().snapshot()->fleets().size() == fleets + (units ? 1U : 0U), "dragged companies wait in a landing fleet of their own");
                game.submit({{game.completed_tick(), gc::SeatId{1}, ++sequence}, gc::PendingBattleRetreat{view->conflict.id}}).value();
                (void)game.step(pool).value();
                const auto snapshot = game.galaxy().snapshot();
                expect(!game.pending_conflict() && snapshot->fleets().size() == fleets
                        && members(game, 10) == std::vector<eawr::sim::EntityId>{20, 21, 31, 33},
                    "every company is back in the fleet that brought it, in orbit, and the landing fleet is gone");
                expect(snapshot->planets()[1].owner == 2 && snapshot->control()->planets[1].landed.empty()
                        && snapshot->control()->planets[1].ground_base.level == 1, "the planet keeps its owner and its base");
            }
            if (workers == 1) reference = game.state_sha256();
            else expect(game.state_sha256() == reference, "calling off agrees on 1/2/4/8 workers");
        }
    }
    // The fleet a dragged company came from waits in the conflict record: a save, a load and a replay all bring the company home.
    const std::vector<eawr::sim::EntityId> everybody{20, 21, 31, 33};
    const auto identities = cp::game_identities(base);
    cp::GameLoadOptions options; options.script_requirement = campaign::ScriptRequirement::none;
    options.content = [](const auto&) { return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({}); };
    options.configure_session = install;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        const auto wait = [&](campaign::GameSession& game) {
            install(game).value();
            game.submit({{game.completed_tick(), gc::SeatId{1}, 1}, gc::LandUnits{2, {21, 33}}}).value();
            for (int i = 0; i < 6; ++i) (void)game.step(pool).value();
            const auto view = game.pending_conflict_view(gc::SeatId{1});
            const bool waits = view && view->choice_ready && view->land.call_off;
            expect(waits && view->conflict.forces.size() == 2
                    && std::ranges::all_of(view->conflict.forces, [](const auto& force) { return force.parent != 10 && force.carrier == 10; }),
                "each dragged company remembers the fleet it came from");
            return waits ? view->conflict.id : eawr::sim::EntityId{};
        };
        const auto call_off = [&](campaign::GameSession& game, const eawr::sim::EntityId conflict) {
            game.submit({{game.completed_tick(), gc::SeatId{1}, 2}, gc::PendingBattleRetreat{conflict}}).value();
            for (int i = 0; i < 3; ++i) (void)game.step(pool).value();
            expect(!game.pending_conflict() && members(game, 10) == everybody && game.galaxy().snapshot()->fleets().size() == base.fleets.size(),
                "the companies are back in their fleet");
        };
        auto game = campaign::GameSession::create(base).value();
        const auto conflict = wait(game);
        if (!conflict) return;
        const auto saved = cp::save_game_checkpoint(game, identities).value();
        auto restored = cp::load_game_checkpoint(saved, identities, options, pool).value().session;
        const auto before = game.pending_conflict_view(gc::SeatId{1}), after = restored.pending_conflict_view(gc::SeatId{1});
        expect(after && after->conflict == before->conflict && after->land == before->land && restored.state_sha256() == game.state_sha256(),
            "the save keeps the origin fleet of every dragged company");
        call_off(game, conflict); call_off(restored, conflict);
        expect(restored.state_sha256() == game.state_sha256(), "the loaded game calls the attack off exactly as the saved one");
        // A save starts a new recording window, so the replay takes a game that was never saved.
        auto played = campaign::GameSession::create(base).value();
        call_off(played, wait(played));
        const auto recording = played.recording();
        auto replay = campaign::GameSession::from_recording(recording, options.content, {}, campaign::ScriptRequirement::none, install).value();
        while (replay.completed_tick() < recording.commands.final_tick_count) (void)replay.step(pool).value();
        expect(!replay.pending_conflict() && members(replay, 10) == everybody && replay.state_sha256() == played.state_sha256(),
            "a replay brings the dragged companies home too");
    }
}
// WST-34, WGEP-53: a starbase whose level goes to zero fires STORY_DESTROY_BASE in the plots that name its planet, its base kind and
// its old owner's relation, whether a hostile landing or a space battle cleared it.
eawr::campaign::GameSession starbase_loss_game(const gc::GalacticSetup& setup) {
    namespace st = gc::story;
    auto game = eawr::campaign::GameSession::create(setup).value();
    game.set_story_identities({{2, "ModMoon"}, {3, "ModRock"}}, {{1, "ModFaction"}, {2, "ModEnemy"}}, {});
    const auto event = [](const char* name, const char* planet, const char* base, const char* filter) {
        st::EventDef e; e.name = name; e.type = "STORY_DESTROY_BASE";
        e.params[0] = {planet}; e.params[1] = {base}; e.params[2] = {filter};
        return e;
    };
    st::SubPlotDef plot; plot.name = "Own.xml"; plot.owner = 1;
    plot.events = {event("LOST", "ModMoon", "SPACE", "FILTER_ENEMY_ONLY"), event("ELSEWHERE", "ModRock", "SPACE", "FILTER_ENEMY_ONLY"),
        event("FRIEND", "ModMoon", "SPACE", "FILTER_FRIENDLY_ONLY"), event("GROUND", "ModMoon", "GROUND", "FILTER_ENEMY_ONLY")};
    st::Config config; config.relations[{1, 2}] = st::Config::Relation::enemy;
    game.install_story(config, {{1, "own.xml"}}, {plot}).value();
    return game;
}
bool only_starbase_loss_told(const eawr::campaign::GameSession& game) {
    const auto told = [&](const char* name) { return game.story_engine()->triggered("Own.xml", name); };
    return told("LOST") && !told("ELSEWHERE") && !told("FRIEND") && !told("GROUND");
}
void starbase_loss_story() {
    std::array<std::string, 2> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (const bool units : {false, true}) {
            auto s = setup(); s.fleets[0].orbit = 2; s.planets[1].owner = 2; s.control->planets[1].starbase = {2, 2};
            auto game = starbase_loss_game(s);
            if (units) game.submit({{0, gc::SeatId{1}, 1}, gc::LandUnits{2, {21}}}).value();
            else game.submit({{0, gc::SeatId{1}, 1}, gc::LandFleet{10, 2}}).value();
            const auto tick = game.step(executor).value();
            expect(!tick.galaxy->control()->planets[1].starbase.level && only_starbase_loss_told(game),
                "WST-34 a hostile landing that clears the starbase fires only the matching STORY_DESTROY_BASE");
            auto& hash = reference[units ? 1 : 0];
            if (hash.empty()) hash = tick.state_hash.get();
            expect(hash == tick.state_hash.get(), "the starbase loss is told equally on 1/2/4/8 workers");
        }
    }
}
void child_battle_control() {
    namespace campaign = eawr::campaign;
    namespace tactical = eawr::sim::tactical;
    auto s = setup(); s.fleets[0].orbit = 2; s.fleets[1].orbit = 2; s.fleets[1].members = {{22, 2}};
    s.planets[1].owner = 2; s.control->planets[1].starbase = {2, 1};
    campaign::ConflictRecord conflict;
    conflict.id = gc::GalacticSession::create(s).value().next_entity_id();
    conflict.layer = campaign::BattleLayer::space; conflict.planet = 2; conflict.invader = 1; conflict.defender = 2;
    conflict.forces = {{21, 2, 1, 10}, {22, 2, 2, 11}};
    conflict.seats = {{gc::SeatId{1}, 1}, {gc::SeatId{2}, 2}};
    conflict.tactical.content_identity = s.content_identity; conflict.tactical.first_free_entity_id = conflict.id + 20;
    conflict.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    for (const auto& force : conflict.forces) {
        tactical::UnitState unit; unit.entity_id = force.id; unit.type_id = force.type; unit.owner = force.owner;
        conflict.tactical.units.push_back(unit);
    }
    tactical::TacticalContent content;
    tactical::DurabilityProfile profile; profile.type_id = 2; profile.max_hull = f(100); content.durability.profiles = {profile};
    content.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    content.victory.contenders = {1, 2}; content.victory.controlled_players = {1, 2};
    content.victory.humans = {1}; content.victory.countdown_frames = 2; content.victory.relevant_types = {2};
    tactical::TacticalReplay damage; damage.setup.players = conflict.tactical.players; damage.final_tick_count = 1;
    damage.commands.push_back({{0, 1, 1}, {22}, tactical::DamagePayload{f(1000)}});
    const auto bytes = tactical::write_replay(damage).value();
    const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
    const auto start = header + damage.setup.players.size() * 24 + 4;
    gc::TacticalLayerCommand input{conflict.id, bytes[start + 20],
        {bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end()}};
    cp::GameLoadOptions options; options.script_requirement = eawr::campaign::ScriptRequirement::none;
    options.content = [content](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(content); };
    const auto identities = cp::game_identities(s); const eawr::sim::InlineExecutor serial;
    auto game = campaign::GameSession::create(s).value();
    // FT-08 currently admits space children; land admission belongs to #1115.
    // The direct return contract above covers WGM-58's land-result adapter.
    game.stage_battle(conflict, content, eawr::campaign::ScriptRequirement::none).value();
    (void)game.step(serial).value();
    expect(bool(game.submit({{2, gc::SeatId{1}, 1}, input})), "space child damage enters through authenticated command envelope");
    const auto saved = cp::save_game_checkpoint(game, identities).value();
    std::vector<std::string> reference;
    bool returned = false, conquered = false; std::uint64_t landing_tick{};
    while (game.completed_tick() < 15) {
        const auto tick = game.step(serial).value(); reference.push_back(tick.state_hash.get());
        if (tick.result) {
            returned = true;
            expect(tick.result->winner == 1 && game.galaxy().snapshot()->planets()[1].owner == 2,
                "FT-08 child return preserves political ownership until the next galactic service");
            expect(!game.galaxy().snapshot()->control()->planets[1].starbase.level,
                "WGM-57 space child without a tactical station clears stored starbase");
            landing_tick = game.completed_tick();
            game.submit({{landing_tick, gc::SeatId{1}, 2}, gc::LandFleet{10, 2}}).value();
        } else if (returned && game.galaxy().snapshot()->planets()[1].owner == 1) conquered = true;
    }
    expect(returned && conquered, "won space child followed by uncontested landing leads to live-service conquest");
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto restored = cp::load_game_checkpoint(saved, identities, options, pool).value();
        for (const auto& hash : reference) {
            expect(restored.session.step(pool).value().state_hash.get() == hash,
                "checkpoint inside space child continues through political conquest equally on 1/2/4/8 workers");
            if (restored.session.completed_tick() == landing_tick)
                restored.session.submit({{landing_tick, gc::SeatId{1}, 2}, gc::LandFleet{10, 2}}).value();
        }
        const auto after = cp::save_game_checkpoint(restored.session, identities).value();
        auto again = cp::load_game_checkpoint(after, identities, options, pool).value();
        expect(cp::save_game_checkpoint(again.session, identities).value() == after,
            "post-return checkpoint retains surface identities, absent defenders and capture history");
    }
    {
        auto told = starbase_loss_game(s);
        told.stage_battle(conflict, content, eawr::campaign::ScriptRequirement::none).value();
        (void)told.step(serial).value();
        told.submit({{2, gc::SeatId{1}, 1}, input}).value();
        while (told.mode() == campaign::SessionMode::battle && told.completed_tick() < 15) {
            expect(!told.story_engine()->triggered("Own.xml", "LOST"), "the starbase stands while the battle runs");
            (void)told.step(serial).value();
        }
        (void)told.step(serial).value(); // the return step has no story service
        expect(!told.galaxy().snapshot()->control()->planets[1].starbase.level && only_starbase_loss_told(told),
            "WST-34 a starbase lost in a space battle fires only the matching STORY_DESTROY_BASE after the return");
    }
    std::vector<gc::GalacticEvent> return_feed;
    std::string return_hash;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto controlled = campaign::GameSession::create(s).value();
        controlled.stage_battle(conflict, content, eawr::campaign::ScriptRequirement::none).value();
        (void)controlled.step(pool).value();
        controlled.submit({{2, gc::SeatId{1}, 1}, input}).value();
        controlled.submit({{landing_tick - 1, gc::SeatId{1}, 2}, gc::PauseGalaxy{}}).value();
        bool observed_return = false;
        while (controlled.mode() == campaign::SessionMode::battle && controlled.completed_tick() < 15) {
            const auto tick = controlled.step(pool).value();
            if (!tick.result) continue;
            observed_return = true;
            expect(tick.completed_tick == landing_tick, "session pause does not move the tactical return boundary");
            const auto events = tick.galaxy->events();
            const gc::GalacticEvent executed{landing_tick - 1, gc::GalacticEventKind::command_executed,
                gc::SeatId{1}, 0, 2, 0, gc::GalacticRejectReason::none};
            expect(std::find(events.begin(), events.end(), executed) != events.end(),
                "control-enabled child return retains the return-tick session command event");
            expect(!tick.galaxy->control()->planets[1].starbase.level,
                "event preservation still applies the military control return");
            const std::vector<gc::GalacticEvent> feed(events.begin(), events.end());
            if (workers == 1) { return_feed = feed; return_hash = tick.state_hash.get(); }
            else expect(feed == return_feed && tick.state_hash.get() == return_hash,
                "control-enabled return feed and state agree on 1/2/4/8 workers");
        }
        expect(observed_return, "control-enabled command fixture reaches child return");
    }
}
void adapter() {
    auto presence = *setup().control;
    eawr::data::galactic::GalacticData data;
    data.constants = {{"Political_Control_Change_Time_Seconds", "", f(9)}, {"Max_Ground_Forces_On_Planet", "", f(12)}};
    for (const auto name : {"A", "B", "C"}) { eawr::data::galactic::Planet p; p.name = name; p.political_control = f(2); p.planet_capture_bonus_reward = 333; data.planets.push_back(p); }
    data.planets[0].planet_capture_bonus_reward = -800; data.planets[2].planet_capture_bonus_reward.reset();
    data.planets[1].planet_retains_residual_influence = false;
    data.planets[2].planet_retains_residual_influence = true;
    eawr::data::galactic::TradeRoute route; route.name = "Route"; route.political_control_gain = f(2); data.trade_routes = {route};
    eawr::units::GalacticTypeTable types; eawr::units::GalacticType type; type.name = "Ship"; type.political_control = f(1);
    eawr::units::GalacticControlAbility protection; protection.name = "Mod_Protection"; protection.protection = true;
    eawr::units::GalacticControlAbility transition; transition.name = "Mod_Transition";
    transition.multiplier = Fixed::from_ratio(3, 8).value(); transition.category = 7;
    type.control_abilities = {protection, transition}; types.types = {type};
    const std::vector<eawr::campaign::ControlTypeBinding> objects{{1, "Ship", false, false}};
    const std::vector<eawr::campaign::ControlObjectBinding> planets{{1, "A"}, {2, "B"}, {3, "C"}}, routes{{4, "Route"}};
    auto bound = eawr::campaign::bind_control_data(data, types, presence, objects, planets, routes);
    expect(bound && bound.value().change_seconds == f(9) && bound.value().max_ground_forces == 12 && bound.value().planets[1].capture_reward == f(333)
        && bound.value().routes[0].political_gain == f(2), "control rules and rewards follow authored values, never stock literals");
    expect(bound && bound.value().planets[0].capture_reward == f(-800) && bound.value().planets[2].capture_reward == Fixed{},
        "RGC-200 negative capture reward binds as authored and an absent tag binds as 0");
    expect(bound && bound.value().planets[0].retains_residual && !bound.value().planets[1].retains_residual
        && bound.value().planets[2].retains_residual, "residual influence uses sourced true default and explicit authored overrides");
    expect(bound && bound.value().ability_types.size() == 1 && bound.value().ability_types[0].abilities.size() == 2
        && bound.value().ability_types[0].abilities[0].protection
        && bound.value().ability_types[0].abilities[1].multiplier == Fixed::from_ratio(3, 8).value()
        && bound.value().ability_types[0].abilities[1].category == 7,
        "automatic control profiles bind authored mod types and direct transition time values");
    // WGM-197: 0 up to but not including 1 binds as authored; anything else becomes 0 with one load note.
    const auto one = Fixed::from_raw(Fixed::scale);
    for (const auto authored : {Fixed::from_raw(-1), Fixed{}, Fixed::from_raw(Fixed::scale - 1), one, Fixed::from_ratio(3, 2).value()}) {
        const bool valid = authored >= Fixed{} && authored < one;
        types.types[0].control_abilities[1].multiplier = authored;
        eawr::core::LoadNoteBuffer range_notes;
        const auto ranged = eawr::campaign::bind_control_data(data, types, presence, objects, planets, routes, &range_notes);
        expect(ranged && ranged.value().ability_types[0].abilities.size() == 2
            && ranged.value().ability_types[0].abilities[1].multiplier == (valid ? authored : Fixed{}),
            "WGM-197 binds a time multiplier in range unchanged and replaces any other with 0");
        eawr::core::LoadNoteCollector ranged_collector; ranged_collector.merge(range_notes);
        const auto ranged_notes = ranged_collector.snapshot();
        expect(std::count_if(ranged_notes.begin(), ranged_notes.end(), [&](const auto& note) {
            return note.code == "EAWR-LOAD-1103" && note.tag == "Time_Reduction_Percentage" && note.object == "Ship"
                && note.effective_value == "0" && note.authored_value == std::to_string(authored.raw());
        }) == (valid ? 0 : 1), "only a replaced time multiplier leaves a load note");
        // The session refuses exactly what the binder never hands out.
        auto direct = setup();
        direct.control->ability_types = {{direct.control->types[0].type, {{false, true, 0, authored}}}};
        const auto checked = gc::validate_control_setup(direct);
        expect(static_cast<bool>(checked) == valid, "the control setup accepts the same range as the binder: raw "
            + std::to_string(authored.raw()) + (checked ? std::string(" accepted") : " " + checked.error().message));
    }
    types.types[0].control_abilities[1].multiplier = Fixed::from_ratio(3, 8).value();
    types.types[0].control_abilities[0].activation_style = "Galactic_Activated";
    eawr::core::LoadNoteBuffer notes;
    auto degraded = eawr::campaign::bind_control_data(data, types, presence, objects, planets, routes, &notes);
    expect(degraded && degraded.value().ability_types[0].abilities.size() == 1, "unknown activation skips only that ability");
    data.constants.clear();
    degraded = eawr::campaign::bind_control_data(data, types, presence, objects, planets, routes, &notes);
    expect(degraded && degraded.value().change_seconds == f(1) && degraded.value().max_ground_forces == 1,
        "unknown missing constants use documented one-second and one-slot defaults");
    types.types[0].political_control = f(-4);
    const auto accepted = eawr::campaign::bind_control_data(data, types, presence, objects, planets, routes, &notes);
    expect(accepted && accepted.value().types[0].signed_political_control == -4,
        "LSA-19 binds the signed authored integer before final planet clamp");
    eawr::core::LoadNoteCollector collector; collector.merge(notes); const auto recorded = collector.snapshot();
    for (const auto code : {"EAWR-LOAD-1100", "EAWR-LOAD-1101", "EAWR-LOAD-1102", "EAWR-LOAD-1103"})
        expect(std::any_of(recorded.begin(), recorded.end(), [&](const auto& note) { return note.code == code; }),
            "B/C political families emit their load notes");
    const auto b = std::find_if(recorded.begin(), recorded.end(), [](const auto& note) { return note.code == "EAWR-LOAD-1100"; });
    expect(b != recorded.end() && b->classification == eawr::core::LoadCategory::retail_accepts && b->effective_value == "-4",
        "B note records LSA-19 effective signed value");
}
void load_guard_contracts() {
    auto signed_setup = setup();
    signed_setup.control->types[0].political_control = 0;
    signed_setup.control->types[0].signed_political_control = -4;
    signed_setup.control->types[1].signed_political_control = 3;
    const gc::GalacticReplay authored{signed_setup, 4, {}};
    const auto bytes = gc::write_replay(authored).value();
    const auto parsed = gc::parse_replay(bytes);
    expect(parsed && parsed.value() == authored, "signed political escape round trips without changing binary-row encoding");
    const auto identity = cp::game_identities(signed_setup);
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = eawr::campaign::GameSession::from_replay(authored).value();
        expect(game.galaxy().snapshot()->control()->state[0].current == f(1),
            "LSA-19 sums -4 + 3 before clamping; per-type clamp would incorrectly yield two");
        const auto saved = cp::save_game_checkpoint(game, identity).value();
        auto restored = cp::load_game_checkpoint(saved, identity, {}, pool).value();
        expect(restored.session.galaxy().snapshot()->control()->types[0].signed_political_control == -4,
            "checkpoint retains signed political escape");
        for (std::size_t i = 0; i < 4; ++i) {
            const auto hash = game.step(pool).value().state_hash.get();
            if (workers == 1) reference.push_back(hash); else expect(hash == reference[i], "signed political 1/2/4/8 parity");
        }
    }
    reference.clear();
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto extreme = setup();
        const auto huge = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        extreme.control->planets[0].transition_modifiers = {{1, 1, huge, 0}, {2, 2, huge, 0}};
        auto game = gc::GalacticSession::create(extreme).value();
        eawr::platform::ThreadWorkerAdapter pool(workers);
        for (std::size_t i = 0; i < 4; ++i) {
            const auto tick = game.step(pool);
            expect(tick.has_value(), "C transition overflow keeps GC stepping");
            if (!tick) break;
            const auto hash = tick.value().state_hash.get();
            if (workers == 1) reference.push_back(hash); else expect(hash == reference[i], "C transition degrade 1/2/4/8 parity");
        }
        const auto notes = game.load_notes();
        expect(std::count_if(notes.begin(), notes.end(), [](const auto& note) {
            return note.code == "EAWR-LOAD-1114" && note.object == "1";
        }) == 1, "runtime control note once per code/object over repeated steps");
        expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) {
            return note.code == "EAWR-LOAD-1115" && note.effective_value == "one level per admitted frame";
        }), "C service rate note records the effective fallback");
    }
}
void generate(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory); const auto r = replay();
    auto game = eawr::campaign::GameSession::from_replay(r).value();
    std::ofstream hashes(directory / "political-conquest.hashes.csv", std::ios::binary); hashes << "tick,sha256\n";
    const eawr::sim::InlineExecutor executor;
    for (std::uint64_t i = 0; i < r.final_tick_count; ++i) { const auto step = game.step(executor).value(); hashes << step.completed_tick << ',' << step.state_hash.get() << '\n'; }
    const auto bytes = gc::write_replay(game.record()).value();
    std::ofstream out(directory / "political-conquest.eawr-gcreplay", std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out || !hashes) throw std::runtime_error("control corpus write failed");
}
void installed() {
    std::optional<std::string> root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root) { eawr::testing::skip_installed("SKIPPED: stock control needs EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) {
        auto mount = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        expect(bool(mount), "stock control manifest mount"); if (!mount) return;
        mounts.push_back(std::move(mount).value().mount);
    }
    const auto filesystem = eawr::vfs::Vfs::mount(mounts).value();
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(filesystem, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    // GGS-11 retail capture: both stock teams may return to an owned surface,
    // although their passengers remain in their transport during land combat.
    for (const std::string_view name : {"Grand_Moff_Tarkin_Team", "Fleet_Com_Empire_Team"}) {
        const auto* company = types.find(name);
        expect(company && company->company_units.size() == 1, "stock noncombat hero company has one authored passenger");
        if (!company || company->company_units.size() != 1) continue;
        const std::vector<eawr::campaign::FleetTypeBinding> hero_types{
            {1, company->company_transport}, {2, company->company_units.front()}, {3, company->name}};
        const auto traits = eawr::campaign::build_fleet_type_traits(types, hero_types).value();
        const auto capabilities = eawr::campaign::prepare_ground_capability_types(types, hero_types).value();
        expect(traits[0].transport && capabilities[1].stays_in_transport,
            "stock hero uses authored transport and stay-in-transport passenger data");
        for (const bool selected : {false, true}) {
            std::vector<std::string> reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                auto initial = setup();
                initial.fleets = {{10, 1, 1, {{21, 1}}}};
                initial.fleet_control->types = traits;
                initial.control->ground_capability_types = capabilities;
                for (std::size_t i = 0; i < traits.size(); ++i) initial.movement->types[i].transport = traits[i].transport;
                initial.movement->contents = {{21, {{30, 2}}}};
                expect(!gc::has_ground_capability(*initial.control, {21, 1}, &*initial.movement).value(),
                    "stock noncombat hero remains ineligible for ground combat");
                expect(gc::can_land_transport(*initial.control, *initial.fleet_control, 1, 1, {21, 1}, &*initial.movement).value()
                    && !gc::can_land_transport(*initial.control, *initial.fleet_control, 1, 2, {21, 1}, &*initial.movement).value(),
                    "stock noncombat hero links to allied ground but cannot invade hostile ground");
                auto world = gc::GalacticSession::create(initial).value();
                const gc::CommandPayload command = selected ? gc::CommandPayload{gc::LandUnits{1, {21}}}
                    : gc::CommandPayload{gc::LandFleet{10, 1}};
                world.submit({{0, gc::SeatId{1}, 1}, command}).value();
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                std::vector<std::string> hashes;
                for (unsigned tick = 0; tick != 3; ++tick) hashes.push_back(world.step(executor).value().state_hash.get());
                const auto snapshot = world.snapshot();
                expect(snapshot->fleets().empty() && snapshot->control()->planets[0].landed.size() == 1
                    && snapshot->control()->planets[0].landed[0].id == 21,
                    "stock Tarkin and Fleet Commander land through selected and whole-fleet commands");
                if (workers == 1) reference = hashes; else expect(hashes == reference, "stock hero landing agrees on 1/2/4/8 workers");
            }
        }
    }
    gc::PoliticalControlSetup presence; std::vector<eawr::campaign::ControlTypeBinding> bindings;
    for (const auto& t : types.types) if (t.object_class == "SpaceUnit" && t.political_control)
        bindings.push_back({bindings.size() + 1, t.name, false, false});
    std::vector<eawr::campaign::ControlObjectBinding> planets, routes;
    for (const auto& p : data.planets) if (p.political_control && p.planet_capture_bonus_reward) {
        gc::ControlPlanet row; row.planet = planets.size() + 1; row.type = row.planet;
        presence.planets.push_back(row); planets.push_back({row.planet, p.name});
    }
    for (const auto& route : data.trade_routes) if (route.political_control_gain) {
        const auto id = planets.size() + routes.size() + 1;
        presence.routes.push_back({id, {}}); routes.push_back({id, route.name});
    }
    const auto bound = eawr::campaign::bind_control_data(data, types, presence, bindings, planets, routes);
    expect(bound && !bindings.empty() && !planets.empty() && !routes.empty(), "stock original-type political quantities bind without copied defaults");
    if (!bound) { std::cerr << eawr::core::format_diagnostic(bound.error()) << '\n'; return; }
    expect(bound.value().change_seconds == *data.constant("Political_Control_Change_Time_Seconds")->number, "stock control rate equals loader quantity");
    for (std::size_t i = 0; i < planets.size(); ++i)
        expect(bound.value().planets[i].leaning == *data.planet(planets[i].original_type)->political_control, "stock leaning follows original planet data");
    // #6798: the stock space-only systems, with the tags exactly as the stock data authors them.
    for (const std::string_view name : {"VergessoAsteroids", "The_Maw"}) {
        const auto* planet = data.planet(name);
        expect(planet && planet->planet_surface_accessible && !*planet->planet_surface_accessible, "stock " + std::string(name) + " authors no accessible surface");
        if (planet) space_only_conquest_for("stock " + std::string(name), planet->planet_retains_residual_influence.value_or(true));
    }
    std::cout << "stock control types=" << bindings.size() << " planets=" << planets.size() << " routes=" << routes.size() << '\n';
}
} // namespace
int main(int argc, const char* const argv[]) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--generate") { generate(argv[2]); return 0; }
        if (argc == 2 && std::string_view(argv[1]) == "--host-work-bench") { host_work_bench(); return galactic_test::failures == 0 ? 0 : 1; }
        if (argc == 2 && std::string_view(argv[1]) == "--installed") { installed(); return galactic_test::failures == 0 ? 0 : 1; }
        if (argc == 2 && std::string_view(argv[1]) == "--protection") { protection_lifecycle(); adapter(); transitions(); return galactic_test::failures == 0 ? 0 : 1; }
        if (argc == 2 && std::string_view(argv[1]) == "--space-return-specials") {
            space_return_special_structures(); auto_resolve_return_special_structures(); retreat_yard_death_still_scored(); destroyed_station_scored(); retreat_living_station(); auto_resolve_attacker_retreat_keeps_base(); return galactic_test::failures == 0 ? 0 : 1;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--capture-build-list") {
            capture_build_and_ground_views(); return galactic_test::failures == 0 ? 0 : 1;
        }
        selected_landing_commands(); ground_layout_commands(); load_guard_contracts(); authored_mixed_surface_owners(); native_view_reuse_is_exact(); native_invasion_cash_reconciliation(); native_finish_orbit_reconciliation(); native_production_reconciliation(); native_force_reconciliation(); world_immediate_host_contract(); world_script_construction_story_contract(); world_script_despawn_contract(); script_despawn_leaves_no_dangling_rows(); script_despawn_removes_emptied_company_transport(); script_batch_despawn_removes_emptied_company_transports(); world_script_despawn_is_atomic(); world_script_force_failure_is_atomic(); world_script_lift_contract(); world_script_owner_order_contract(); world_script_fleet_move_contract(); parent_read_leaves_the_path_search_to_its_caller(); script_event_before_its_invade_arms_the_mission(); resident_orders_count_only_their_own_entries(); reads_between_the_orders_of_a_service(); script_technology_calls_reserve_their_journal_entry(); script_world_calls_repeat_their_recording(); scripts_read_planet_access_as_at_their_call(); for (const auto calls : {Calls::lock, Calls::reserve, Calls::merge, Calls::search}) story_scripts_repeat_their_world_calls(calls); world_script_journal_bound_contract(); world_script_birth_probe_contract(); world_script_spawn_work_contract(); world_script_sale_contract(); world_script_object_order_contract(); world_script_first_object_sees_own_spawn(); world_script_find_all_index_matches_full_view(); world_script_activate_ability(); object_host_is_human_and_game_message(); world_script_player_stance_contract(); refused_stance_leaves_nothing_in_its_batch(); stance_join_base_contract(); world_script_perception_diagnostic(false); world_script_perception_diagnostic(true); world_script_perception_contract(); orbital_stand_in_leaves_by_script_contract(); world_script_can_move_contract(); free_creation_rows(); free_creation_makes_one_named_hero(); wide_galactic_lua_handles(); independent_native_barrier(); world_script_error_names_script_and_line(); script_despawn_takes_dead_rows_of_emptied_transport();
        native_control_reconciliation(); native_action_barrier_control(); capture_build_and_ground_views(); surface_roster_paths(); landfleet_observer_roster(); story_disabled_invasion(); captured_planet_observer_facts(); payload_ground_capability(); initial_control_provider(); control_and_outcome_extensions(); landed_census_checkpoint(); categories(); live_special_categories(); live_special_lifecycle(); space_only_conquest(); alignment_strength(); transitions(); replay_checkpoint_and_hooks(); political_fiscal_deadline(); tutorial_player_production(); station_production_presence(); first_capture_rewards(); signed_capture_rewards(); capture_structure_cleanup(); ground_structure_base_level(); hostile_landing_refreshes_ground_base_level(); tactical_built_persistence(); native_capture_notices(); landing_admission_and_result(); selected_units_invade_defended_ground(); called_off_landing_returns_to_its_fleet(); starbase_loss_story(); child_battle_control(); adapter();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures == 0 ? 0 : 1;
}
